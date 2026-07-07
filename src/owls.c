/*
 * OWLS - Open Wireless Lighting Standard
 * Network-layer frame codec and managed-flooding helpers.
 *
 * See owls.h for the frame layout and API contract. This file must stay
 * free of OS dependencies so it can be unit-tested on the host.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

#include "owls.h"

static void put_le16(uint16_t val, uint8_t *buf)
{
	buf[0] = (uint8_t)(val & 0xFF);
	buf[1] = (uint8_t)(val >> 8);
}

static uint16_t get_le16(const uint8_t *buf)
{
	return (uint16_t)(buf[0] | ((uint16_t)buf[1] << 8));
}

static bool msg_type_valid(uint8_t type)
{
	return type >= OWLS_MSG_HEARTBEAT && type <= OWLS_MSG_SYNC;
}

uint16_t owls_crc16(const uint8_t *data, size_t len)
{
	uint16_t crc = 0xFFFF;

	for (size_t i = 0; i < len; i++) {
		crc ^= (uint16_t)data[i] << 8;
		for (int bit = 0; bit < 8; bit++) {
			if (crc & 0x8000) {
				crc = (uint16_t)((crc << 1) ^ 0x1021);
			} else {
				crc = (uint16_t)(crc << 1);
			}
		}
	}

	return crc;
}

uint16_t owls_source_id(const uint8_t *uid, size_t uid_len)
{
	return owls_crc16(uid, uid_len);
}

int owls_frame_encode(const struct owls_frame *frame, uint8_t *buf, size_t buf_len)
{
	if (!frame || !buf) {
		return OWLS_ERR_ARG;
	}
	if (buf_len < OWLS_FRAME_LEN) {
		return OWLS_ERR_LEN;
	}
	if (!msg_type_valid(frame->msg_type)) {
		return OWLS_ERR_TYPE;
	}

	buf[OWLS_OFF_VERSION] = OWLS_PROTOCOL_VERSION;
	put_le16(frame->source_id, &buf[OWLS_OFF_SOURCE_ID]);
	buf[OWLS_OFF_MSG_TYPE] = frame->msg_type;
	buf[OWLS_OFF_AUTHORITY] = frame->authority;
	memcpy(&buf[OWLS_OFF_PAYLOAD], frame->payload, OWLS_PAYLOAD_LEN);
	put_le16(owls_crc16(buf, OWLS_OFF_CRC), &buf[OWLS_OFF_CRC]);

	return OWLS_FRAME_LEN;
}

int owls_frame_decode(const uint8_t *buf, size_t len, struct owls_frame *frame)
{
	if (!buf || !frame) {
		return OWLS_ERR_ARG;
	}
	if (len < OWLS_FRAME_LEN) {
		return OWLS_ERR_LEN;
	}
	if (buf[OWLS_OFF_VERSION] != OWLS_PROTOCOL_VERSION) {
		return OWLS_ERR_VERSION;
	}
	if (!msg_type_valid(buf[OWLS_OFF_MSG_TYPE])) {
		return OWLS_ERR_TYPE;
	}
	if (get_le16(&buf[OWLS_OFF_CRC]) != owls_crc16(buf, OWLS_OFF_CRC)) {
		return OWLS_ERR_CRC;
	}

	frame->version = buf[OWLS_OFF_VERSION];
	frame->source_id = get_le16(&buf[OWLS_OFF_SOURCE_ID]);
	frame->msg_type = buf[OWLS_OFF_MSG_TYPE];
	frame->authority = buf[OWLS_OFF_AUTHORITY];
	memcpy(frame->payload, &buf[OWLS_OFF_PAYLOAD], OWLS_PAYLOAD_LEN);

	return OWLS_OK;
}

uint32_t owls_packet_id(const uint8_t *buf, size_t len)
{
	if (!buf || len < OWLS_FRAME_LEN) {
		return 0;
	}

	return ((uint32_t)get_le16(&buf[OWLS_OFF_SOURCE_ID]) << 16) |
	       get_le16(&buf[OWLS_OFF_CRC]);
}

void owls_dedup_init(struct owls_dedup *cache)
{
	memset(cache, 0, sizeof(*cache));
}

bool owls_dedup_seen(struct owls_dedup *cache, uint32_t packet_id, int64_t now_ms)
{
	struct owls_dedup_entry *slot = NULL;

	for (size_t i = 0; i < OWLS_DEDUP_ENTRIES; i++) {
		struct owls_dedup_entry *e = &cache->entries[i];

		if (e->in_use && (now_ms - e->seen_at_ms) > OWLS_DEDUP_EXPIRY_MS) {
			e->in_use = false;
		}

		if (e->in_use && e->packet_id == packet_id) {
			return true;
		}

		/* Track the best insertion slot: any free entry wins,
		 * otherwise the oldest occupied one gets evicted.
		 */
		if (!slot || (!e->in_use && slot->in_use) ||
		    (e->in_use && slot->in_use && e->seen_at_ms < slot->seen_at_ms)) {
			slot = e;
		}
	}

	slot->packet_id = packet_id;
	slot->seen_at_ms = now_ms;
	slot->in_use = true;

	return false;
}

void owls_heartbeat_pack(const struct owls_heartbeat *hb,
			 uint8_t payload[OWLS_PAYLOAD_LEN])
{
	memset(payload, 0, OWLS_PAYLOAD_LEN);
	payload[0] = hb->hop_count;
	payload[1] = hb->confidence;
}

int owls_heartbeat_unpack(const uint8_t payload[OWLS_PAYLOAD_LEN],
			  struct owls_heartbeat *hb)
{
	if (!payload || !hb) {
		return OWLS_ERR_ARG;
	}

	hb->hop_count = payload[0];
	hb->confidence = payload[1];

	return OWLS_OK;
}

void owls_display_pack(const struct owls_display *cmd,
		       uint8_t payload[OWLS_PAYLOAD_LEN])
{
	memset(payload, 0, OWLS_PAYLOAD_LEN);
	payload[0] = cmd->effect;
	payload[1] = cmd->r;
	payload[2] = cmd->g;
	payload[3] = cmd->b;
	payload[4] = cmd->ttl;
	put_le16(cmd->delay_per_hop_ms, &payload[5]);
}

int owls_display_unpack(const uint8_t payload[OWLS_PAYLOAD_LEN],
			struct owls_display *cmd)
{
	if (!payload || !cmd) {
		return OWLS_ERR_ARG;
	}

	cmd->effect = payload[0];
	cmd->r = payload[1];
	cmd->g = payload[2];
	cmd->b = payload[3];
	cmd->ttl = payload[4];
	cmd->delay_per_hop_ms = get_le16(&payload[5]);

	return OWLS_OK;
}

/* Validate a frame of the expected type, mutate one payload byte through
 * `mutate`, and refresh the CRC. Shared by the relay helpers.
 */
static int relay_prepare(uint8_t *buf, size_t len, uint8_t expected_type,
			 int (*mutate)(uint8_t *field))
{
	struct owls_frame frame;
	int err;
	int relay;

	err = owls_frame_decode(buf, len, &frame);
	if (err != OWLS_OK) {
		return err;
	}
	if (frame.msg_type != expected_type) {
		return OWLS_ERR_TYPE;
	}

	relay = mutate(buf);
	if (relay != 1) {
		return relay;
	}

	put_le16(owls_crc16(buf, OWLS_OFF_CRC), &buf[OWLS_OFF_CRC]);

	return 1;
}

static int heartbeat_mutate(uint8_t *buf)
{
	uint8_t *hop_count = &buf[OWLS_OFF_PAYLOAD + 0];

	if (*hop_count == UINT8_MAX) {
		return 0;
	}

	(*hop_count)++;

	return 1;
}

int owls_heartbeat_relay_prepare(uint8_t *buf, size_t len)
{
	return relay_prepare(buf, len, OWLS_MSG_HEARTBEAT, heartbeat_mutate);
}

void owls_heartbeat_derive(struct owls_heartbeat *out,
			   const struct owls_heartbeat *neighbors,
			   size_t count, bool is_anchor)
{
	const struct owls_heartbeat *best = NULL;

	if (is_anchor) {
		out->hop_count = 0;
		out->confidence = UINT8_MAX;
		return;
	}

	for (size_t i = 0; i < count; i++) {
		const struct owls_heartbeat *n = &neighbors[i];

		if (n->hop_count == OWLS_HOP_UNREACHED) {
			continue;
		}
		if (!best || n->hop_count < best->hop_count ||
		    (n->hop_count == best->hop_count &&
		     n->confidence > best->confidence)) {
			best = n;
		}
	}

	if (!best) {
		out->hop_count = OWLS_HOP_UNREACHED;
		out->confidence = 0;
		return;
	}

	out->hop_count = (uint8_t)(best->hop_count + 1);
	out->confidence = (uint8_t)(best->confidence - (best->confidence >> 3));
}

static int display_mutate(uint8_t *buf)
{
	uint8_t *ttl = &buf[OWLS_OFF_PAYLOAD + 4];

	if (*ttl == 0) {
		return 0;
	}

	(*ttl)--;

	return 1;
}

int owls_display_relay_prepare(uint8_t *buf, size_t len)
{
	return relay_prepare(buf, len, OWLS_MSG_DISPLAY, display_mutate);
}
