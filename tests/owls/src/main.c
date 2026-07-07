/*
 * Unit tests for the OWLS network-layer frame codec and flooding helpers.
 *
 * Written as a Zephyr ztest suite (run with twister / native_sim), but the
 * module under test is OS-free, so the same file also builds on the host
 * against the shim in tests/owls/host/ - see tests/owls/host/Makefile.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "owls.h"

static struct owls_frame sample_frame(uint8_t msg_type)
{
	struct owls_frame frame = {
		.source_id = 0xBEEF,
		.msg_type = msg_type,
		.authority = 42,
	};

	for (size_t i = 0; i < OWLS_PAYLOAD_LEN; i++) {
		frame.payload[i] = (uint8_t)(0xA0 + i);
	}

	return frame;
}

/* --- Frame layout ------------------------------------------------------ */

ZTEST(owls, test_encode_layout_matches_spec)
{
	struct owls_frame frame = sample_frame(OWLS_MSG_DISPLAY);
	uint8_t buf[OWLS_FRAME_LEN];

	zassert_equal(owls_frame_encode(&frame, buf, sizeof(buf)), OWLS_FRAME_LEN,
		      "encode should return the full frame length");

	/* Field-by-field against the spec's byte-offset table. */
	zassert_equal(buf[0], OWLS_PROTOCOL_VERSION, "byte 0 is PROTOCOL_VER");
	zassert_equal(buf[1], 0xEF, "byte 1 is SOURCE_ID low byte (LE)");
	zassert_equal(buf[2], 0xBE, "byte 2 is SOURCE_ID high byte (LE)");
	zassert_equal(buf[3], OWLS_MSG_DISPLAY, "byte 3 is MSG_TYPE");
	zassert_equal(buf[4], 42, "byte 4 is AUTHORITY");
	zassert_mem_equal(&buf[5], frame.payload, OWLS_PAYLOAD_LEN,
			  "bytes 5-20 are the payload");

	uint16_t crc = owls_crc16(buf, 21);

	zassert_equal(buf[21], (uint8_t)(crc & 0xFF), "byte 21 is CRC low byte");
	zassert_equal(buf[22], (uint8_t)(crc >> 8), "byte 22 is CRC high byte");
}

ZTEST(owls, test_encode_decode_round_trip)
{
	struct owls_frame in = sample_frame(OWLS_MSG_TELEMETRY);
	struct owls_frame out;
	uint8_t buf[OWLS_FRAME_LEN];

	zassert_equal(owls_frame_encode(&in, buf, sizeof(buf)), OWLS_FRAME_LEN,
		      "encode failed");
	zassert_equal(owls_frame_decode(buf, sizeof(buf), &out), OWLS_OK,
		      "decode failed");

	zassert_equal(out.version, OWLS_PROTOCOL_VERSION, "version mismatch");
	zassert_equal(out.source_id, in.source_id, "source_id mismatch");
	zassert_equal(out.msg_type, in.msg_type, "msg_type mismatch");
	zassert_equal(out.authority, in.authority, "authority mismatch");
	zassert_mem_equal(out.payload, in.payload, OWLS_PAYLOAD_LEN,
			  "payload mismatch");
}

ZTEST(owls, test_encode_rejects_bad_args)
{
	struct owls_frame frame = sample_frame(OWLS_MSG_HEARTBEAT);
	uint8_t buf[OWLS_FRAME_LEN];

	zassert_equal(owls_frame_encode(NULL, buf, sizeof(buf)), OWLS_ERR_ARG,
		      "NULL frame should be rejected");
	zassert_equal(owls_frame_encode(&frame, NULL, OWLS_FRAME_LEN), OWLS_ERR_ARG,
		      "NULL buffer should be rejected");
	zassert_equal(owls_frame_encode(&frame, buf, OWLS_FRAME_LEN - 1),
		      OWLS_ERR_LEN, "short buffer should be rejected");

	frame.msg_type = 0x00;
	zassert_equal(owls_frame_encode(&frame, buf, sizeof(buf)), OWLS_ERR_TYPE,
		      "msg_type 0 should be rejected");
	frame.msg_type = OWLS_MSG_SYNC + 1;
	zassert_equal(owls_frame_encode(&frame, buf, sizeof(buf)), OWLS_ERR_TYPE,
		      "unknown msg_type should be rejected");
}

ZTEST(owls, test_decode_rejects_malformed_frames)
{
	struct owls_frame in = sample_frame(OWLS_MSG_SYNC);
	struct owls_frame out;
	uint8_t buf[OWLS_FRAME_LEN];

	zassert_equal(owls_frame_encode(&in, buf, sizeof(buf)), OWLS_FRAME_LEN,
		      "encode failed");

	zassert_equal(owls_frame_decode(buf, OWLS_FRAME_LEN - 1, &out),
		      OWLS_ERR_LEN, "truncated frame should be rejected");

	buf[0] = OWLS_PROTOCOL_VERSION + 1;
	zassert_equal(owls_frame_decode(buf, sizeof(buf), &out), OWLS_ERR_VERSION,
		      "future protocol version should be rejected");
	buf[0] = OWLS_PROTOCOL_VERSION;

	buf[3] = 0x7F;
	zassert_equal(owls_frame_decode(buf, sizeof(buf), &out), OWLS_ERR_TYPE,
		      "unknown msg_type should be rejected");
	buf[3] = OWLS_MSG_SYNC;

	/* Un-corrupted frame decodes again (CRC still matches: the fields
	 * above were restored to their original values).
	 */
	zassert_equal(owls_frame_decode(buf, sizeof(buf), &out), OWLS_OK,
		      "restored frame should decode");
}

ZTEST(owls, test_crc_detects_single_bit_corruption)
{
	struct owls_frame in = sample_frame(OWLS_MSG_DISPLAY);
	struct owls_frame out;
	uint8_t buf[OWLS_FRAME_LEN];
	uint8_t corrupted[OWLS_FRAME_LEN];

	zassert_equal(owls_frame_encode(&in, buf, sizeof(buf)), OWLS_FRAME_LEN,
		      "encode failed");

	/* Flip every bit position in the CRC-covered region, one at a time.
	 * Bits that land on VERSION or MSG_TYPE may fail those checks first;
	 * everything else must be caught by the CRC.
	 */
	for (size_t byte = 0; byte < OWLS_OFF_CRC; byte++) {
		for (int bit = 0; bit < 8; bit++) {
			memcpy(corrupted, buf, sizeof(buf));
			corrupted[byte] ^= (uint8_t)(1 << bit);

			zassert_true(owls_frame_decode(corrupted, sizeof(corrupted),
						       &out) < 0,
				     "bit flip at byte %u bit %d not detected",
				     (unsigned int)byte, bit);
		}
	}
}

/* --- Source ID hashing -------------------------------------------------- */

ZTEST(owls, test_source_id_is_deterministic_and_discriminates)
{
	const uint8_t addr_a[6] = { 0xC0, 0x01, 0x02, 0x03, 0x04, 0x05 };
	const uint8_t addr_b[6] = { 0xC0, 0x01, 0x02, 0x03, 0x04, 0x06 };

	zassert_equal(owls_source_id(addr_a, sizeof(addr_a)),
		      owls_source_id(addr_a, sizeof(addr_a)),
		      "same UID must always hash to the same SOURCE_ID");
	zassert_not_equal(owls_source_id(addr_a, sizeof(addr_a)),
			  owls_source_id(addr_b, sizeof(addr_b)),
			  "these two UIDs should hash to different SOURCE_IDs");
}

/* --- Packet identity & deduplication ------------------------------------ */

ZTEST(owls, test_packet_id_changes_with_content)
{
	struct owls_frame frame = sample_frame(OWLS_MSG_DISPLAY);
	uint8_t buf_a[OWLS_FRAME_LEN];
	uint8_t buf_b[OWLS_FRAME_LEN];

	zassert_equal(owls_frame_encode(&frame, buf_a, sizeof(buf_a)),
		      OWLS_FRAME_LEN, "encode failed");

	frame.payload[7] ^= 0xFF;
	zassert_equal(owls_frame_encode(&frame, buf_b, sizeof(buf_b)),
		      OWLS_FRAME_LEN, "encode failed");

	zassert_not_equal(owls_packet_id(buf_a, sizeof(buf_a)),
			  owls_packet_id(buf_b, sizeof(buf_b)),
			  "different content must produce different packet IDs");
	zassert_equal(owls_packet_id(buf_a, sizeof(buf_a)) >> 16, 0xBEEF,
		      "packet ID high half should be the SOURCE_ID");
}

ZTEST(owls, test_dedup_drops_duplicates_until_expiry)
{
	struct owls_dedup cache;

	owls_dedup_init(&cache);

	zassert_false(owls_dedup_seen(&cache, 0x12345678, 1000),
		      "first sighting is not a duplicate");
	zassert_true(owls_dedup_seen(&cache, 0x12345678, 1500),
		     "second sighting within the window is a duplicate");
	zassert_false(owls_dedup_seen(&cache, 0xCAFED00D, 1500),
		      "a different packet is not a duplicate");

	/* After the expiry window the same ID counts as new again. */
	zassert_false(owls_dedup_seen(&cache, 0x12345678,
				      1000 + OWLS_DEDUP_EXPIRY_MS + 1),
		      "expired entry should be treated as new");
}

ZTEST(owls, test_dedup_evicts_oldest_when_full)
{
	struct owls_dedup cache;
	int64_t now = 1000;

	owls_dedup_init(&cache);

	/* Fill the cache; ID i is inserted at time 1000 + i. */
	for (uint32_t i = 0; i < OWLS_DEDUP_ENTRIES; i++) {
		zassert_false(owls_dedup_seen(&cache, 0x1000 + i, now + i),
			      "insert %u should not be a duplicate", i);
	}

	/* One more distinct ID evicts the oldest (0x1000)... */
	zassert_false(owls_dedup_seen(&cache, 0x9999, now + OWLS_DEDUP_ENTRIES),
		      "new ID into a full cache is not a duplicate");
	zassert_false(owls_dedup_seen(&cache, 0x1000, now + OWLS_DEDUP_ENTRIES + 1),
		      "evicted ID should be treated as new");

	/* ...while a recent entry survives the churn. (Re-checking 0x1000
	 * above re-inserted it, evicting 0x1001 in turn, so probe a newer ID.)
	 */
	zassert_true(owls_dedup_seen(&cache, 0x1000 + OWLS_DEDUP_ENTRIES - 1,
				     now + OWLS_DEDUP_ENTRIES + 2),
		     "recent non-evicted ID should still be a duplicate");
}

/* --- Heartbeat ----------------------------------------------------------- */

ZTEST(owls, test_heartbeat_payload_round_trip)
{
	struct owls_heartbeat in = { .hop_count = 3, .confidence = 200 };
	struct owls_heartbeat out;
	uint8_t payload[OWLS_PAYLOAD_LEN];

	owls_heartbeat_pack(&in, payload);
	zassert_equal(owls_heartbeat_unpack(payload, &out), OWLS_OK,
		      "unpack failed");
	zassert_equal(out.hop_count, in.hop_count, "hop_count mismatch");
	zassert_equal(out.confidence, in.confidence, "confidence mismatch");

	for (size_t i = 2; i < OWLS_PAYLOAD_LEN; i++) {
		zassert_equal(payload[i], 0, "reserved payload byte %u not zero",
			      (unsigned int)i);
	}
}

ZTEST(owls, test_heartbeat_relay_increments_hop_count)
{
	struct owls_frame frame = sample_frame(OWLS_MSG_HEARTBEAT);
	struct owls_heartbeat hb = { .hop_count = 0, .confidence = 255 };
	struct owls_frame decoded;
	struct owls_heartbeat relayed;
	uint8_t buf[OWLS_FRAME_LEN];

	owls_heartbeat_pack(&hb, frame.payload);
	zassert_equal(owls_frame_encode(&frame, buf, sizeof(buf)), OWLS_FRAME_LEN,
		      "encode failed");

	zassert_equal(owls_heartbeat_relay_prepare(buf, sizeof(buf)), 1,
		      "fresh heartbeat should be relayed");

	/* The relayed frame must still be a valid OWLS frame (CRC refreshed)
	 * and carry the incremented hop count.
	 */
	zassert_equal(owls_frame_decode(buf, sizeof(buf), &decoded), OWLS_OK,
		      "relayed heartbeat should still decode");
	zassert_equal(owls_heartbeat_unpack(decoded.payload, &relayed), OWLS_OK,
		      "unpack failed");
	zassert_equal(relayed.hop_count, 1, "hop_count should have incremented");
	zassert_equal(relayed.confidence, 255, "confidence should be untouched");
}

ZTEST(owls, test_heartbeat_relay_stops_at_saturated_hop_count)
{
	struct owls_frame frame = sample_frame(OWLS_MSG_HEARTBEAT);
	struct owls_heartbeat hb = { .hop_count = 255, .confidence = 10 };
	uint8_t buf[OWLS_FRAME_LEN];
	uint8_t before[OWLS_FRAME_LEN];

	owls_heartbeat_pack(&hb, frame.payload);
	zassert_equal(owls_frame_encode(&frame, buf, sizeof(buf)), OWLS_FRAME_LEN,
		      "encode failed");
	memcpy(before, buf, sizeof(buf));

	zassert_equal(owls_heartbeat_relay_prepare(buf, sizeof(buf)), 0,
		      "saturated heartbeat should not be relayed");
	zassert_mem_equal(buf, before, sizeof(buf),
			  "dropped frame must not be modified");
}

ZTEST(owls, test_heartbeat_derive_anchor_is_origin)
{
	/* An anchor is the origin regardless of what its neighbors claim. */
	struct owls_heartbeat neighbors[] = { { .hop_count = 3, .confidence = 10 } };
	struct owls_heartbeat out;

	owls_heartbeat_derive(&out, neighbors, 1, true);
	zassert_equal(out.hop_count, 0, "anchor is hop 0");
	zassert_equal(out.confidence, 255, "anchor has full confidence");
}

ZTEST(owls, test_heartbeat_derive_unreached_without_positioned_neighbors)
{
	struct owls_heartbeat unreached[] = {
		{ .hop_count = OWLS_HOP_UNREACHED, .confidence = 200 },
		{ .hop_count = OWLS_HOP_UNREACHED, .confidence = 50 },
	};
	struct owls_heartbeat out;

	owls_heartbeat_derive(&out, NULL, 0, false);
	zassert_equal(out.hop_count, OWLS_HOP_UNREACHED,
		      "no neighbors means unreached");
	zassert_equal(out.confidence, 0, "unreached has zero confidence");

	/* Unreached neighbors can't position us either. */
	owls_heartbeat_derive(&out, unreached, 2, false);
	zassert_equal(out.hop_count, OWLS_HOP_UNREACHED,
		      "unreached neighbors can't provide a hop distance");
	zassert_equal(out.confidence, 0, "confidence stays zero");
}

ZTEST(owls, test_heartbeat_derive_sits_one_hop_past_best_neighbor)
{
	struct owls_heartbeat neighbors[] = {
		{ .hop_count = 5, .confidence = 100 },
		{ .hop_count = 2, .confidence = 50 },
		{ .hop_count = 9, .confidence = 255 },
		{ .hop_count = OWLS_HOP_UNREACHED, .confidence = 255 },
	};
	struct owls_heartbeat out;

	owls_heartbeat_derive(&out, neighbors, 4, false);
	zassert_equal(out.hop_count, 3, "one hop past the lowest-hop neighbor");
	zassert_equal(out.confidence, 50 - (50 >> 3),
		      "confidence inherited from that neighbor, decayed 1/8");
}

ZTEST(owls, test_heartbeat_derive_tie_prefers_higher_confidence)
{
	struct owls_heartbeat neighbors[] = {
		{ .hop_count = 2, .confidence = 50 },
		{ .hop_count = 2, .confidence = 200 },
	};
	struct owls_heartbeat out;

	owls_heartbeat_derive(&out, neighbors, 2, false);
	zassert_equal(out.hop_count, 3, "hop count from tied neighbors");
	zassert_equal(out.confidence, 200 - (200 >> 3),
		      "equal-hop tie should inherit from the more confident one");
}

ZTEST(owls, test_heartbeat_derive_decay_chain_from_anchor)
{
	/* Anchor -> child -> grandchild: hop grows, confidence decays. */
	struct owls_heartbeat anchor;
	struct owls_heartbeat child;
	struct owls_heartbeat grandchild;

	owls_heartbeat_derive(&anchor, NULL, 0, true);
	owls_heartbeat_derive(&child, &anchor, 1, false);
	owls_heartbeat_derive(&grandchild, &child, 1, false);

	zassert_equal(child.hop_count, 1, "anchor-adjacent node is hop 1");
	zassert_equal(child.confidence, 224, "255 decayed by 1/8 is 224");
	zassert_equal(grandchild.hop_count, 2, "next ring is hop 2");
	zassert_equal(grandchild.confidence, 196, "224 decayed by 1/8 is 196");
}

/* --- Display commands ---------------------------------------------------- */

ZTEST(owls, test_display_payload_round_trip)
{
	struct owls_display in = {
		.effect = OWLS_EFFECT_FADE,
		.r = 0x11, .g = 0x22, .b = 0x33,
		.ttl = 10,
		.delay_per_hop_ms = 250,
	};
	struct owls_display out;
	uint8_t payload[OWLS_PAYLOAD_LEN];

	owls_display_pack(&in, payload);
	zassert_equal(owls_display_unpack(payload, &out), OWLS_OK, "unpack failed");
	zassert_equal(out.effect, in.effect, "effect mismatch");
	zassert_equal(out.r, in.r, "red mismatch");
	zassert_equal(out.g, in.g, "green mismatch");
	zassert_equal(out.b, in.b, "blue mismatch");
	zassert_equal(out.ttl, in.ttl, "ttl mismatch");
	zassert_equal(out.delay_per_hop_ms, in.delay_per_hop_ms, "delay mismatch");
}

ZTEST(owls, test_display_relay_decrements_ttl_to_zero_then_drops)
{
	struct owls_frame frame = sample_frame(OWLS_MSG_DISPLAY);
	struct owls_display cmd = {
		.effect = OWLS_EFFECT_WAVE,
		.r = 0x00, .g = 0x00, .b = 0xFF,
		.ttl = 2,
		.delay_per_hop_ms = 100,
	};
	struct owls_frame decoded;
	struct owls_display relayed;
	uint8_t buf[OWLS_FRAME_LEN];

	owls_display_pack(&cmd, frame.payload);
	zassert_equal(owls_frame_encode(&frame, buf, sizeof(buf)), OWLS_FRAME_LEN,
		      "encode failed");

	/* Hop 1: ttl 2 -> 1, relay. Hop 2: ttl 1 -> 0, relay one last time. */
	zassert_equal(owls_display_relay_prepare(buf, sizeof(buf)), 1,
		      "ttl=2 frame should relay");
	zassert_equal(owls_display_relay_prepare(buf, sizeof(buf)), 1,
		      "ttl=1 frame should relay");

	zassert_equal(owls_frame_decode(buf, sizeof(buf), &decoded), OWLS_OK,
		      "relayed frame should still decode");
	zassert_equal(owls_display_unpack(decoded.payload, &relayed), OWLS_OK,
		      "unpack failed");
	zassert_equal(relayed.ttl, 0, "ttl should have reached zero");
	zassert_equal(relayed.b, 0xFF, "color must be untouched by relaying");

	/* Hop 3: ttl exhausted, drop. */
	zassert_equal(owls_display_relay_prepare(buf, sizeof(buf)), 0,
		      "ttl=0 frame should be dropped");
}

ZTEST(owls, test_relay_rejects_wrong_type_and_corrupt_frames)
{
	struct owls_frame frame = sample_frame(OWLS_MSG_HEARTBEAT);
	uint8_t buf[OWLS_FRAME_LEN];

	zassert_equal(owls_frame_encode(&frame, buf, sizeof(buf)), OWLS_FRAME_LEN,
		      "encode failed");

	zassert_equal(owls_display_relay_prepare(buf, sizeof(buf)), OWLS_ERR_TYPE,
		      "display relay must reject a heartbeat frame");

	buf[10] ^= 0xFF;
	zassert_equal(owls_heartbeat_relay_prepare(buf, sizeof(buf)), OWLS_ERR_CRC,
		      "relay must reject a corrupt frame");
}

ZTEST_SUITE(owls, NULL, NULL, NULL, NULL, NULL);
