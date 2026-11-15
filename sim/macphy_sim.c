/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Simulated LAN8650/1 MAC-PHY. See macphy_sim.h for what is modelled and
 * which documents it follows. Section numbers below refer to those
 * documents (TC6, DS, AN).
 *
 * The field definitions here are this file's own, taken from the
 * documents; they deliberately do not come from the driver's headers.
 */

#include <string.h>

#include "macphy_sim.h"

/* Header and footer bits, TC6 7.3.6, 7.3.7, 7.4.1. */
#define DNC	   0x80000000u
#define C_WNR	   0x20000000u
#define C_AID	   0x10000000u
#define F_EXST	   0x80000000u
#define F_SYNC	   0x20000000u
#define HDR_BAD	   0xc0000001u /* TC6 7.5.1 */
#define NOT_ANSWER 0xffffffffu

/* MMS 0 register addresses, TC6 9.2 Table 7. */
#define A_RESET	  0x0003
#define A_CONFIG0 0x0004
#define A_STATUS0 0x0008
#define A_STATUS1 0x0009
#define A_BUFSTS  0x000b
#define A_IMASK0  0x000c
#define A_IMASK1  0x000d

/* Bits used by the simulator itself. */
#define RESET_SWRESET  0x00000001u /* TC6 9.2.4 */
#define CONFIG0_SYNC   0x00008000u /* TC6 9.2.5, DS 11.1.5 */
#define CONFIG0_PROTE  0x00000020u
#define CONFIG0_BPS    0x00000007u
#define STATUS0_CDPE   0x00001000u /* TC6 9.2.8, DS 11.1.6 */
#define STATUS0_RESETC 0x00000040u
#define STATUS0_HDRE   0x00000020u
#define STATUS0_LOFE   0x00000010u

/* AN1760 indirect read registers, MMS 4 (AN, "Indirect Read"). */
#define A_IR_ADDR  0x00d8
#define A_IR_DATA  0x00d9
#define A_IR_CTRL  0x00da
#define IR_CTRL_GO 0x0002

/* Longest control command: 128 registers, protected (TC6 7.4.4). */
#define MAX_CMD_WORDS (2 * 128 + 2)

/*
 * One register: its reset value and which bits each kind of write
 * changes (DS 1.3 bit types). Bits in none of the masks are read-only.
 * rw: R/W. w1c: R/W1C, a 1 clears. w1s: R/W1S, a 1 sets and nothing
 * clears it until reset. sc: R/W SC, a 1 starts an action and the bit
 * reads 0.
 */
struct sim_reg_def {
	uint8_t mms;
	uint16_t addr;
	uint32_t reset;
	uint32_t rw;
	uint32_t w1c;
	uint32_t w1s;
	uint32_t sc;
};

static const struct sim_reg_def sim_regs[] = {
	/* MMS 0: OPEN Alliance standard registers, 32 bits. */
	{ 0, 0x0000, 0x00000011, 0, 0, 0, 0 }, /* IDVER, DS 11.1.1 */
	{ 0, 0x0001, 0x0007c1b3, 0, 0, 0, 0 }, /* PHYID, DS 11.1.2 */
	/* STDCAP, DS 11.1.3: TXFCSVC DPRAC CTC FTSC AIDC, MINBPS 5. */
	{ 0, 0x0002, 0x000005e5, 0, 0, 0, 0 },
	{ 0, A_RESET, 0, 0, 0, 0, RESET_SWRESET }, /* DS 11.1.4 */
	/* CONFIG0, DS 11.1.5: bits 4 (SEQE) and 3 read-only. */
	{ 0, A_CONFIG0, 0x00000006, 0x00007fe7, 0, CONFIG0_SYNC, 0 },
	/*
	 * STATUS0, DS 11.1.6: PHYINT read-only. RESETC is 1 once a reset
	 * has completed (TC6 9.2.8 Table 15).
	 */
	{ 0, A_STATUS0, STATUS0_RESETC, 0, 0x00001f7f, 0, 0 },
	/* STATUS1, DS 11.1.7: SEV and bit 16 read-only. */
	{ 0, A_STATUS1, 0, 0, 0x07fe0003, 0, 0 },
	/* BUFSTS, DS 11.1.8: TXC 0x30, RBA 0. */
	{ 0, A_BUFSTS, 0x00003000, 0, 0, 0, 0 },
	/* IMASK0, DS 11.1.9: RESETCM and bit 13 read-only. */
	{ 0, A_IMASK0, 0x00003fbf, 0x00001fbf, 0, 0, 0 },
	{ 0, A_IMASK1, 0x3ffe0003, 0x3ffe0003, 0, 0, 0 }, /* DS 11.1.10 */

	/*
	 * MMS 1: MAC, 32 bits. MAC_NCR models only LBL, RXEN and TXEN
	 * (DS 11.2.1); its other bits read 0.
	 */
	{ 1, 0x0000, 0, 0x0000000e, 0, 0, 0 },		/* MAC_NCR */
	{ 1, 0x0001, 0x00080000, 0xffffffff, 0, 0, 0 }, /* MAC_NCFGR */
	{ 1, 0x0020, 0, 0xffffffff, 0, 0, 0 },		/* MAC_HRB */
	{ 1, 0x0021, 0, 0xffffffff, 0, 0, 0 },		/* MAC_HRT */
	/* MAC_SABn / MAC_SATn, DS 11.2.5-11.2.12: SATn bits 31..17 RO. */
	{ 1, 0x0022, 0, 0xffffffff, 0, 0, 0 },
	{ 1, 0x0023, 0, 0x0001ffff, 0, 0, 0 },
	{ 1, 0x0024, 0, 0xffffffff, 0, 0, 0 },
	{ 1, 0x0025, 0, 0x0001ffff, 0, 0, 0 },
	{ 1, 0x0026, 0, 0xffffffff, 0, 0, 0 },
	{ 1, 0x0027, 0, 0x0001ffff, 0, 0, 0 },
	{ 1, 0x0028, 0, 0xffffffff, 0, 0, 0 },
	{ 1, 0x0029, 0, 0x0001ffff, 0, 0, 0 },

	/* MMS 4: PHY vendor specific, 16 bits. */
	{ 4, 0x0087, 0x8083, 0xf1ff, 0, 0, 0 }, /* CDCTL0, DS 11.5.51 */
	{ 4, 0xca00, 0x0a10, 0, 0, 0, 0 },	/* MIDVER, DS 11.5.57 */
	/* PLCA_CTRL0, DS 11.5.58: EN R/W, RST self-clearing. */
	{ 4, 0xca01, 0, 0x8000, 0, 0, 0x4000 },
	{ 4, 0xca02, 0x08ff, 0xffff, 0, 0, 0 }, /* PLCA_CTRL1, 11.5.59 */
	{ 4, 0xca03, 0, 0, 0, 0, 0 },		/* PLCA_STS, 11.5.60 */
	{ 4, 0xca04, 0x0020, 0x00ff, 0, 0, 0 }, /* PLCA_TOTMR, 11.5.61 */
	{ 4, 0xca05, 0x0080, 0xffff, 0, 0, 0 }, /* PLCA_BURST, 11.5.62 */

	/* MMS 10: miscellaneous. DEVID, DS 11.6.6; set by sim_set_devid(). */
	{ 10, 0x0094, SIM_DEVID_LAN8651_B1, 0, 0, 0, 0 },
};

/* Fails to compile if SIM_NREGS and the table disagree. */
typedef char sim_nregs_matches
    [(sizeof(sim_regs) / sizeof(sim_regs[0]) == SIM_NREGS) ? 1 : -1];

/* Where the simulator is within one CS-low period. */
enum sim_phase {
	PH_HDR,	    /* the next word is a header */
	PH_WDATA,   /* control write: register data words */
	PH_TAIL,    /* words the MAC-PHY ignores up to the command's end */
	PH_PAYLOAD, /* data chunk payload */
	PH_BAD,	    /* after a bad header: ignore MOSI until CS high */
	PH_UNSYNC,  /* data transaction while SYNC = 0: footers only */
	PH_IGNORE,  /* data and control mixed in one transaction */
};

enum sim_kind { K_NONE, K_CTRL, K_DATA };

/* State of one transfer. */
struct sim_xs {
	enum sim_phase phase;
	enum sim_kind kind;
	bool first; /* next header is the transfer's first */
	bool prot;  /* command is protected (latched at its header) */
	bool aid;   /* address increment disabled */
	unsigned int mms;
	unsigned int addr;
	unsigned int left; /* MOSI words left in the command or chunk */
	bool have_val;	   /* protected write: value seen, complement next */
	uint32_t val;
	/* MISO words already decided, sent before anything else. */
	uint32_t q[MAX_CMD_WORDS];
	unsigned int qhead;
	unsigned int qlen;
};

static const struct sim_reg_def *
sim_find(unsigned int mms, unsigned int addr, unsigned int *idx)
{
	unsigned int i;

	for (i = 0; i < SIM_NREGS; i++) {
		if (sim_regs[i].mms == mms && sim_regs[i].addr == addr) {
			*idx = i;
			return (&sim_regs[i]);
		}
	}
	return (NULL);
}

static uint32_t *
sim_reg0(struct macphy_sim *s, unsigned int addr)
{
	unsigned int i;

	if (sim_find(0, addr, &i) == NULL)
		return (NULL);
	return (&s->reg[i]);
}

static bool
sim_in_an(unsigned int mms, unsigned int addr)
{
	return (mms == 4 && addr >= SIM_AN_FIRST &&
	    addr < SIM_AN_FIRST + SIM_AN_COUNT);
}

/* Odd parity over the whole word, TC6 8.5.2. */
static bool
sim_parity_ok(uint32_t w)
{
	unsigned int n;

	for (n = 0; w != 0; w >>= 1)
		n += w & 1;
	return ((n & 1) == 1);
}

static uint32_t
sim_with_parity(uint32_t w)
{
	w &= ~1u;
	return (sim_parity_ok(w) ? w : (w | 1));
}

/*
 * A full reset (TC6 9.2.4.2, DS 4.1.1): every register back to its
 * default, which leaves SYNC = 0 and RESETC = 1 (TC6 7.6). The chip
 * then ignores SPI for reset_us. The trim values are fixed in silicon
 * and survive.
 */
static void
sim_do_reset(struct macphy_sim *s)
{
	unsigned int i;

	for (i = 0; i < SIM_NREGS; i++)
		s->reg[i] = sim_regs[i].reset;
	sim_poke(s, 10, 0x0094, s->devid);
	memset(s->an, 0, sizeof(s->an));
	s->swreset_pending = false;
	s->ready_us = s->now_us + s->reset_us;
}

static bool
sim_answering(const struct macphy_sim *s)
{
	return (!s->mute && !s->pin_reset && s->now_us >= s->ready_us);
}

/*
 * A register write from the host. Unknown registers and read-only bits
 * ignore it (TC6 7.4.2, 7.4.3).
 */
static void
sim_reg_write(struct macphy_sim *s, unsigned int mms, unsigned int addr,
    uint32_t val)
{
	const struct sim_reg_def *d;
	unsigned int i;
	uint32_t v;

	if (sim_in_an(mms, addr)) {
		s->an[addr - SIM_AN_FIRST] = (uint16_t)val;
		/* AN "Indirect Read": 0x00DA = 0x2 loads 0x00D9. */
		if (addr == A_IR_CTRL && (val & 0xffff) == IR_CTRL_GO) {
			s->an[A_IR_DATA - SIM_AN_FIRST] =
			    s->trim[s->an[A_IR_ADDR - SIM_AN_FIRST] & 0xff];
		}
		return;
	}
	d = sim_find(mms, addr, &i);
	if (d == NULL)
		return;
	v = s->reg[i];
	v = (v & ~d->rw) | (val & d->rw);
	v &= ~(val & d->w1c);
	v |= val & d->w1s;
	s->reg[i] = v;
	/* SWRESET waits for CS to go high (TC6 9.2.4.2, DS 11.1.4). */
	if (mms == 0 && addr == A_RESET && (val & RESET_SWRESET) != 0)
		s->swreset_pending = true;
}

/*
 * EXST: a STATUS0 or STATUS1 bit is set that its mask does not block
 * (TC6 7.3.7, 9.2.11); RESETC cannot be masked (TC6 9.2.8.8).
 */
static bool
sim_exst(struct macphy_sim *s)
{
	uint32_t st0, st1;

	st0 = *sim_reg0(s, A_STATUS0);
	st1 = *sim_reg0(s, A_STATUS1);
	if ((st0 & STATUS0_RESETC) != 0)
		return (true);
	if ((st0 & ~*sim_reg0(s, A_IMASK0)) != 0)
		return (true);
	return ((st1 & ~*sim_reg0(s, A_IMASK1)) != 0);
}

/* Receive data footer with no frame data, TC6 7.3.7. */
static uint32_t
sim_footer(struct macphy_sim *s)
{
	uint32_t f, txc;

	f = 0;
	if (sim_exst(s))
		f |= F_EXST;
	if ((*sim_reg0(s, A_CONFIG0) & CONFIG0_SYNC) != 0)
		f |= F_SYNC;
	/* The footer field saturates at 31 (TC6 9.2.10.2, DS 11.1.8). */
	txc = (*sim_reg0(s, A_BUFSTS) >> 8) & 0xff;
	if (txc > 31)
		txc = 31;
	f |= txc << 1;
	return (sim_with_parity(f));
}

/* Chunk payload in 32-bit words from CONFIG0.BPS (DS 11.1.5). */
static unsigned int
sim_payload_words(struct macphy_sim *s)
{
	if ((*sim_reg0(s, A_CONFIG0) & CONFIG0_BPS) == 5)
		return (32 / 4);
	return (64 / 4);
}

static void
sim_push(struct sim_xs *xs, uint32_t w)
{
	if (xs->qhead + xs->qlen < MAX_CMD_WORDS)
		xs->q[xs->qhead + xs->qlen++] = w;
}

/* The next MISO word. */
static uint32_t
sim_out(struct macphy_sim *s, struct sim_xs *xs)
{
	uint32_t w;

	if (xs->qlen > 0) {
		w = xs->q[xs->qhead++];
		if (--xs->qlen == 0)
			xs->qhead = 0;
		return (w);
	}
	switch (xs->phase) {
	case PH_BAD:
		return (HDR_BAD);
	case PH_UNSYNC:
		return (sim_footer(s));
	default:
		/* No receive frame data waiting: an empty payload word. */
		return (0);
	}
}

static void
sim_next_addr(struct sim_xs *xs)
{
	if (!xs->aid)
		xs->addr = (xs->addr + 1) & 0xffff;
}

/*
 * Control command header, TC6 7.4.1. The header is echoed one word
 * later (TC6 7.4.2, 7.4.3); a read's data follows the echo at once.
 */
static void
sim_ctrl_header(struct macphy_sim *s, struct sim_xs *xs, uint32_t w)
{
	unsigned int i, n;
	uint32_t v;

	n = ((w >> 1) & 0x7f) + 1;
	xs->mms = (w >> 24) & 0x0f;
	xs->addr = (w >> 8) & 0xffff;
	xs->aid = (w & C_AID) != 0;
	xs->prot = (*sim_reg0(s, A_CONFIG0) & CONFIG0_PROTE) != 0;
	xs->have_val = false;
	sim_push(xs, w);
	if ((w & C_WNR) != 0) {
		xs->phase = PH_WDATA;
		xs->left = xs->prot ? 2 * n : n;
		return;
	}
	/* Each value is followed by its complement when protected (7.4.4). */
	for (i = 0; i < n; i++) {
		v = sim_peek(s, xs->mms, xs->addr);
		sim_push(xs, v);
		if (xs->prot)
			sim_push(xs, ~v);
		sim_next_addr(xs);
	}
	xs->phase = PH_TAIL;
	xs->left = (xs->prot ? 2 * n : n) + 1;
}

/*
 * One word of control write data. The echo is what was received, errors
 * and all (TC6 7.4.4). A protected value whose complement does not match
 * is not written and sets CDPE.
 */
static void
sim_ctrl_wdata(struct macphy_sim *s, struct sim_xs *xs, uint32_t w)
{
	sim_push(xs, w);
	if (!xs->prot) {
		sim_reg_write(s, xs->mms, xs->addr, w);
		sim_next_addr(xs);
	} else if (!xs->have_val) {
		xs->val = w;
		xs->have_val = true;
	} else {
		if ((xs->val ^ w) == 0xffffffffu)
			sim_reg_write(s, xs->mms, xs->addr, xs->val);
		else
			*sim_reg0(s, A_STATUS0) |= STATUS0_CDPE;
		xs->have_val = false;
		sim_next_addr(xs);
	}
	/* The word after the data is ignored (TC6 7.4.2 Figure 13). */
	if (--xs->left == 0) {
		xs->phase = PH_TAIL;
		xs->left = 1;
	}
}

/*
 * Data chunk header, TC6 7.3.6. While SYNC = 0 the chip answers every
 * word after the first with a footer and ignores the rest (TC6 7.6).
 * Otherwise the payload is empty and the footer ends the chunk (TC6
 * 7.3.3). Frame data in transmit chunks is not modelled.
 */
static void
sim_data_header(struct macphy_sim *s, struct sim_xs *xs)
{
	unsigned int i, p;

	if ((*sim_reg0(s, A_CONFIG0) & CONFIG0_SYNC) == 0) {
		xs->phase = PH_UNSYNC;
		return;
	}
	p = sim_payload_words(s);
	for (i = 1; i < p; i++)
		sim_push(xs, 0);
	sim_push(xs, sim_footer(s));
	xs->phase = PH_PAYLOAD;
	xs->left = p;
}

/*
 * A header word. A parity error sets HDRE; the chip then sends the
 * header-bad word from the next word on and ignores MOSI until CS goes
 * high (TC6 7.5.1). The host must not mix data and control in one
 * transaction (TC6 7.2); doing so is counted and the rest ignored.
 */
static void
sim_header(struct macphy_sim *s, struct sim_xs *xs, uint32_t w)
{
	enum sim_kind kind;
	bool bad;

	bad = !sim_parity_ok(w);
	if (xs->first && s->hdr_bad > 0) {
		s->hdr_bad--;
		bad = true;
	}
	xs->first = false;
	if (bad) {
		*sim_reg0(s, A_STATUS0) |= STATUS0_HDRE;
		xs->qlen = 0;
		xs->qhead = 0;
		xs->phase = PH_BAD;
		return;
	}
	kind = (w & DNC) != 0 ? K_DATA : K_CTRL;
	if (xs->kind != K_NONE && xs->kind != kind) {
		s->mixed++;
		xs->phase = PH_IGNORE;
		return;
	}
	xs->kind = kind;
	if (kind == K_DATA)
		sim_data_header(s, xs);
	else
		sim_ctrl_header(s, xs, w);
}

static void
sim_consume(struct macphy_sim *s, struct sim_xs *xs, uint32_t w)
{
	switch (xs->phase) {
	case PH_HDR:
		sim_header(s, xs, w);
		break;
	case PH_WDATA:
		sim_ctrl_wdata(s, xs, w);
		break;
	case PH_TAIL:
	case PH_PAYLOAD:
		if (--xs->left == 0)
			xs->phase = PH_HDR;
		break;
	case PH_BAD:
	case PH_UNSYNC:
	case PH_IGNORE:
		break;
	}
}

static void
sim_record(struct macphy_sim *s, const uint8_t *tx, size_t len,
    struct sim_xfer_rec **recp)
{
	struct sim_xfer_rec *r;
	size_t n;

	r = &s->trace[s->trace_next];
	s->trace_next = (s->trace_next + 1) % SIM_TRACE_LEN;
	if (s->trace_count < SIM_TRACE_LEN)
		s->trace_count++;
	n = len < SIM_TRACE_BYTES ? len : SIM_TRACE_BYTES;
	r->len = len;
	memcpy(r->mosi, tx, n);
	memset(r->miso, 0, sizeof(r->miso));
	*recp = r;
}

static uint8_t
sim_flip(struct sim_flip *f, size_t i, uint8_t b)
{
	if (f->armed && f->byte == i)
		b ^= f->mask;
	return (b);
}

void
sim_init(struct macphy_sim *s)
{
	memset(s, 0, sizeof(*s));
	s->devid = SIM_DEVID_LAN8651_B1;
	sim_do_reset(s);
}

/*
 * Words are processed in order and MISO word i depends only on MOSI
 * words before it, as on the wire. Big-endian, MSB first (TC6 7.1).
 */
int
sim_xfer(struct macphy_sim *s, const uint8_t *tx, uint8_t *rx, size_t len)
{
	struct sim_xfer_rec *rec;
	struct sim_xs xs;
	size_t i, j, nw;
	uint32_t in, out;

	s->nxfers++;
	sim_record(s, tx, len, &rec);
	memset(&xs, 0, sizeof(xs));
	xs.phase = PH_HDR;
	xs.first = true;
	nw = len / 4;
	for (i = 0; i < (len + 3) / 4; i++) {
		in = 0;
		for (j = 0; j < 4; j++) {
			in <<= 8;
			if (4 * i + j < len)
				in |= sim_flip(&s->mosi_flip, 4 * i + j,
				    tx[4 * i + j]);
		}
		out = sim_answering(s) ? sim_out(s, &xs) : NOT_ANSWER;
		for (j = 0; j < 4 && 4 * i + j < len; j++) {
			rx[4 * i + j] = sim_flip(&s->miso_flip, 4 * i + j,
			    (uint8_t)(out >> (24 - 8 * j)));
			if (4 * i + j < SIM_TRACE_BYTES)
				rec->miso[4 * i + j] = rx[4 * i + j];
		}
		/* A partial last word is never acted on. */
		if (i < nw && sim_answering(s))
			sim_consume(s, &xs, in);
	}
	s->miso_flip.armed = false;
	s->mosi_flip.armed = false;
	if (!sim_answering(s))
		return (0);

	/*
	 * CS went high before the end of a command or chunk: loss of
	 * framing (TC6 7.5.2). After a bad header, or while SYNC = 0, the
	 * chip is not tracking the framing.
	 */
	switch (xs.phase) {
	case PH_HDR:
		if (len % 4 == 0)
			break;
		/* FALLTHROUGH */
	case PH_WDATA:
	case PH_TAIL:
	case PH_PAYLOAD:
		*sim_reg0(s, A_STATUS0) |= STATUS0_LOFE;
		break;
	case PH_BAD:
	case PH_UNSYNC:
	case PH_IGNORE:
		break;
	}
	if (s->swreset_pending)
		sim_do_reset(s);
	return (0);
}

void
sim_delay_us(struct macphy_sim *s, uint32_t us)
{
	s->now_us += us;
}

/* RESET_N low resets the chip (DS 4.1.1.2) and holds it in reset. */
void
sim_reset_pin(struct macphy_sim *s, bool assert)
{
	if (assert) {
		s->pin_reset = true;
		sim_do_reset(s);
	} else if (s->pin_reset) {
		s->pin_reset = false;
		s->ready_us = s->now_us + s->reset_us;
	}
}

void
sim_set_devid(struct macphy_sim *s, uint32_t devid)
{
	s->devid = devid;
	sim_poke(s, 10, 0x0094, devid);
}

void
sim_set_reset_time(struct macphy_sim *s, uint32_t us)
{
	s->reset_us = us;
}

void
sim_set_trim(struct macphy_sim *s, uint8_t addr, uint16_t val)
{
	s->trim[addr] = val;
}

uint32_t
sim_peek(const struct macphy_sim *s, unsigned int mms, unsigned int addr)
{
	unsigned int i;

	if (sim_in_an(mms, addr))
		return (s->an[addr - SIM_AN_FIRST]);
	if (sim_find(mms, addr, &i) == NULL)
		return (0);
	return (s->reg[i]);
}

void
sim_poke(struct macphy_sim *s, unsigned int mms, unsigned int addr,
    uint32_t val)
{
	unsigned int i;

	if (sim_in_an(mms, addr))
		s->an[addr - SIM_AN_FIRST] = (uint16_t)val;
	else if (sim_find(mms, addr, &i) != NULL)
		s->reg[i] = val;
}

void
sim_fault_miso_flip(struct macphy_sim *s, size_t byte, uint8_t mask)
{
	s->miso_flip.armed = true;
	s->miso_flip.byte = byte;
	s->miso_flip.mask = mask;
}

void
sim_fault_mosi_flip(struct macphy_sim *s, size_t byte, uint8_t mask)
{
	s->mosi_flip.armed = true;
	s->mosi_flip.byte = byte;
	s->mosi_flip.mask = mask;
}

void
sim_fault_hdr_bad(struct macphy_sim *s, unsigned int n)
{
	s->hdr_bad = n;
}

void
sim_fault_mute(struct macphy_sim *s, bool on)
{
	s->mute = on;
}

const struct sim_xfer_rec *
sim_trace(const struct macphy_sim *s, unsigned int back)
{
	if (back >= s->trace_count)
		return (NULL);
	return (&s->trace[(s->trace_next + SIM_TRACE_LEN - 1 - back) %
	    SIM_TRACE_LEN]);
}
