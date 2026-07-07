/*
 * Copyright (c) 2022 Nordic Semiconductor ASA
 * Copyright (c) 2015-2016 Intel Corporation
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <math.h>
#include <stdlib.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/hci.h>

#include "owls.h"

/* RSSI measured 1 meter from the transmitter. Calibrate this for the actual
 * beacons/phones and environment being observed; -59 dBm is a common default
 * for BLE beacons at 0 dBm TX power.
 */
#define RSSI_REF_AT_1M    (-59)

/* Path-loss exponent: ~2.0 in free space, 2.7-3.5 indoors with obstructions,
 * up to ~4-6 in heavily obstructed environments. Higher values make the
 * distance estimate fall off faster with dropping RSSI.
 */
#define PATH_LOSS_EXPONENT 2.0

/* Exponential moving average factor applied to RSSI (0 < a <= 1). Lower
 * values give a smoother but slower-reacting distance estimate; RSSI is
 * noisy enough that using raw samples directly makes distance jump around.
 */
#define RSSI_EMA_ALPHA     0.2

#define MAX_TRACKED_DEVICES 20

/* Entries not heard from for this long are considered gone: they stop
 * counting as OWLS neighbors and are first in line for eviction when the
 * table is full.
 */
#define STALE_TIMEOUT_MS (60 * MSEC_PER_SEC)

struct tracked_device {
	bt_addr_le_t addr;
	bool in_use;
	bool has_rssi;
	double rssi_ema;
	int64_t last_seen;

	/* Filled in when the device is heard speaking OWLS. */
	bool has_owls;
	uint16_t owls_source_id;
	uint8_t owls_authority;
	struct owls_heartbeat owls_hb;
	int64_t owls_last_seen;
};

static struct tracked_device devices[MAX_TRACKED_DEVICES];

/* Find (or create) the entry for addr. The table prioritizes the closer
 * devices: when it is full, a newcomer first reclaims a stale entry, and
 * failing that evicts the farthest tracked device (weakest smoothed RSSI) -
 * but only if the newcomer's own signal is stronger. A newcomer weaker
 * than everything already tracked is dropped.
 */
static struct tracked_device *device_lookup(const bt_addr_le_t *addr, int8_t rssi)
{
	struct tracked_device *empty = NULL;
	struct tracked_device *stale = NULL;
	struct tracked_device *weakest = NULL;
	int64_t now = k_uptime_get();

	for (size_t i = 0; i < ARRAY_SIZE(devices); i++) {
		struct tracked_device *dev = &devices[i];

		if (dev->in_use && bt_addr_le_cmp(addr, &dev->addr) == 0) {
			return dev;
		}

		if (!dev->in_use) {
			if (!empty) {
				empty = dev;
			}
			continue;
		}

		if ((now - dev->last_seen) > STALE_TIMEOUT_MS) {
			if (!stale || dev->last_seen < stale->last_seen) {
				stale = dev;
			}
		} else if (dev->has_rssi &&
			   (!weakest || dev->rssi_ema < weakest->rssi_ema)) {
			weakest = dev;
		}
	}

	struct tracked_device *slot = empty ? empty : stale;

	if (!slot && weakest && (double)rssi > weakest->rssi_ema) {
		printk("Evicting %s (avg RSSI %d) for closer device\n",
		       bt_addr_le_str(&weakest->addr), (int)weakest->rssi_ema);
		slot = weakest;
	}

	if (slot) {
		memset(slot, 0, sizeof(*slot));
		slot->addr = *addr;
		slot->in_use = true;
	}

	return slot;
}

static void device_update_rssi(struct tracked_device *dev, int8_t rssi)
{
	if (!dev->has_rssi) {
		dev->rssi_ema = (double)rssi;
		dev->has_rssi = true;
	} else {
		dev->rssi_ema = RSSI_EMA_ALPHA * (double)rssi +
				(1.0 - RSSI_EMA_ALPHA) * dev->rssi_ema;
	}

	dev->last_seen = k_uptime_get();
}

/* Log-distance path loss model: distance = 10 ^ ((A - RSSI) / (10 * n)) */
static int32_t distance_estimate_cm(double rssi)
{
	double exponent = (RSSI_REF_AT_1M - rssi) / (10.0 * PATH_LOSS_EXPONENT);
	double meters = pow(10.0, exponent);

	return (int32_t)(meters * 100.0 + 0.5);
}

static void print_device(const bt_addr_le_t *addr, int8_t rssi, double rssi_ema)
{
	int32_t dist_cm = distance_estimate_cm(rssi_ema);
	int32_t ema_x100 = (int32_t)(rssi_ema * 100.0);

	printk("%s  RSSI %4d (avg %d.%02d)  ~distance %d.%02d m\n",
	       bt_addr_le_str(addr), rssi,
	       ema_x100 / 100, abs(ema_x100 % 100),
	       dist_cm / 100, dist_cm % 100);
}

/*
 * -- OWLS over BLE advertising --
 *
 * OWLS Network Frames (see owls.h) travel as manufacturer data: 2 bytes of
 * company ID followed by the 23-byte frame. Company ID 0xFFFF is reserved
 * for internal/test use per the Bluetooth SIG assigned numbers list; swap
 * this for a registered Company ID (or a custom Service Data UUID) before
 * using this outside a closed test setup.
 */
#define OWLS_COMPANY_ID       0xFFFF
#define OWLS_MFG_PAYLOAD_LEN  (2 + OWLS_FRAME_LEN)

/* Whether this node is an OWLS Anchor (the spatial origin: hop 0, full
 * confidence, Conductor authority). Exactly one node in a test mesh should
 * be built with this set to true; everyone else derives their hop distance
 * from the heartbeats rippling out from it.
 */
#ifndef OWLS_NODE_IS_ANCHOR
#define OWLS_NODE_IS_ANCHOR false
#endif

/* Only neighbors heard within this window feed the hop-distance
 * derivation, so a departed neighbor stops anchoring our position after a
 * few missed refreshes.
 */
#define OWLS_NEIGHBOR_FRESH_MS (5 * REFRESH_INTERVAL_SEC * MSEC_PER_SEC)

#define BEACON_FAST_INT_MIN BT_GAP_ADV_FAST_INT_MIN_2
#define BEACON_FAST_INT_MAX BT_GAP_ADV_FAST_INT_MAX_2

#define REFRESH_INTERVAL_SEC 2

static uint8_t owls_adv_payload[OWLS_MFG_PAYLOAD_LEN];
static struct k_work_delayable refresh_work;
static struct owls_dedup rx_dedup;
static uint16_t own_source_id;
static struct owls_heartbeat own_heartbeat = {
	.hop_count = OWLS_HOP_UNREACHED,
	.confidence = 0,
};

#if defined(CONFIG_BT_EXT_ADV)
static struct bt_le_ext_adv *adv;
#endif

/* -- Receive path -- */

#define NAME_LEN 30

struct ad_parse_ctx {
	char name[NAME_LEN];
	bool has_owls;
	struct owls_frame frame;
	uint32_t packet_id;
};

static bool ad_parse_cb(struct bt_data *data, void *user_data)
{
	struct ad_parse_ctx *ctx = user_data;
	uint8_t len;

	switch (data->type) {
	case BT_DATA_NAME_SHORTENED:
	case BT_DATA_NAME_COMPLETE:
		len = MIN(data->data_len, NAME_LEN - 1);
		(void)memcpy(ctx->name, data->data, len);
		ctx->name[len] = '\0';
		break;
	case BT_DATA_MANUFACTURER_DATA:
		if (data->data_len == OWLS_MFG_PAYLOAD_LEN &&
		    sys_get_le16(data->data) == OWLS_COMPANY_ID &&
		    owls_frame_decode(&data->data[2], OWLS_FRAME_LEN,
				      &ctx->frame) == OWLS_OK) {
			ctx->packet_id = owls_packet_id(&data->data[2],
							OWLS_FRAME_LEN);
			ctx->has_owls = true;
		}
		break;
	default:
		break;
	}

	return true;
}

static void owls_rx(struct tracked_device *dev, const bt_addr_le_t *addr,
		    const struct ad_parse_ctx *ctx)
{
	struct owls_heartbeat hb;
	int64_t now = k_uptime_get();

	/* Managed flooding: each unique frame is processed once per dedup
	 * window, no matter how many advertising events repeat it.
	 */
	if (owls_dedup_seen(&rx_dedup, ctx->packet_id, now)) {
		return;
	}

	if (ctx->frame.msg_type != OWLS_MSG_HEARTBEAT) {
		printk("[OWLS] unhandled msg type %u from %s\n",
		       ctx->frame.msg_type, bt_addr_le_str(addr));
		return;
	}

	if (owls_heartbeat_unpack(ctx->frame.payload, &hb) != OWLS_OK) {
		return;
	}

	dev->has_owls = true;
	dev->owls_source_id = ctx->frame.source_id;
	dev->owls_authority = ctx->frame.authority;
	dev->owls_hb = hb;
	dev->owls_last_seen = now;

	printk("[OWLS] heartbeat from %s: src 0x%04x hop %u conf %u auth %u\n",
	       bt_addr_le_str(addr), ctx->frame.source_id,
	       hb.hop_count, hb.confidence, ctx->frame.authority);
}

static void device_found(const bt_addr_le_t *addr, int8_t rssi, uint8_t type,
			 struct net_buf_simple *ad)
{
	struct ad_parse_ctx ctx = { 0 };
	struct tracked_device *dev = device_lookup(addr, rssi);

	if (!dev) {
		printk("Device table full, dropping %s (RSSI %d)\n",
		       bt_addr_le_str(addr), rssi);
		return;
	}

	device_update_rssi(dev, rssi);
	print_device(addr, rssi, dev->rssi_ema);

	if (ad) {
		bt_data_parse(ad, ad_parse_cb, &ctx);
		if (ctx.has_owls) {
			owls_rx(dev, addr, &ctx);
		}
	}
}

#if defined(CONFIG_BT_EXT_ADV)
static const char *phy2str(uint8_t phy)
{
	switch (phy) {
	case BT_GAP_LE_PHY_NONE: return "No packets";
	case BT_GAP_LE_PHY_1M: return "LE 1M";
	case BT_GAP_LE_PHY_2M: return "LE 2M";
	case BT_GAP_LE_PHY_CODED: return "LE Coded";
	default: return "Unknown";
	}
}

static void scan_recv(const struct bt_le_scan_recv_info *info,
		      struct net_buf_simple *buf)
{
	struct ad_parse_ctx ctx = { 0 };
	struct tracked_device *dev;
	uint8_t data_status;
	uint16_t data_len;
	int32_t dist_cm;
	int32_t ema_x100;

	data_len = buf->len;
	bt_data_parse(buf, ad_parse_cb, &ctx);

	data_status = BT_HCI_LE_ADV_EVT_TYPE_DATA_STATUS(info->adv_props);

	dev = device_lookup(info->addr, info->rssi);
	if (!dev) {
		printk("Device table full, dropping %s (RSSI %d)\n",
		       bt_addr_le_str(info->addr), info->rssi);
		return;
	}

	device_update_rssi(dev, info->rssi);
	dist_cm = distance_estimate_cm(dev->rssi_ema);
	ema_x100 = (int32_t)(dev->rssi_ema * 100.0);

	printk("[DEVICE]: %s, AD evt type %u, Tx Pwr: %i, RSSI %i "
	       "(avg %d.%02d) ~distance %d.%02d m "
	       "Data status: %u, AD data len: %u Name: %s "
	       "C:%u S:%u D:%u SR:%u E:%u Pri PHY: %s, Sec PHY: %s, "
	       "Interval: 0x%04x (%u ms), SID: %u\n",
	       bt_addr_le_str(info->addr), info->adv_type, info->tx_power, info->rssi,
	       ema_x100 / 100, abs(ema_x100 % 100),
	       dist_cm / 100, dist_cm % 100,
	       data_status, data_len, ctx.name,
	       (info->adv_props & BT_GAP_ADV_PROP_CONNECTABLE) != 0,
	       (info->adv_props & BT_GAP_ADV_PROP_SCANNABLE) != 0,
	       (info->adv_props & BT_GAP_ADV_PROP_DIRECTED) != 0,
	       (info->adv_props & BT_GAP_ADV_PROP_SCAN_RESPONSE) != 0,
	       (info->adv_props & BT_GAP_ADV_PROP_EXT_ADV) != 0,
	       phy2str(info->primary_phy), phy2str(info->secondary_phy),
	       info->interval, info->interval * 5 / 4, info->sid);

	if (ctx.has_owls) {
		owls_rx(dev, info->addr, &ctx);
	}
}

static struct bt_le_scan_cb scan_callbacks = {
	.recv = scan_recv,
};
#endif /* CONFIG_BT_EXT_ADV */

/* -- Transmit path -- */

/*
 * The outgoing advertisement does double duty: the stack-inserted TX Power
 * Level field (BT_LE_ADV_OPT_USE_TX_POWER) lets a peer range on this device
 * directly, while the manufacturer-data payload carries this node's OWLS
 * heartbeat - its hop distance from the nearest Anchor and how confident it
 * is in that position, re-derived from fresh neighbor heartbeats before
 * every refresh. The 23-byte OWLS frame fits a legacy 31-byte advertising
 * payload (company ID + frame + TX power = 30 bytes), so unlike the old
 * device-list broadcast this works identically with extended advertising
 * (the default) and the overlay-legacy_adv.conf fallback.
 */
static int build_heartbeat_payload(void)
{
	struct owls_heartbeat neighbors[MAX_TRACKED_DEVICES];
	size_t count = 0;
	int64_t now = k_uptime_get();
	struct owls_frame frame = {
		.source_id = own_source_id,
		.msg_type = OWLS_MSG_HEARTBEAT,
		.authority = OWLS_NODE_IS_ANCHOR ? OWLS_AUTHORITY_CONDUCTOR
						 : OWLS_AUTHORITY_PARTICIPANT,
	};

	for (size_t i = 0; i < ARRAY_SIZE(devices); i++) {
		if (devices[i].in_use && devices[i].has_owls &&
		    (now - devices[i].owls_last_seen) <= OWLS_NEIGHBOR_FRESH_MS) {
			neighbors[count++] = devices[i].owls_hb;
		}
	}

	owls_heartbeat_derive(&own_heartbeat, neighbors, count,
			      OWLS_NODE_IS_ANCHOR);
	owls_heartbeat_pack(&own_heartbeat, frame.payload);

	sys_put_le16(OWLS_COMPANY_ID, &owls_adv_payload[0]);

	return owls_frame_encode(&frame, &owls_adv_payload[2], OWLS_FRAME_LEN);
}

static void refresh_handler(struct k_work *work)
{
	struct bt_data ad[] = {
		BT_DATA(BT_DATA_MANUFACTURER_DATA, owls_adv_payload,
			OWLS_MFG_PAYLOAD_LEN),
	};
	int err;

	err = build_heartbeat_payload();
	if (err < 0) {
		printk("[OWLS] failed to build heartbeat (err %d)\n", err);
		goto reschedule;
	}

#if defined(CONFIG_BT_EXT_ADV)
	err = bt_le_ext_adv_set_data(adv, ad, ARRAY_SIZE(ad), NULL, 0);
#else
	err = bt_le_adv_update_data(ad, ARRAY_SIZE(ad), NULL, 0);
#endif
	if (err) {
		printk("Failed to refresh broadcast data (err %d)\n", err);
	} else if (own_heartbeat.hop_count == OWLS_HOP_UNREACHED) {
		printk("[OWLS] heartbeat: unreached (no positioned neighbors)\n");
	} else {
		printk("[OWLS] heartbeat: hop %u conf %u\n",
		       own_heartbeat.hop_count, own_heartbeat.confidence);
	}

reschedule:
	k_work_schedule(&refresh_work, K_SECONDS(REFRESH_INTERVAL_SEC));
}

static int advertise_start(void)
{
	struct bt_data ad[] = {
		BT_DATA(BT_DATA_MANUFACTURER_DATA, owls_adv_payload,
			OWLS_MFG_PAYLOAD_LEN),
	};
	int err;

	err = build_heartbeat_payload();
	if (err < 0) {
		printk("[OWLS] failed to build heartbeat (err %d)\n", err);
		return err;
	}

#if defined(CONFIG_BT_EXT_ADV)
	err = bt_le_ext_adv_create(
		BT_LE_ADV_PARAM(BT_LE_ADV_OPT_EXT_ADV | BT_LE_ADV_OPT_USE_TX_POWER,
				BEACON_FAST_INT_MIN, BEACON_FAST_INT_MAX, NULL),
		NULL, &adv);
	if (err) {
		printk("Failed to create advertising set (err %d)\n", err);
		return err;
	}

	err = bt_le_ext_adv_set_data(adv, ad, ARRAY_SIZE(ad), NULL, 0);
	if (err) {
		printk("Failed to set advertising data (err %d)\n", err);
		return err;
	}

	err = bt_le_ext_adv_start(adv, BT_LE_EXT_ADV_START_DEFAULT);
	if (err) {
		printk("Failed to start advertising (err %d)\n", err);
		return err;
	}
#else
	err = bt_le_adv_start(
		BT_LE_ADV_PARAM(BT_LE_ADV_OPT_USE_TX_POWER,
				BEACON_FAST_INT_MIN, BEACON_FAST_INT_MAX, NULL),
		ad, ARRAY_SIZE(ad), NULL, 0);
	if (err) {
		printk("Failed to start advertising (err %d)\n", err);
		return err;
	}
#endif

	k_work_init_delayable(&refresh_work, refresh_handler);
	k_work_schedule(&refresh_work, K_SECONDS(REFRESH_INTERVAL_SEC));

	printk("Advertising TX power + OWLS heartbeat (refreshed every %d s)\n",
	       REFRESH_INTERVAL_SEC);

	return 0;
}

static int scan_start(void)
{
	/* 30 ms continuous active scanning. Duplicate filtering is left off
	 * (compared to the original sample) so RSSI keeps updating for every
	 * advertisement, which is what the distance estimate is smoothed over.
	 */
	struct bt_le_scan_param scan_param = {
		.type       = BT_LE_SCAN_TYPE_ACTIVE,
		.options    = BT_LE_SCAN_OPT_NONE,
		.interval   = BT_GAP_SCAN_FAST_INTERVAL_MIN,
		.window     = BT_GAP_SCAN_FAST_WINDOW,
	};
	int err;

#if defined(CONFIG_BT_EXT_ADV)
	scan_param.options |= BT_LE_SCAN_OPT_CODED;
#endif /* CONFIG_BT_EXT_ADV */

scan_start_retry:
	printk("Starting scanning...\n");
	err = bt_le_scan_start(&scan_param, device_found);
	if (err) {
		if ((scan_param.options & BT_LE_SCAN_OPT_CODED) != 0U) {
			printk("Failed to start scanning with Coded PHY (err %d), retrying "
			       "without...\n", err);

			scan_param.options &= ~BT_LE_SCAN_OPT_CODED;

			goto scan_start_retry;
		}

		printk("Start scanning failed (err %d)\n", err);

		return err;
	}

	printk("success.\n");

	return 0;
}

static void owls_init(void)
{
	bt_addr_le_t addrs[CONFIG_BT_ID_MAX];
	size_t count = ARRAY_SIZE(addrs);

	owls_dedup_init(&rx_dedup);

	/* SOURCE_ID is the 16-bit hash of this node's own BLE address. */
	bt_id_get(addrs, &count);
	if (count > 0) {
		own_source_id = owls_source_id(addrs[0].a.val,
					       sizeof(addrs[0].a.val));
	}

	printk("[OWLS] node source id 0x%04x%s\n", own_source_id,
	       OWLS_NODE_IS_ANCHOR ? " (anchor)" : "");
}

int observer_start(void)
{
	int err;

	owls_init();

#if defined(CONFIG_BT_EXT_ADV)
	bt_le_scan_cb_register(&scan_callbacks);
	printk("Registered scan callbacks\n");
#endif /* CONFIG_BT_EXT_ADV */

	err = scan_start();
	if (err != 0) {
		return err;
	}

	err = advertise_start();
	if (err != 0) {
		return err;
	}

	return 0;
}
