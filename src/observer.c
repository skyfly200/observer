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

struct tracked_device {
	bt_addr_le_t addr;
	bool in_use;
	bool has_rssi;
	double rssi_ema;
	int64_t last_seen;
};

static struct tracked_device devices[MAX_TRACKED_DEVICES];

static struct tracked_device *device_lookup(const bt_addr_le_t *addr)
{
	struct tracked_device *empty = NULL;

	for (size_t i = 0; i < ARRAY_SIZE(devices); i++) {
		if (devices[i].in_use && bt_addr_le_cmp(addr, &devices[i].addr) == 0) {
			return &devices[i];
		}

		if (!devices[i].in_use && !empty) {
			empty = &devices[i];
		}
	}

	if (empty) {
		empty->addr = *addr;
		empty->in_use = true;
		empty->has_rssi = false;
	}

	return empty;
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

static void device_found(const bt_addr_le_t *addr, int8_t rssi, uint8_t type,
			 struct net_buf_simple *ad)
{
	struct tracked_device *dev = device_lookup(addr);

	if (!dev) {
		printk("Device table full, dropping %s (RSSI %d)\n",
		       bt_addr_le_str(addr), rssi);
		return;
	}

	device_update_rssi(dev, rssi);
	print_device(addr, rssi, dev->rssi_ema);
}

#if defined(CONFIG_BT_EXT_ADV)
#define NAME_LEN 30

static bool data_cb(struct bt_data *data, void *user_data)
{
	char *name = user_data;
	uint8_t len;

	switch (data->type) {
	case BT_DATA_NAME_SHORTENED:
	case BT_DATA_NAME_COMPLETE:
		len = MIN(data->data_len, NAME_LEN - 1);
		(void)memcpy(name, data->data, len);
		name[len] = '\0';
		return false;
	default:
		return true;
	}
}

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
	char name[NAME_LEN];
	struct tracked_device *dev;
	uint8_t data_status;
	uint16_t data_len;
	int32_t dist_cm;
	int32_t ema_x100;

	(void)memset(name, 0, sizeof(name));

	data_len = buf->len;
	bt_data_parse(buf, data_cb, name);

	data_status = BT_HCI_LE_ADV_EVT_TYPE_DATA_STATUS(info->adv_props);

	dev = device_lookup(info->addr);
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
	       data_status, data_len, name,
	       (info->adv_props & BT_GAP_ADV_PROP_CONNECTABLE) != 0,
	       (info->adv_props & BT_GAP_ADV_PROP_SCANNABLE) != 0,
	       (info->adv_props & BT_GAP_ADV_PROP_DIRECTED) != 0,
	       (info->adv_props & BT_GAP_ADV_PROP_SCAN_RESPONSE) != 0,
	       (info->adv_props & BT_GAP_ADV_PROP_EXT_ADV) != 0,
	       phy2str(info->primary_phy), phy2str(info->secondary_phy),
	       info->interval, info->interval * 5 / 4, info->sid);
}

static struct bt_le_scan_cb scan_callbacks = {
	.recv = scan_recv,
};
#endif /* CONFIG_BT_EXT_ADV */

/*
 * -- Outgoing broadcast --
 *
 * A single advertisement does double duty: the stack-inserted TX Power
 * Level field (BT_LE_ADV_OPT_USE_TX_POWER) lets a peer range on this device
 * directly (it already gets our address for free from the advertising PDU),
 * while the manufacturer-data payload carries a slice of this node's tracked
 * table (address + smoothed RSSI per entry) so peers can also collect what
 * this node has seen. CONFIG_BT_EXT_ADV is on by default (see prj.conf), in
 * which case the payload comfortably fits the whole tracked table; building
 * with overlay-legacy_adv.conf to force legacy advertising instead caps the
 * 31-byte payload to a couple of entries per refresh, so the slice rotates
 * round-robin across refreshes to eventually cover the whole table.
 */

#define BEACON_FAST_INT_MIN BT_GAP_ADV_FAST_INT_MIN_2
#define BEACON_FAST_INT_MAX BT_GAP_ADV_FAST_INT_MAX_2

#define REFRESH_INTERVAL_SEC 2

/* Company ID 0xFFFF is reserved for internal/test use per the Bluetooth SIG
 * assigned numbers list; swap this for a registered Company ID (or a custom
 * Service Data UUID) before using this outside a closed test setup.
 */
#define BROADCAST_COMPANY_ID    0xFFFF
#define BROADCAST_PROTO_VERSION 1
#define BROADCAST_HDR_LEN       4  /* company id (2) + version (1) + count (1) */
#define BROADCAST_ENTRY_LEN     7  /* address (6) + RSSI (1) */
#define BROADCAST_MAX_PAYLOAD   (BROADCAST_HDR_LEN + MAX_TRACKED_DEVICES * BROADCAST_ENTRY_LEN)

#if defined(CONFIG_BT_EXT_ADV)
/* The whole tracked table fits in one extended advertising payload. */
#define LIST_MAX_ENTRIES MAX_TRACKED_DEVICES
#else
/* Legacy advertising is capped at 31 bytes total and shares that budget with
 * the Flags + TX Power fields, leaving room for only a couple of entries -
 * build_payload() rotates which ones each refresh to cover the rest.
 */
#define LIST_MAX_ENTRIES 2
#endif

/* Drop devices we haven't heard from recently so the broadcast list reflects
 * who's currently nearby, not who was ever seen.
 */
#define STALE_TIMEOUT_MS (60 * MSEC_PER_SEC)

static uint8_t list_payload[BROADCAST_MAX_PAYLOAD];
static struct k_work_delayable refresh_work;
static size_t rotate_offset;

#if defined(CONFIG_BT_EXT_ADV)
static struct bt_le_ext_adv *adv;
#endif

static size_t build_payload(void)
{
	struct tracked_device *picked[MAX_TRACKED_DEVICES];
	size_t total = 0;
	size_t n;
	size_t start;
	int64_t now = k_uptime_get();

	for (size_t i = 0; i < ARRAY_SIZE(devices); i++) {
		if (devices[i].in_use && devices[i].has_rssi &&
		    (now - devices[i].last_seen) <= STALE_TIMEOUT_MS) {
			picked[total++] = &devices[i];
		}
	}

	/* Insertion sort, strongest (closest) first; total is small. */
	for (size_t i = 1; i < total; i++) {
		struct tracked_device *key = picked[i];
		size_t j = i;

		while (j > 0 && picked[j - 1]->rssi_ema < key->rssi_ema) {
			picked[j] = picked[j - 1];
			j--;
		}
		picked[j] = key;
	}

	n = MIN(total, LIST_MAX_ENTRIES);
	start = (total > LIST_MAX_ENTRIES) ? (rotate_offset % total) : 0;
	rotate_offset += LIST_MAX_ENTRIES;

	sys_put_le16(BROADCAST_COMPANY_ID, &list_payload[0]);
	list_payload[2] = BROADCAST_PROTO_VERSION;
	list_payload[3] = (uint8_t)n;

	for (size_t i = 0; i < n; i++) {
		struct tracked_device *dev = picked[(start + i) % total];
		uint8_t *entry = &list_payload[BROADCAST_HDR_LEN + i * BROADCAST_ENTRY_LEN];
		double rssi = dev->rssi_ema;

		memcpy(entry, dev->addr.a.val, 6);
		entry[6] = (int8_t)(rssi >= 0.0 ? rssi + 0.5 : rssi - 0.5);
	}

	return BROADCAST_HDR_LEN + n * BROADCAST_ENTRY_LEN;
}

static void refresh_handler(struct k_work *work)
{
	size_t len = build_payload();
	struct bt_data ad[] = {
		BT_DATA(BT_DATA_MANUFACTURER_DATA, list_payload, len),
	};
	int err;

#if defined(CONFIG_BT_EXT_ADV)
	err = bt_le_ext_adv_set_data(adv, ad, ARRAY_SIZE(ad), NULL, 0);
#else
	err = bt_le_adv_update_data(ad, ARRAY_SIZE(ad), NULL, 0);
#endif
	if (err) {
		printk("Failed to refresh broadcast data (err %d)\n", err);
	} else {
		printk("Broadcast refreshed: %u entr%s, %u bytes\n",
		       list_payload[3], list_payload[3] == 1 ? "y" : "ies",
		       (unsigned)len);
	}

	k_work_schedule(&refresh_work, K_SECONDS(REFRESH_INTERVAL_SEC));
}

static int advertise_start(void)
{
	struct bt_data ad[] = {
		BT_DATA(BT_DATA_MANUFACTURER_DATA, list_payload, BROADCAST_HDR_LEN),
	};
	int err;

	sys_put_le16(BROADCAST_COMPANY_ID, &list_payload[0]);
	list_payload[2] = BROADCAST_PROTO_VERSION;
	list_payload[3] = 0;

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

	printk("Advertising TX power + device list (refreshed every %d s)\n",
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

int observer_start(void)
{
	int err;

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
