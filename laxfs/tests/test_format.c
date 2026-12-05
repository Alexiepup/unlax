// SPDX-License-Identifier: GPL-2.0-or-later
/* test_format.c - round trips and rejection of damaged on-disk structures. */
#include <laxfs/crc32c.h>
#include <laxfs/format.h>
#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond, ...) do { \
	if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
		fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } \
} while (0)

static struct laxfs_super sample_super(uint64_t gen)
{
	struct laxfs_super sb;

	memset(&sb, 0, sizeof(sb));
	sb.version_major = 1;
	sb.version_minor = 0;
	memset(sb.uuid, 0x5a, sizeof(sb.uuid));
	strcpy((char *)sb.label, "root");
	sb.generation = gen;
	sb.total_blocks = 1u << 20;
	sb.block_shift = LAXFS_BLOCK_SHIFT;
	sb.node_shift = LAXFS_NODE_SHIFT;
	sb.segment_shift = LAXFS_SEGMENT_SHIFT;
	sb.ag_count = 4;
	sb.mode = LAXFS_MODE_CONVENTIONAL;
	sb.root_tree_addr = 0x400000;
	sb.journal_start = 2u << 20;
	sb.journal_len = 256u << 20;
	sb.journal_head_seq = 7;
	sb.free_pending_addr = 0;
	return sb;
}

static void test_super(void)
{
	uint8_t slot[LAXFS_SB_SLOT_SIZE];
	struct laxfs_super a = sample_super(42), b;
	int rc;

	CHECK(laxfs_super_encode(&a, slot) == LAXFS_OK, "encode");
	rc = laxfs_super_decode(slot, &b);
	CHECK(rc == LAXFS_OK, "decode rc=%d", rc);
	CHECK(b.generation == 42 && b.total_blocks == a.total_blocks, "fields differ");
	CHECK(b.root_tree_addr == a.root_tree_addr && b.journal_len == a.journal_len, "tree fields");
	CHECK(memcmp(b.uuid, a.uuid, sizeof(a.uuid)) == 0, "uuid");
	CHECK(strcmp((char *)b.label, "root") == 0, "label");

	/* A flipped bit anywhere in the checksummed region is caught. */
	slot[100] ^= 0x01;
	CHECK(laxfs_super_decode(slot, &b) == LAXFS_EBADFMT, "bit flip not caught");
	slot[100] ^= 0x01;

	/* Wrong magic. */
	slot[0] ^= 0xff;
	CHECK(laxfs_super_decode(slot, &b) == LAXFS_EBADFMT, "bad magic not caught");
	slot[0] ^= 0xff;

	/* Unknown incompat feature: refused as incompatible, not as corrupt. */
	{
		struct laxfs_super c = sample_super(1);
		c.feat_incompat = 1ull << 40;
		laxfs_super_encode(&c, slot);
		CHECK(laxfs_super_decode(slot, &b) == LAXFS_EINCOMPAT, "incompat not refused");
	}

	/* Geometry the code cannot use. */
	{
		struct laxfs_super c = sample_super(1);
		c.block_shift = 9;
		laxfs_super_encode(&c, slot);
		CHECK(laxfs_super_decode(slot, &b) == LAXFS_EBADFMT, "512-byte blocks accepted");
	}
}

static void test_super_ring(void)
{
	static uint8_t ring[LAXFS_SB_RING_SLOTS * LAXFS_SB_SLOT_SIZE];
	unsigned best = 999;
	struct laxfs_super sb;

	memset(ring, 0, sizeof(ring));
	/* Generations 10, 11, 12 in slots 3, 4, 5; slot 5 is then torn. */
	for (unsigned i = 0; i < 3; i++) {
		struct laxfs_super s = sample_super(10 + i);
		laxfs_super_encode(&s, ring + (size_t)(3 + i) * LAXFS_SB_SLOT_SIZE);
	}
	CHECK(laxfs_super_pick(ring, LAXFS_SB_RING_SLOTS, &best) == LAXFS_OK, "pick failed");
	CHECK(best == 5, "expected slot 5, got %u", best);

	ring[5 * LAXFS_SB_SLOT_SIZE + 200] ^= 0x10;
	CHECK(laxfs_super_pick(ring, LAXFS_SB_RING_SLOTS, &best) == LAXFS_OK && best == 4,
	      "torn slot 5 should fall back to slot 4, got %u", best);
	CHECK(laxfs_super_decode(ring + 4 * LAXFS_SB_SLOT_SIZE, &sb) == LAXFS_OK &&
	      sb.generation == 11, "slot 4 generation");

	memset(ring, 0, sizeof(ring));
	CHECK(laxfs_super_pick(ring, LAXFS_SB_RING_SLOTS, &best) == LAXFS_EBADFMT,
	      "empty ring must not pick a slot");
}

static void test_node(void)
{
	static uint8_t node[LAXFS_NODE_SIZE];
	struct laxfs_node_hdr h = {0}, g;
	int rc;

	h.generation = 9;
	h.logical_addr = 0x800000;
	h.tree_id = 3;
	h.owner_ino = 0;
	h.level = 1;
	h.nritems = 17;
	h.flags = 0x2;
	memset(h.fsid, 0xab, sizeof(h.fsid));

	memset(node, 0, sizeof(node));
	CHECK(laxfs_node_hdr_encode(&h, node, sizeof(node)) == LAXFS_OK, "node encode");
	memset(node + LAXFS_NODE_HDR_SIZE, 0x3c, sizeof(node) - LAXFS_NODE_HDR_SIZE);
	CHECK(laxfs_node_seal(node, sizeof(node)) == LAXFS_OK, "seal");
	CHECK(laxfs_node_verify(node, sizeof(node)) == LAXFS_OK, "verify fresh node");

	rc = laxfs_node_hdr_decode(node, sizeof(node), &g);
	CHECK(rc == LAXFS_OK, "hdr decode rc=%d", rc);
	CHECK(g.generation == 9 && g.logical_addr == 0x800000 && g.level == 1, "hdr fields");
	CHECK(g.nritems == 17 && g.flags == 0x2 && g.tree_id == 3, "hdr counts");
	CHECK(memcmp(g.fsid, h.fsid, sizeof(g.fsid)) == 0, "fsid");

	/* A change in the item area breaks the node CRC. */
	node[LAXFS_NODE_SIZE - 1] ^= 0x01;
	CHECK(laxfs_node_verify(node, sizeof(node)) == LAXFS_EBADFMT, "item damage not caught");
	node[LAXFS_NODE_SIZE - 1] ^= 0x01;

	/* A change in the header (generation) breaks it too. */
	node[8] ^= 0x01;
	CHECK(laxfs_node_verify(node, sizeof(node)) == LAXFS_EBADFMT, "header damage not caught");
}

static void test_inode(void)
{
	uint8_t buf[LAXFS_INODE_SIZE];
	struct laxfs_inode a, b;

	memset(&a, 0, sizeof(a));
	a.ino = 4242;
	a.mode = 0100644;
	a.uid = 1000;
	a.gid = 100;
	a.nlink = 2;
	a.flags = 0x10;
	a.size = 0x123456789ull;
	a.blocks = 77;
	a.atime_s = 1; a.mtime_s = 2; a.ctime_s = 3; a.btime_s = 4;
	a.atime_ns = 5; a.mtime_ns = 6; a.ctime_ns = 7; a.btime_ns = 999999999u;
	a.generation = 0xdeadbeefcafeull;
	a.project_id = 9; a.rdev = 0x0801;
	a.xattr_root = 0x111000; a.extent_root = 0x222000;
	a.csum_type = 0; a.compress_type = 1; a.enc_type = 2;

	CHECK(laxfs_inode_encode(&a, buf, sizeof(buf)) == LAXFS_OK, "inode encode");
	CHECK(laxfs_inode_decode(buf, sizeof(buf), &b) == LAXFS_OK, "inode decode");
	CHECK(memcmp(&a, &b, sizeof(a)) == 0, "inode round trip differs");
	/* Reserved tail is zero, so the record can grow without old data leaking in. */
	CHECK(buf[LAXFS_INODE_SIZE - 1] == 0 && buf[127] == 0, "reserved bytes not zero");
	CHECK(laxfs_inode_encode(&a, buf, 100) == LAXFS_EINVAL, "short buffer accepted");
}

static void test_extent(void)
{
	uint8_t buf[LAXFS_EXTENT_VAL_SIZE];
	struct laxfs_extent_val a = { 0x7000, 512, LAXFS_EXT_UNWRITTEN }, b;

	CHECK(laxfs_extent_encode(&a, buf, sizeof(buf)) == LAXFS_OK, "extent encode");
	CHECK(laxfs_extent_decode(buf, sizeof(buf), &b) == LAXFS_OK, "extent decode");
	CHECK(b.phys_block == 0x7000 && b.length_blocks == 512 && b.flags == LAXFS_EXT_UNWRITTEN,
	      "extent fields");

	a.length_blocks = 0;
	laxfs_extent_encode(&a, buf, sizeof(buf));
	CHECK(laxfs_extent_decode(buf, sizeof(buf), &b) == LAXFS_EBADFMT, "zero length accepted");

	a.length_blocks = LAXFS_EXTENT_MAX_BLOCKS + 1;
	laxfs_extent_encode(&a, buf, sizeof(buf));
	CHECK(laxfs_extent_decode(buf, sizeof(buf), &b) == LAXFS_EBADFMT, "over-long extent accepted");

	a.length_blocks = 8;
	a.flags = 0x100;
	laxfs_extent_encode(&a, buf, sizeof(buf));
	CHECK(laxfs_extent_decode(buf, sizeof(buf), &b) == LAXFS_EBADFMT, "unknown flag accepted");
}

static void test_log(void)
{
	uint8_t buf[256], out[256];
	struct laxfs_log_hdr h = { 77, 5, LAXFS_LOG_EXTENT_ADD, 0 }, g;
	const uint8_t *payload;
	size_t n = 0, used = 0;
	int rc;
	uint8_t body[16];

	memset(body, 0x11, sizeof(body));
	h.len = sizeof(body);
	CHECK(laxfs_log_encode(&h, body, buf, sizeof(buf), &n) == LAXFS_OK, "log encode");
	CHECK(n == LAXFS_LOG_HDR_SIZE + sizeof(body), "record length %zu", n);

	/* Two records back to back; a scanner steps by out_len. */
	h.seq = 78; h.type = LAXFS_LOG_COMMIT; h.len = 0;
	laxfs_log_encode(&h, NULL, buf + n, sizeof(buf) - n, &used);
	rc = laxfs_log_decode(buf, sizeof(buf), &g, &payload, &n);
	CHECK(rc == LAXFS_OK && g.seq == 77 && g.type == LAXFS_LOG_EXTENT_ADD, "first record rc=%d", rc);
	CHECK(g.len == 16 && payload[0] == 0x11 && payload[15] == 0x11, "payload");
	rc = laxfs_log_decode(buf + n, sizeof(buf) - n, &g, &payload, &used);
	CHECK(rc == LAXFS_OK && g.seq == 78 && g.type == LAXFS_LOG_COMMIT && used == LAXFS_LOG_HDR_SIZE,
	      "second record rc=%d", rc);

	/* A torn tail: the payload is cut short, so decode refuses it. */
	rc = laxfs_log_decode(buf, LAXFS_LOG_HDR_SIZE + 4, &g, &payload, &n);
	CHECK(rc == LAXFS_EBADFMT, "torn tail accepted");

	/* A flipped payload byte fails the CRC. */
	memcpy(out, buf, LAXFS_LOG_HDR_SIZE + 16);
	out[LAXFS_LOG_HDR_SIZE + 3] ^= 0x40;
	rc = laxfs_log_decode(out, LAXFS_LOG_HDR_SIZE + 16, &g, &payload, &n);
	CHECK(rc == LAXFS_EBADFMT, "payload corruption accepted");

	/* Zeroed space (never written) is not a record. */
	memset(out, 0, sizeof(out));
	CHECK(laxfs_log_decode(out, sizeof(out), &g, &payload, &n) == LAXFS_EBADFMT,
	      "zeroed space read as a record");
}

int main(void)
{
	test_super();
	test_super_ring();
	test_node();
	test_inode();
	test_extent();
	test_log();

	if (failures) {
		fprintf(stderr, "format: %d failure(s)\n", failures);
		return 1;
	}
	printf("format: ok\n");
	return 0;
}
