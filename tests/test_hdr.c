/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests for oa_tc6_hdr.h: header and footer fields and parity.
 *
 * The expected words were worked out from the field layouts in TC6 7.3.6
 * (data header), 7.3.7 (data footer) and 7.4.1 (control header) and the
 * parity rule in 8.5.2, separately from the code under test.
 */

#include <inttypes.h>
#include <stdint.h>

#include "oa_tc6_hdr.h"
#include "t.h"

/* Reference parity, written differently from the code under test. */
static unsigned int
ones(uint32_t w)
{
	unsigned int i, n;

	n = 0;
	for (i = 0; i < 32; i++)
		n += (w >> i) & 1;
	return (n);
}

/* A fixed xorshift32 sequence, so every run checks the same words. */
static uint32_t
next_rand(uint32_t *state)
{
	uint32_t x;

	x = *state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*state = x;
	return (x);
}

struct ctrl_vec {
	const char *name;
	bool wnr;
	unsigned int mms;
	unsigned int addr;
	unsigned int count;
	uint32_t want;
};

static const struct ctrl_vec ctrl_vecs[] = {
	{ "read MMS0 0x0000 IDVER", false, 0, 0x0000, 1, 0x00000001 },
	{ "read MMS0 0x0001 PHYID", false, 0, 0x0001, 1, 0x00000100 },
	{ "read MMS0 0x0008 STATUS0", false, 0, 0x0008, 1, 0x00000800 },
	{ "write MMS0 0x0003 RESET", true, 0, 0x0003, 1, 0x20000300 },
	{ "write MMS0 0x0004 CONFIG0", true, 0, 0x0004, 1, 0x20000401 },
	{ "write MMS0 0x0008 STATUS0", true, 0, 0x0008, 1, 0x20000801 },
	{ "read MMS10 0x0094 DEVID", false, 10, 0x0094, 1, 0x0a009400 },
	{ "write MMS1 0x0000 MAC_NCR", true, 1, 0x0000, 1, 0x21000001 },
	{ "write MMS4 0xCA01 PLCA_CTRL0", true, 4, 0xca01, 1, 0x24ca0100 },
	{ "read MMS0 0x0000, 4 registers", false, 0, 0x0000, 4, 0x00000007 },
};

struct data_vec {
	const char *name;
	uint32_t flags;
	unsigned int swo;
	unsigned int ebo;
	uint32_t want;
};

static const struct data_vec data_vecs[] = {
	{ "empty poll", 0, 0, 0, 0x80000000 },
	{ "poll with NORX", OA_TC6_HDR_NORX, 0, 0, 0xa0000001 },
	{ "60-byte frame in one chunk",
	    OA_TC6_HDR_DV | OA_TC6_HDR_SV | OA_TC6_HDR_EV, 0, 59, 0x80307b00 },
	{ "first chunk of a long frame", OA_TC6_HDR_DV | OA_TC6_HDR_SV, 0, 0,
	    0x80300000 },
	{ "middle chunk", OA_TC6_HDR_DV, 0, 0, 0x80200001 },
	{ "last chunk ending at byte 9", OA_TC6_HDR_DV | OA_TC6_HDR_EV, 0, 9,
	    0x80204900 },
};

/* Single-bit footer flags, to compare all at once. */
#define FTR_FLAGS                                                              \
	(OA_TC6_FTR_EXST | OA_TC6_FTR_HDRB | OA_TC6_FTR_SYNC | OA_TC6_FTR_DV | \
	    OA_TC6_FTR_SV | OA_TC6_FTR_FD | OA_TC6_FTR_EV | OA_TC6_FTR_RTSA |  \
	    OA_TC6_FTR_RTSP)

struct ftr_vec {
	const char *name;
	uint32_t word;
	uint32_t flags;
	unsigned int rca;
	unsigned int swo;
	unsigned int ebo;
	unsigned int txc;
};

static const struct ftr_vec ftr_vecs[] = {
	{ "idle", 0x2000003f, OA_TC6_FTR_SYNC, 0, 0, 0, 31 },
	{ "just after reset", 0x8000003f, OA_TC6_FTR_EXST, 0, 0, 0, 31 },
	{ "RX start chunk", 0x2230003e,
	    OA_TC6_FTR_SYNC | OA_TC6_FTR_DV | OA_TC6_FTR_SV, 2, 0, 0, 31 },
	{ "RX end chunk", 0x20205b3f,
	    OA_TC6_FTR_SYNC | OA_TC6_FTR_DV | OA_TC6_FTR_EV, 0, 0, 27, 31 },
	{ "header bad", 0xc0000001, OA_TC6_FTR_EXST | OA_TC6_FTR_HDRB, 0, 0, 0,
	    0 },
};

static void
test_ctrl_golden(void)
{
	const struct ctrl_vec *v;
	size_t i;

	for (i = 0; i < T_NCASES(ctrl_vecs); i++) {
		v = &ctrl_vecs[i];
		if (!T_EQ_U32(oa_tc6_ctrl_hdr(v->wnr, v->mms, v->addr,
				  v->count),
			v->want))
			t_diag("vector: %s", v->name);
	}
}

static void
test_data_golden(void)
{
	const struct data_vec *v;
	size_t i;

	for (i = 0; i < T_NCASES(data_vecs); i++) {
		v = &data_vecs[i];
		if (!T_EQ_U32(oa_tc6_data_hdr(v->flags, v->swo, v->ebo),
			v->want))
			t_diag("vector: %s", v->name);
	}
}

static void
test_ftr_golden(void)
{
	const struct ftr_vec *v;
	size_t i;
	bool ok;

	for (i = 0; i < T_NCASES(ftr_vecs); i++) {
		v = &ftr_vecs[i];
		ok = T_ASSERT(oa_tc6_parity_ok(v->word));
		ok &= T_EQ_U32(v->word & FTR_FLAGS, v->flags);
		ok &= T_EQ_U32(OA_TC6_GET(v->word, OA_TC6_FTR_RCA), v->rca);
		ok &= T_EQ_U32(OA_TC6_GET(v->word, OA_TC6_FTR_SWO), v->swo);
		ok &= T_EQ_U32(OA_TC6_GET(v->word, OA_TC6_FTR_EBO), v->ebo);
		ok &= T_EQ_U32(OA_TC6_GET(v->word, OA_TC6_FTR_TXC), v->txc);
		if (!ok)
			t_diag("vector: %s", v->name);
	}
}

static void
test_hdr_bad_word(void)
{
	T_EQ_U32(OA_TC6_HDR_BAD_WORD, 0xc0000001);
	T_ASSERT(oa_tc6_parity_ok(OA_TC6_HDR_BAD_WORD));
}

/* Every golden word has good parity, and any single flipped bit breaks it. */
static void
test_parity_golden(void)
{
	uint32_t words[T_NCASES(ctrl_vecs) + T_NCASES(data_vecs) +
	    T_NCASES(ftr_vecs)];
	size_t i, n;
	unsigned int bit;

	n = 0;
	for (i = 0; i < T_NCASES(ctrl_vecs); i++)
		words[n++] = ctrl_vecs[i].want;
	for (i = 0; i < T_NCASES(data_vecs); i++)
		words[n++] = data_vecs[i].want;
	for (i = 0; i < T_NCASES(ftr_vecs); i++)
		words[n++] = ftr_vecs[i].word;

	for (i = 0; i < n; i++) {
		if (!T_ASSERT(oa_tc6_parity_ok(words[i])))
			t_diag("word 0x%08" PRIx32, words[i]);
		for (bit = 0; bit < 32; bit++) {
			if (!T_ASSERT(
				!oa_tc6_parity_ok(words[i] ^ (1u << bit))))
				t_diag("word 0x%08" PRIx32 ", bit %u", words[i],
				    bit);
		}
	}
}

/*
 * Pseudo-random words against the reference count: the check agrees with
 * it, and setting parity changes only bit 0 and gives an odd count.
 */
static void
test_parity_random(void)
{
	uint32_t state, w, p;
	unsigned int i;
	bool ok;

	state = 0x2545f491;
	for (i = 0; i < 100000; i++) {
		w = next_rand(&state);
		p = oa_tc6_set_parity(w);
		ok = T_ASSERT(oa_tc6_parity_ok(w) == (ones(w) % 2 == 1));
		ok &= T_EQ_U32(ones(p) % 2, 1);
		ok &= T_EQ_U32(p & ~OA_TC6_P, w & ~OA_TC6_P);
		if (!ok) {
			t_diag("word 0x%08" PRIx32, w);
			return;
		}
	}
}

/* Largest values fill their fields exactly; wider ones are cut. */
static void
test_ctrl_fields(void)
{
	uint32_t h;

	h = oa_tc6_ctrl_hdr(true, 15, 0xffff, OA_TC6_CTRL_MAX_REGS);
	T_EQ_U32(h, 0x2fffffff);
	T_EQ_U32(OA_TC6_GET(h, OA_TC6_CTRL_LEN), 127);

	h = oa_tc6_ctrl_hdr(false, 0x1f, 0x1ffff, 1);
	T_EQ_U32(h, oa_tc6_ctrl_hdr(false, 15, 0xffff, 1));
	T_EQ_U32(h &
		(OA_TC6_DNC | OA_TC6_CTRL_HDRB | OA_TC6_CTRL_WNR |
		    OA_TC6_CTRL_AID | OA_TC6_CTRL_LEN_MASK),
	    0);
}

/* SWO and EBO only appear with SV and EV; other flag bits are ignored. */
static void
test_data_fields(void)
{
	T_EQ_U32(oa_tc6_data_hdr(OA_TC6_HDR_DV, 3, 9),
	    oa_tc6_data_hdr(OA_TC6_HDR_DV, 0, 0));
	T_EQ_U32(oa_tc6_data_hdr(OA_TC6_HDR_DV | OA_TC6_HDR_SV, 3, 9),
	    0x80330000);
	T_EQ_U32(oa_tc6_data_hdr(OA_TC6_HDR_DV | OA_TC6_HDR_EV, 3, 9),
	    0x80204900);
	T_EQ_U32(oa_tc6_data_hdr(0xffffffff, 15, 63), 0xa03f7f00);
	T_EQ_U32(oa_tc6_data_hdr(OA_TC6_HDR_SEQ | OA_TC6_HDR_TSC_MASK, 0, 0),
	    0x80000000);
}

static const struct t_case cases[] = {
	T_CASE(test_ctrl_golden),
	T_CASE(test_data_golden),
	T_CASE(test_ftr_golden),
	T_CASE(test_hdr_bad_word),
	T_CASE(test_parity_golden),
	T_CASE(test_parity_random),
	T_CASE(test_ctrl_fields),
	T_CASE(test_data_fields),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
