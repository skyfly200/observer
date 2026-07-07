/*
 * OWLS - Open Wireless Lighting Standard
 * Network-layer frame codec and managed-flooding helpers.
 *
 * First implementation of the OWLS Network Frame described in
 * OWLS-NETWORK-LAYER.md (v0.1.3-alpha), section 5:
 *
 *   | Byte offset | Field        | Description                             |
 *   | 0           | PROTOCOL_VER | OWLS version (0x01)                     |
 *   | 1-2         | SOURCE_ID    | 16-bit hash of the sender's UID (LE)    |
 *   | 3           | MSG_TYPE     | Heartbeat, Display, Telemetry, or Sync  |
 *   | 4           | AUTHORITY    | Weighted permission level (0-255)       |
 *   | 5-20        | PAYLOAD      | Spatial vectors, colors, telemetry      |
 *   | 21-22       | CRC          | CRC16-CCITT over bytes 0-20 (LE)        |
 *
 * This module is deliberately free of Zephyr (or any OS) dependencies so
 * the same code runs in firmware and in host-side unit tests. Anything
 * time-related takes a caller-supplied millisecond timestamp.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLS_H_
#define OWLS_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OWLS_PROTOCOL_VERSION  0x01

#define OWLS_FRAME_LEN         23
#define OWLS_PAYLOAD_LEN       16

/* Frame byte offsets, straight from the spec table. */
#define OWLS_OFF_VERSION       0
#define OWLS_OFF_SOURCE_ID     1
#define OWLS_OFF_MSG_TYPE      3
#define OWLS_OFF_AUTHORITY     4
#define OWLS_OFF_PAYLOAD       5
#define OWLS_OFF_CRC           21

/* Return codes. 0 or a positive length on success, negative on error. */
#define OWLS_OK                0
#define OWLS_ERR_ARG          (-1)
#define OWLS_ERR_LEN          (-2)
#define OWLS_ERR_VERSION      (-3)
#define OWLS_ERR_TYPE         (-4)
#define OWLS_ERR_CRC          (-5)

enum owls_msg_type {
	OWLS_MSG_HEARTBEAT = 0x01,
	OWLS_MSG_DISPLAY   = 0x02,
	OWLS_MSG_TELEMETRY = 0x03,
	OWLS_MSG_SYNC      = 0x04,
};

/* Authority 0 is the Conductor/Artist (highest); 255 is an ordinary
 * participant with no elevated permissions.
 */
#define OWLS_AUTHORITY_CONDUCTOR   0
#define OWLS_AUTHORITY_PARTICIPANT 255

struct owls_frame {
	uint8_t  version;
	uint16_t source_id;
	uint8_t  msg_type;
	uint8_t  authority;
	uint8_t  payload[OWLS_PAYLOAD_LEN];
};

/* CRC16-CCITT (poly 0x1021, init 0xFFFF), used both for the frame check
 * field and for hashing UIDs down to 16-bit SOURCE_IDs.
 */
uint16_t owls_crc16(const uint8_t *data, size_t len);

/* Derive the 16-bit SOURCE_ID from a device UID (e.g. a 6-byte BLE
 * address). Deterministic: the same UID always maps to the same ID.
 */
uint16_t owls_source_id(const uint8_t *uid, size_t uid_len);

/* Serialize a frame. buf must hold at least OWLS_FRAME_LEN bytes.
 * Returns the encoded length (OWLS_FRAME_LEN) or a negative error.
 * The version field of the input struct is ignored; frames are always
 * emitted at OWLS_PROTOCOL_VERSION.
 */
int owls_frame_encode(const struct owls_frame *frame, uint8_t *buf, size_t buf_len);

/* Parse and validate a received frame: length, protocol version, known
 * message type, and CRC. Returns OWLS_OK or a negative error; *frame is
 * only valid on success.
 */
int owls_frame_decode(const uint8_t *buf, size_t len, struct owls_frame *frame);

/* Packet identity for deduplication: SOURCE_ID in the high 16 bits, the
 * frame CRC in the low 16. Two frames from the same sender with identical
 * content collapse to the same ID; any content change alters the CRC and
 * therefore the ID. buf must be a full encoded frame.
 */
uint32_t owls_packet_id(const uint8_t *buf, size_t len);

/*
 * Deduplication cache (spec section 4, "Managed Flooding"). Nodes cache
 * recent packet IDs and discard duplicates to keep the flood from echoing.
 * Entries expire after OWLS_DEDUP_EXPIRY_MS; when the cache is full the
 * oldest entry is evicted.
 */
#define OWLS_DEDUP_ENTRIES     16
#define OWLS_DEDUP_EXPIRY_MS   10000

struct owls_dedup_entry {
	uint32_t packet_id;
	int64_t  seen_at_ms;
	bool     in_use;
};

struct owls_dedup {
	struct owls_dedup_entry entries[OWLS_DEDUP_ENTRIES];
};

void owls_dedup_init(struct owls_dedup *cache);

/* Returns true if packet_id was already seen (and not yet expired) - the
 * caller should drop the packet. Otherwise records it as seen at now_ms
 * and returns false.
 */
bool owls_dedup_seen(struct owls_dedup *cache, uint32_t packet_id, int64_t now_ms);

/*
 * Heartbeat payload (spec section 1A). The heartbeat is the localization
 * primitive: hop_count grows as it floods outward from its origin, giving
 * every node a hop-distance coordinate; confidence reports how sure the
 * sender is of its own position estimate.
 *
 * Payload layout: [0] hop_count, [1] confidence, rest reserved (zero).
 */
struct owls_heartbeat {
	uint8_t hop_count;
	uint8_t confidence;
};

/* hop_count sentinel for a node with no path to an anchor yet. (A node a
 * genuine 255 hops out is indistinguishable from unreached; at that depth
 * its confidence has decayed to nothing anyway.)
 */
#define OWLS_HOP_UNREACHED UINT8_MAX

void owls_heartbeat_pack(const struct owls_heartbeat *hb,
			 uint8_t payload[OWLS_PAYLOAD_LEN]);
int owls_heartbeat_unpack(const uint8_t payload[OWLS_PAYLOAD_LEN],
			  struct owls_heartbeat *hb);

/* Prepare a received heartbeat frame for rebroadcast: increment hop_count
 * in place and refresh the CRC. Returns 1 if the frame should be relayed,
 * 0 if it should be dropped (hop count saturated), negative on error.
 */
int owls_heartbeat_relay_prepare(uint8_t *buf, size_t len);

/* Derive this node's own heartbeat from the fresh heartbeats of its
 * neighbors (the app layer's hop-count localization): an anchor is the
 * origin (hop 0, full confidence); otherwise the node sits one hop past
 * its best-positioned neighbor (lowest hop count, ties broken by higher
 * confidence), inheriting that neighbor's confidence decayed by ~1/8 per
 * hop. With no positioned neighbors the node is unreached.
 */
void owls_heartbeat_derive(struct owls_heartbeat *out,
			   const struct owls_heartbeat *neighbors,
			   size_t count, bool is_anchor);

/*
 * Display payload: a lean visual command (spec section 1B). ttl bounds the
 * flood (spec section 4); delay_per_hop_ms implements the app layer's
 * "intentional latency" so effects ripple at a chosen visual speed.
 *
 * Payload layout: [0] effect, [1-3] R/G/B, [4] ttl,
 *                 [5-6] delay_per_hop_ms (LE), rest reserved (zero).
 */
enum owls_effect {
	OWLS_EFFECT_SET   = 0x01,
	OWLS_EFFECT_FADE  = 0x02,
	OWLS_EFFECT_PULSE = 0x03,
	OWLS_EFFECT_WAVE  = 0x04,
};

struct owls_display {
	uint8_t  effect;
	uint8_t  r;
	uint8_t  g;
	uint8_t  b;
	uint8_t  ttl;
	uint16_t delay_per_hop_ms;
};

void owls_display_pack(const struct owls_display *cmd,
		       uint8_t payload[OWLS_PAYLOAD_LEN]);
int owls_display_unpack(const uint8_t payload[OWLS_PAYLOAD_LEN],
			struct owls_display *cmd);

/* Prepare a received display frame for rebroadcast: decrement its TTL in
 * place and refresh the CRC. Returns 1 if the frame should be relayed,
 * 0 if the TTL is exhausted (drop, don't relay), negative on error.
 */
int owls_display_relay_prepare(uint8_t *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* OWLS_H_ */
