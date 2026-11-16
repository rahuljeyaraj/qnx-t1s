/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Simulated LAN8650/1 MAC-PHY. See macphy_sim.h for what is modelled and
 * which documents it follows. Section numbers below refer to those
 * documents (TC6, DS, AN, 802.3).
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
#define D_NORX	   0x20000000u
#define D_DV	   0x00200000u
#define D_SV	   0x00100000u
#define D_EV	   0x00004000u
#define F_EXST	   0x80000000u
#define F_SYNC	   0x20000000u
#define F_FD	   0x00008000u
#define HDR_BAD	   0xc0000001u /* TC6 7.5.1 */
#define NOT_ANSWER 0xffffffffu

/* Multi-bit data header and footer fields, TC6 7.3.6, 7.3.7. */
#define D_SWO(w)      (((w) >> 16) & 0x0fu)
#define D_EBO(w)      (((w) >> 8) & 0x3fu)
#define F_RCA(w)      (((w) >> 24) & 0x1fu)
#define F_TXC(w)      (((w) >> 1) & 0x1fu)
#define PUT_SWO(v)    ((uint32_t)(v) << 16)
#define PUT_EBO(v)    ((uint32_t)(v) << 8)
#define PUT_RCA(v)    ((uint32_t)(v) << 24)
#define PUT_TXC(v)    ((uint32_t)(v) << 1)
#define FTR_FIELD_MAX 31 /* RCA and TXC saturate (DS 11.1.8) */

/* MMS 0 register addresses, TC6 9.2 Table 7. */
#define A_RESET	  0x0003
#define A_CONFIG0 0x0004
#define A_STATUS0 0x0008
#define A_STATUS1 0x0009
#define A_BUFSTS  0x000b
#define A_IMASK0  0x000c
#define A_IMASK1  0x000d

/* Bits used by the simulator itself. */
#define RESET_SWRESET	     0x00000001u /* TC6 9.2.4 */
#define CONFIG0_SYNC	     0x00008000u /* TC6 9.2.5, DS 11.1.5 */
#define CONFIG0_RFA_SHIFT    12
#define CONFIG0_TXCTHR_SHIFT 10
#define CONFIG0_PROTE	     0x00000020u
#define CONFIG0_BPS	     0x00000007u
#define STATUS0_CDPE	     0x00001000u /* TC6 9.2.8, DS 11.1.6 */
#define STATUS0_RESETC	     0x00000040u
#define STATUS0_HDRE	     0x00000020u
#define STATUS0_LOFE	     0x00000010u
#define STATUS0_RXBOE	     0x00000008u
#define STATUS0_TXBOE	     0x00000002u
#define STATUS0_TXPE	     0x00000001u

/* MAC registers, MMS 1 (DS 11.2.1-11.2.12). */
#define A_MAC_NCR    0x0000
#define A_MAC_NCFGR  0x0001
#define A_MAC_HRB    0x0020
#define A_MAC_HRT    0x0021
#define A_MAC_SAB1   0x0022 /* SABn at 0x0022 + 2(n-1), SATn next */
#define NCR_TXEN     0x00000008u
#define NCR_RXEN     0x00000004u
#define NCFGR_RFCS   0x00020000u
#define NCFGR_MAXFS  0x00000100u
#define NCFGR_UNIHEN 0x00000080u
#define NCFGR_MTIHEN 0x00000040u
#define NCFGR_NBC    0x00000020u
#define NCFGR_CAF    0x00000010u
#define SAT_FLTTYP   0x00010000u

/* AN1760 indirect read registers, MMS 4 (AN, "Indirect Read"). */
#define A_IR_ADDR  0x00d8
#define A_IR_DATA  0x00d9
#define A_IR_CTRL  0x00da
#define IR_CTRL_GO 0x0002

/* Longest control command: 128 registers, protected (TC6 7.4.4). */
#define MAX_CMD_WORDS (2 * 128 + 2)

/*
 * Frames from the host have no FCS (DS 5.2.2, CONFIG0.TXFCSVE = 0), so
 * they are 4 bytes shorter than on the wire.
 */
#define FCS_LEN	     4
#define WIRE_MAX_STD 1518 /* IEEE 802.3 4.4.2; 1536 with MAXFS */
#define WIRE_PAD_TO  60	  /* frame without FCS, 802.3 3.2.8 */

#define TX_RING	     sizeof(((struct macphy_sim *)0)->tx_buf)

/* Where the frame coming from the host stands (TC6 7.3.8.1). */
enum sim_tx_state {
	TX_IDLE,  /* between frames: the next chunk must start one */
	TX_FRAME, /* a frame is being received */
	TX_SKIP,  /* frame dropped: ignore data until a start, silently */
	TX_DROP,  /* protocol error: ignore data until an end */
};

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
	/* BUFSTS, DS 11.1.8: TXC 0x30, RBA 0; kept up to date. */
	{ 0, A_BUFSTS, 0x00003000, 0, 0, 0, 0 },
	/* IMASK0, DS 11.1.9: RESETCM and bit 13 read-only. */
	{ 0, A_IMASK0, 0x00003fbf, 0x00001fbf, 0, 0, 0 },
	{ 0, A_IMASK1, 0x3ffe0003, 0x3ffe0003, 0, 0, 0 }, /* DS 11.1.10 */

	/*
	 * MMS 1: MAC, 32 bits. MAC_NCR models only LBL, RXEN and TXEN
	 * (DS 11.2.1); its other bits read 0.
	 */
	{ 1, A_MAC_NCR, 0, 0x0000000e, 0, 0, 0 },
	{ 1, A_MAC_NCFGR, 0x00080000, 0xffffffff, 0, 0, 0 },
	{ 1, A_MAC_HRB, 0, 0xffffffff, 0, 0, 0 },
	{ 1, A_MAC_HRT, 0, 0xffffffff, 0, 0, 0 },
	/* MAC_SABn / MAC_SATn, DS 11.2.5-11.2.12: SATn bits 31..17 RO. */
	{ 1, 0x0022, 0, 0xffffffff, 0, 0, 0 },
	{ 1, 0x0023, 0, 0x0001ffff, 0, 0, 0 },
	{ 1, 0x0024, 0, 0xffffffff, 0, 0, 0 },
	{ 1, 0x0025, 0, 0x0001ffff, 0, 0, 0 },
	{ 1, 0x0026, 0, 0xffffffff, 0, 0, 0 },
	{ 1, 0x0027, 0, 0x0001ffff, 0, 0, 0 },
	{ 1, 0x0028, 0, 0xffffffff, 0, 0, 0 },
	{ 1, 0x0029, 0, 0x0001ffff, 0, 0, 0 },
	/* MAC_TI, TSU timer increment, DS 11.2.24: bits 31..24 RO. */
	{ 1, 0x0077, 0, 0x00ffffff, 0, 0, 0 },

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

/*
 * A position in the receive buffer: frame qi after the oldest one, of
 * which off bytes have been sent; fdp, a terminated frame still to be
 * reported (TC6 7.5.1).
 */
struct sim_rxc {
	unsigned int qi;
	size_t off;
	bool fdp;
};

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

	/* The data chunk in progress. */
	unsigned int p; /* payload words */
	uint32_t dhdr;	/* its header */
	bool slot;	/* a transmit chunk slot is reserved for it */
	uint8_t pay[SIM_CHUNK_MAX]; /* MOSI payload */
	/* Receive data chosen for the next chunk before its header. */
	bool cand;
	uint8_t cpay[SIM_CHUNK_MAX];
	uint32_t cftr; /* its footer bits DV to EBO */
	struct sim_rxc cnext;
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

/*
 * The AN1760 area, less the registers of the register file inside it,
 * which keep their own behaviour.
 */
static bool
sim_in_an(unsigned int mms, unsigned int addr)
{
	unsigned int i;

	return (mms == 4 && addr >= SIM_AN_FIRST &&
	    addr < SIM_AN_FIRST + SIM_AN_COUNT &&
	    sim_find(mms, addr, &i) == NULL);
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

static uint32_t
sim_get_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	    (uint32_t)p[2] << 8 | (uint32_t)p[3]);
}

static void
sim_put_be32(uint8_t *p, uint32_t w)
{
	p[0] = (uint8_t)(w >> 24);
	p[1] = (uint8_t)(w >> 16);
	p[2] = (uint8_t)(w >> 8);
	p[3] = (uint8_t)w;
}

static unsigned int
sim_min(unsigned int a, unsigned int b)
{
	return (a < b ? a : b);
}

/*
 * CRC-32 of 802.3 3.2.9 in its bit-reflected form, one bit at a time.
 * The FCS is this value sent least significant byte first.
 */
static uint32_t
sim_crc32(const uint8_t *p, size_t n)
{
	uint32_t c;
	size_t i;
	int k;

	c = 0xffffffffu;
	for (i = 0; i < n; i++) {
		c ^= p[i];
		for (k = 0; k < 8; k++)
			c = (c >> 1) ^ ((c & 1) != 0 ? 0xedb88320u : 0);
	}
	return (~c);
}

static bool
sim_synced(const struct macphy_sim *s)
{
	return ((sim_peek(s, 0, A_CONFIG0) & CONFIG0_SYNC) != 0);
}

/* Chunk payload in 32-bit words from CONFIG0.BPS (DS 11.1.5). */
static unsigned int
sim_payload_words(const struct macphy_sim *s)
{
	if ((sim_peek(s, 0, A_CONFIG0) & CONFIG0_BPS) == 5)
		return (32 / 4);
	return (64 / 4);
}

/*
 * Free transmit chunk slots (TC6 7.3.7 TXC; DS 11.1.8), or none while
 * the TXC fault lasts.
 */
static unsigned int
sim_tx_free(const struct macphy_sim *s)
{
	if (s->fault_txc0 > 0)
		return (0);
	return (SIM_TX_CHUNKS - s->tx_slots);
}

/*
 * EXST: a STATUS0 or STATUS1 bit is set that its mask does not block
 * (TC6 7.3.7, 9.2.11); RESETC cannot be masked (TC6 9.2.8.8).
 */
static bool
sim_exst(const struct macphy_sim *s)
{
	uint32_t st0, st1;

	st0 = sim_peek(s, 0, A_STATUS0);
	st1 = sim_peek(s, 0, A_STATUS1);
	if ((st0 & STATUS0_RESETC) != 0)
		return (true);
	if ((st0 & ~sim_peek(s, 0, A_IMASK0)) != 0)
		return (true);
	return ((st1 & ~sim_peek(s, 0, A_IMASK1)) != 0);
}

static const struct sim_frame *
sim_rxq(const struct macphy_sim *s, unsigned int qi)
{
	return (&s->rxq[(s->rxq_head + qi) % SIM_RX_FRAMES]);
}

static void
sim_rx_copy(const struct macphy_sim *s, const struct sim_frame *f, size_t off,
    uint8_t *dst, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		dst[i] = s->rx_buf[(f->start + off + i) % SIM_RX_BYTES];
}

/*
 * The next receive chunk from position c (TC6 7.3.7): its payload into
 * pay unless pay is NULL, its footer bits DV, SV, SWO, FD, EV and EBO as
 * the return value. c moves past it. A frame starts at word 0 of a
 * chunk unless CONFIG0.RFA = 00, which lets it start at the word after
 * the end of the previous frame (DS 11.1.5). Two whole frames never
 * share a chunk (TC6 7.3.7).
 */
static uint32_t
sim_rx_chunk(const struct macphy_sim *s, struct sim_rxc *c, uint8_t *pay)
{
	const struct sim_frame *f;
	unsigned int pb, sw;
	uint32_t ftr;
	size_t n;
	bool started;

	pb = 4 * sim_payload_words(s);
	if (pay != NULL)
		memset(pay, 0, pb);
	/* TC6 7.5.1: a frame cut off by a bad header ends with FD. */
	if (c->fdp) {
		c->fdp = false;
		return (D_DV | D_EV | F_FD);
	}
	if (c->qi >= s->rxq_count)
		return (0);
	f = sim_rxq(s, c->qi);
	ftr = D_DV;
	started = c->off == 0;
	if (started)
		ftr |= D_SV;
	n = f->len - c->off;
	if (n > pb)
		n = pb;
	if (pay != NULL)
		sim_rx_copy(s, f, c->off, pay, n);
	c->off += n;
	if (c->off < f->len)
		return (ftr);

	ftr |= D_EV | PUT_EBO(n - 1) | (f->fd ? F_FD : 0);
	c->qi++;
	c->off = 0;
	if (started || c->qi >= s->rxq_count ||
	    ((sim_peek(s, 0, A_CONFIG0) >> CONFIG0_RFA_SHIFT) & 3) != 0)
		return (ftr);
	sw = (unsigned int)(n + 3) / 4;
	f = sim_rxq(s, c->qi);
	if (4 * sw >= pb || f->len <= pb - 4 * sw)
		return (ftr);
	ftr |= D_SV | PUT_SWO(sw);
	if (pay != NULL)
		sim_rx_copy(s, f, 0, pay + 4 * sw, pb - 4 * sw);
	c->off = pb - 4 * sw;
	return (ftr);
}

static struct sim_rxc
sim_rx_pos(const struct macphy_sim *s)
{
	struct sim_rxc c;

	c.qi = 0;
	c.off = s->rx_off;
	c.fdp = s->rx_fd_pending;
	return (c);
}

/* Receive chunks waiting for the host, at most limit. */
static unsigned int
sim_rx_count(const struct macphy_sim *s, unsigned int limit)
{
	struct sim_rxc c;
	unsigned int n;

	c = sim_rx_pos(s);
	for (n = 0; n < limit && sim_rx_chunk(s, &c, NULL) != 0; n++)
		;
	return (n);
}

static void
sim_rx_drop_oldest(struct macphy_sim *s)
{
	const struct sim_frame *f;

	f = sim_rxq(s, 0);
	s->rx_head = (s->rx_head + f->len) % SIM_RX_BYTES;
	s->rx_used -= f->len;
	s->rxq_head = (s->rxq_head + 1) % SIM_RX_FRAMES;
	s->rxq_count--;
	s->rx_off = 0;
}

/* The host has taken the chunk that ends at position c. */
static void
sim_rx_commit(struct macphy_sim *s, const struct sim_rxc *c)
{
	unsigned int i;

	for (i = 0; i < c->qi; i++)
		sim_rx_drop_oldest(s);
	s->rx_off = c->off;
	s->rx_fd_pending = c->fdp;
}

/*
 * A frame partly sent to the host is dropped (TC6 7.5.1, 7.5.2); after a
 * bad header the chip also reports it with FD (fd).
 */
static void
sim_rx_terminate(struct macphy_sim *s, bool fd)
{
	if (s->rx_off == 0)
		return;
	sim_rx_drop_oldest(s);
	if (fd)
		s->rx_fd_pending = true;
}

/* BUFSTS follows the buffers (DS 11.1.8). */
static void
sim_bufsts(struct macphy_sim *s)
{
	*sim_reg0(s, A_BUFSTS) = (uint32_t)(SIM_TX_CHUNKS - s->tx_slots) << 8 |
	    sim_rx_count(s, 255);
}

/* Receive data footer, TC6 7.3.7, with the given receive bits and RCA. */
static uint32_t
sim_footer(const struct macphy_sim *s, uint32_t rxbits, unsigned int rca)
{
	uint32_t f;

	f = rxbits;
	if (sim_exst(s))
		f |= F_EXST;
	if (sim_synced(s))
		f |= F_SYNC;
	f |= PUT_RCA(sim_min(rca, FTR_FIELD_MAX));
	f |= PUT_TXC(sim_min(sim_tx_free(s), FTR_FIELD_MAX));
	return (sim_with_parity(f));
}

static void
sim_tx_put(struct macphy_sim *s, uint8_t b)
{
	s->tx_buf[(s->tx_head + s->tx_used + s->tx_cur_len) % TX_RING] = b;
	s->tx_cur_len++;
}

static void
sim_tx_start(struct macphy_sim *s)
{
	s->tx_state = TX_FRAME;
	s->tx_cur_len = 0;
	s->tx_cur_chunks = 0;
}

static void
sim_tx_append(struct macphy_sim *s, const uint8_t *pay, unsigned int from,
    unsigned int to)
{
	while (from < to)
		sim_tx_put(s, pay[from++]);
}

/* Drops the frame being received from the host and frees its slots. */
static void
sim_tx_abort(struct macphy_sim *s)
{
	if (s->tx_state == TX_FRAME) {
		s->tx_slots -= s->tx_cur_chunks;
		s->tx_state = TX_SKIP;
	}
	s->tx_cur_len = 0;
	s->tx_cur_chunks = 0;
}

/*
 * The frame from the host is complete. One longer than the MAC sends is
 * dropped: 1514 bytes, or 1532 with MAXFS, before the FCS (DS 11.2.2).
 */
static void
sim_tx_end(struct macphy_sim *s)
{
	struct sim_frame *f;
	size_t max;

	s->tx_state = TX_IDLE;
	max = ((sim_peek(s, 1, A_MAC_NCFGR) & NCFGR_MAXFS) != 0 ?
		      SIM_WIRE_MAX :
		      WIRE_MAX_STD) -
	    FCS_LEN;
	if (s->tx_cur_len > max) {
		s->tx_dropped++;
		s->tx_slots -= s->tx_cur_chunks;
		s->tx_cur_len = 0;
		s->tx_cur_chunks = 0;
		return;
	}
	f = &s->txq[(s->txq_head + s->txq_count) % SIM_TX_CHUNKS];
	f->start = (uint16_t)((s->tx_head + s->tx_used) % TX_RING);
	f->len = (uint16_t)s->tx_cur_len;
	f->chunks = (uint8_t)s->tx_cur_chunks;
	s->txq_count++;
	s->tx_used += s->tx_cur_len;
	s->tx_cur_len = 0;
	s->tx_cur_chunks = 0;
}

/* Sends the oldest complete frame to the wire. */
static void
sim_tx_send(struct macphy_sim *s)
{
	uint8_t wire[SIM_WIRE_MAX];
	struct sim_frame *f;
	size_t i, n;

	f = &s->txq[s->txq_head];
	for (i = 0; i < f->len; i++)
		wire[i] = s->tx_buf[(f->start + i) % TX_RING];
	n = sim_wire_frame(wire, f->len, wire);
	s->tx_head = (s->tx_head + f->len) % TX_RING;
	s->tx_used -= f->len;
	s->tx_slots -= f->chunks;
	s->txq_head = (s->txq_head + 1) % SIM_TX_CHUNKS;
	s->txq_count--;
	s->tx_frames++;
	if (s->wire_fn != NULL)
		s->wire_fn(s->wire_arg, wire, n);
}

/*
 * A transmit chunk with DV = 1 has arrived whole: the checks of TC6
 * 7.3.8.1 and 7.3.8.2. Every frame starts at SWO; the end of one frame
 * and the start of the next may share a chunk only if EBO < 4 * SWO.
 * The chunk slot reserved at its header is kept by the frame the chunk
 * belongs to (the ending one when shared) or freed.
 */
static void
sim_tx_chunk(struct macphy_sim *s, const struct sim_xs *xs)
{
	uint32_t *st0, h;
	unsigned int pb, so, eb;
	bool sv, ev, concat;

	st0 = sim_reg0(s, A_STATUS0);
	h = xs->dhdr;
	pb = 4 * xs->p;
	sv = (h & D_SV) != 0;
	ev = (h & D_EV) != 0;
	so = sv ? 4 * D_SWO(h) : 0;
	eb = ev ? D_EBO(h) : 0;
	concat = sv && ev && eb < so;

	/* No credit: the chunk is ignored and the frame dropped (7.3.8.2). */
	if (!xs->slot) {
		*st0 |= STATUS0_TXBOE;
		sim_tx_abort(s);
		s->tx_state = TX_SKIP;
		return;
	}
	/* Out of bounds, for a payload of fewer than 64 bytes (7.3.8.1). */
	if (so >= pb || eb >= pb) {
		*st0 |= STATUS0_TXPE;
		sim_tx_abort(s);
		s->tx_slots--;
		s->tx_state = ev ? TX_IDLE : TX_DROP;
		return;
	}

	switch (s->tx_state) {
	case TX_FRAME:
		if (!sv || concat) {
			sim_tx_append(s, xs->pay, 0, ev ? eb + 1 : pb);
			s->tx_cur_chunks++;
			if (!ev)
				return;
			sim_tx_end(s);
			if (!concat)
				return;
			sim_tx_start(s);
			sim_tx_append(s, xs->pay, so, pb);
			return;
		}
		/*
		 * A start inside a frame: a repeated start, or a
		 * concatenation that overlaps. Either drops the frame. After
		 * a repeated start the new frame is taken; after a bad
		 * concatenation nothing is taken until a start that follows
		 * an end.
		 */
		*st0 |= STATUS0_TXPE;
		sim_tx_abort(s);
		if (ev) {
			s->tx_slots--;
			s->tx_state = TX_DROP;
			return;
		}
		sim_tx_start(s);
		sim_tx_append(s, xs->pay, so, pb);
		s->tx_cur_chunks++;
		return;
	case TX_DROP:
		if (ev)
			s->tx_state = TX_IDLE;
		if (!concat) {
			s->tx_slots--;
			return;
		}
		sim_tx_start(s);
		sim_tx_append(s, xs->pay, so, pb);
		s->tx_cur_chunks++;
		return;
	default:
		/* Data without a start; silent after a dropped frame. */
		if (!sv) {
			if (s->tx_state == TX_IDLE)
				*st0 |= STATUS0_TXPE;
			s->tx_slots--;
			return;
		}
		if (concat && s->tx_state == TX_IDLE)
			*st0 |= STATUS0_TXPE;
		sim_tx_start(s);
		sim_tx_append(s, xs->pay, so, ev && !concat ? eb + 1 : pb);
		s->tx_cur_chunks++;
		if (ev && !concat)
			sim_tx_end(s);
		return;
	}
}

static void
sim_tx_flush(struct macphy_sim *s)
{
	while (s->txq_count > 0)
		sim_tx_send(s);
}

/*
 * A full reset (TC6 9.2.4.2, DS 4.1.1): every register back to its
 * default, which leaves SYNC = 0 and RESETC = 1 (TC6 7.6), and both
 * buffers empty. The chip then ignores SPI for reset_us. The trim values
 * are fixed in silicon and survive.
 */
static void
sim_do_reset(struct macphy_sim *s)
{
	unsigned int i;

	for (i = 0; i < SIM_NREGS; i++)
		s->reg[i] = sim_regs[i].reset;
	sim_poke(s, 10, 0x0094, s->devid);
	memset(s->an, 0, sizeof(s->an));
	memset(s->sa_active, 0, sizeof(s->sa_active));
	s->swreset_pending = false;
	s->ready_us = s->now_us + s->reset_us;
	s->tx_head = s->tx_used = 0;
	s->txq_head = s->txq_count = 0;
	s->tx_slots = 0;
	s->tx_state = TX_IDLE;
	s->tx_cur_len = 0;
	s->tx_cur_chunks = 0;
	s->rx_head = s->rx_used = 0;
	s->rxq_head = s->rxq_count = 0;
	s->rx_off = 0;
	s->rx_fd_pending = false;
	s->fault_fd = false;
	s->fault_txc0 = 0;
	/*
	 * As if the last footer had shown nothing waiting and full credit,
	 * so that only RESETC asserts IRQ_N.
	 */
	s->last_ftr = sim_with_parity(F_EXST | PUT_TXC(FTR_FIELD_MAX));
	sim_bufsts(s);
}

static bool
sim_answering(const struct macphy_sim *s)
{
	return (!s->mute && !s->pin_reset && s->now_us >= s->ready_us);
}

/*
 * A register write from the host, logged first. Unknown registers and
 * read-only bits ignore it (TC6 7.4.2, 7.4.3).
 */
static void
sim_reg_write(struct macphy_sim *s, unsigned int mms, unsigned int addr,
    uint32_t val)
{
	const struct sim_reg_def *d;
	unsigned int i;
	uint32_t v;

	if (s->nwlog < SIM_WLOG_LEN) {
		s->wlog[s->nwlog].mms = (uint8_t)mms;
		s->wlog[s->nwlog].addr = (uint16_t)addr;
		s->wlog[s->nwlog].val = val;
	}
	s->nwlog++;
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
	/*
	 * A specific address is off from the write of its bottom half
	 * until the write of its top half (DS 6.4.4).
	 */
	if (mms == 1 && addr >= A_MAC_SAB1 && addr < A_MAC_SAB1 + 8)
		s->sa_active[(addr - A_MAC_SAB1) / 2] = ((addr - A_MAC_SAB1) &
							    1) != 0;
}

static void
sim_push(struct sim_xs *xs, uint32_t w)
{
	if (xs->qhead + xs->qlen < MAX_CMD_WORDS)
		xs->q[xs->qhead + xs->qlen++] = w;
}

/*
 * Chooses the receive data for the chunk about to start. TC6 7.3.7: the
 * chip sends a chunk's payload from its first word on, before it has
 * seen the header.
 */
static void
sim_rx_prepare(struct macphy_sim *s, struct sim_xs *xs)
{
	xs->cnext = sim_rx_pos(s);
	xs->cftr = sim_rx_chunk(s, &xs->cnext, xs->cpay);
	xs->cand = true;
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
		s->last_ftr = sim_footer(s, 0, 0);
		return (s->last_ftr);
	case PH_HDR:
		/*
		 * The start of a chunk, or of the transaction (TC6 7.3.7:
		 * the chip starts in the data state). Without SYNC there is
		 * no frame data (TC6 7.6).
		 */
		if (xs->kind != K_CTRL && sim_synced(s)) {
			sim_rx_prepare(s, xs);
			return (sim_get_be32(xs->cpay));
		}
		return (0);
	default:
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
 * Receive data chosen for a chunk waits for the next data transaction
 * (TC6 7.3.7).
 */
static void
sim_ctrl_header(struct macphy_sim *s, struct sim_xs *xs, uint32_t w)
{
	unsigned int i, n;
	uint32_t v;

	xs->cand = false;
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
 *
 * Otherwise the receive data chosen before the header goes out, and the
 * host takes it unless NORX = 1, in which case the footer says DV = 0
 * and the data is sent again in a later chunk (TC6 7.3.6). A transmit
 * chunk with frame data takes one chunk slot if there is credit and the
 * MAC may transmit (DS 6.5.1.4); its checks wait for the payload. The
 * footer, which ends the chunk (TC6 7.3.3), reports both.
 */
static void
sim_data_header(struct macphy_sim *s, struct sim_xs *xs, uint32_t w)
{
	uint32_t f, rxbits;
	unsigned int i;

	if (!sim_synced(s)) {
		xs->phase = PH_UNSYNC;
		return;
	}
	xs->p = sim_payload_words(s);
	xs->dhdr = w;
	rxbits = 0;
	if (xs->cand && (w & D_NORX) == 0) {
		sim_rx_commit(s, &xs->cnext);
		rxbits = xs->cftr;
	}
	xs->slot = false;
	if ((w & D_DV) != 0 && (sim_peek(s, 1, A_MAC_NCR) & NCR_TXEN) != 0 &&
	    sim_tx_free(s) > 0) {
		s->tx_slots++;
		xs->slot = true;
	}
	f = sim_footer(s, rxbits, sim_rx_count(s, FTR_FIELD_MAX));
	s->last_ftr = f;
	if (s->fault_txc0 > 0)
		s->fault_txc0--;
	for (i = 1; i < xs->p; i++)
		sim_push(xs, xs->cand ? sim_get_be32(&xs->cpay[4 * i]) : 0);
	sim_push(xs, f);
	xs->cand = false;
	xs->phase = PH_PAYLOAD;
	xs->left = xs->p;
}

/* The last payload word of a data chunk has arrived. */
static void
sim_data_end(struct macphy_sim *s, struct sim_xs *xs)
{
	if ((xs->dhdr & D_DV) != 0 &&
	    (sim_peek(s, 1, A_MAC_NCR) & NCR_TXEN) != 0)
		sim_tx_chunk(s, xs);
	if (!s->wire_hold)
		sim_tx_flush(s);
}

/*
 * CS went high inside a data chunk (TC6 7.5.2): its transmit data is
 * ignored, the frame in progress each way is dropped.
 */
static void
sim_data_cut(struct macphy_sim *s, struct sim_xs *xs)
{
	if (xs->slot)
		s->tx_slots--;
	sim_tx_abort(s);
	sim_rx_terminate(s, false);
}

/*
 * A header word. A parity error sets HDRE; the chip then sends the
 * header-bad word from the next word on and ignores MOSI until CS goes
 * high. It drops the frame it was receiving from the host and ends the
 * one it was sending, which it reports later with FD (TC6 7.5.1). The
 * host must not mix data and control in one transaction (TC6 7.2);
 * doing so is counted and the rest ignored.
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
		xs->cand = false;
		xs->phase = PH_BAD;
		sim_tx_abort(s);
		sim_rx_terminate(s, true);
		s->last_ftr = HDR_BAD;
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
		sim_data_header(s, xs, w);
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
		if (--xs->left == 0)
			xs->phase = PH_HDR;
		break;
	case PH_PAYLOAD:
		sim_put_be32(&xs->pay[4 * (xs->p - xs->left)], w);
		if (--xs->left == 0) {
			sim_data_end(s, xs);
			xs->phase = PH_HDR;
		}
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

/*
 * The address filter (DS 6.4.4-6.4.9): copy all frames; broadcast
 * unless NBC; the four specific addresses, on the destination or, with
 * FLTTYP, the source address; the 64-bit hash for multicast (MTIHEN) and
 * unicast (UNIHEN) destinations.
 */
static bool
sim_rx_match(const struct macphy_sim *s, const uint8_t *fr)
{
	const uint8_t *a;
	uint32_t ncfgr, sab, sat, hash;
	unsigned int i, k, idx;
	bool bcast;

	ncfgr = sim_peek(s, 1, A_MAC_NCFGR);
	if ((ncfgr & NCFGR_CAF) != 0)
		return (true);
	bcast = true;
	for (i = 0; i < 6; i++)
		bcast = bcast && fr[i] == 0xff;
	if (bcast)
		return ((ncfgr & NCFGR_NBC) == 0);
	for (i = 0; i < 4; i++) {
		if (!s->sa_active[i])
			continue;
		sab = sim_peek(s, 1, A_MAC_SAB1 + 2 * i);
		sat = sim_peek(s, 1, A_MAC_SAB1 + 2 * i + 1);
		a = (sat & SAT_FLTTYP) != 0 ? fr + 6 : fr;
		if (sab ==
			((uint32_t)a[0] | (uint32_t)a[1] << 8 |
			    (uint32_t)a[2] << 16 | (uint32_t)a[3] << 24) &&
		    (sat & 0xffff) == ((uint32_t)a[4] | (uint32_t)a[5] << 8))
			return (true);
	}
	/* Bit k of the address is bit k % 8 of byte k / 8 (DS 6.4.8). */
	idx = 0;
	for (k = 0; k < 48; k++)
		idx ^= (unsigned int)((fr[k / 8] >> (k % 8)) & 1) << (k % 6);
	hash = idx < 32 ? sim_peek(s, 1, A_MAC_HRB) >> idx :
			  sim_peek(s, 1, A_MAC_HRT) >> (idx - 32);
	if ((hash & 1) == 0)
		return (false);
	if ((fr[0] & 1) != 0)
		return ((ncfgr & NCFGR_MTIHEN) != 0);
	return ((ncfgr & NCFGR_UNIHEN) != 0);
}

static void
sim_link_rx(void *arg, const uint8_t *frame, size_t len)
{
	sim_wire_rx(arg, frame, len);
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
		*sim_reg0(s, A_STATUS0) |= STATUS0_LOFE;
		break;
	case PH_PAYLOAD:
		*sim_reg0(s, A_STATUS0) |= STATUS0_LOFE;
		sim_data_cut(s, &xs);
		break;
	case PH_BAD:
	case PH_UNSYNC:
	case PH_IGNORE:
		break;
	}
	if (s->swreset_pending)
		sim_do_reset(s);
	sim_bufsts(s);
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

/*
 * TC6 7.7: each source asserts IRQ_N while CS is high once something
 * happens that the last data footer did not show; DS 4.1.2: RESETC
 * keeps it asserted until cleared. TXCTHRESH 0..3 means 1, 4, 8 or 16
 * chunks (DS 11.1.5).
 */
bool
sim_irq_asserted(const struct macphy_sim *s)
{
	static const unsigned int thr_chunks[4] = { 1, 4, 8, 16 };
	uint32_t f;
	unsigned int thr;

	if (!sim_answering(s))
		return (false);
	if ((sim_peek(s, 0, A_STATUS0) & STATUS0_RESETC) != 0)
		return (true);
	f = s->last_ftr;
	if (F_RCA(f) == 0 && sim_rx_count(s, 1) > 0)
		return (true);
	thr =
	    thr_chunks[(sim_peek(s, 0, A_CONFIG0) >> CONFIG0_TXCTHR_SHIFT) & 3];
	if (F_TXC(f) < thr && sim_min(sim_tx_free(s), FTR_FIELD_MAX) >= thr)
		return (true);
	return ((f & F_EXST) == 0 && sim_exst(s));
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
sim_wlog_clear(struct macphy_sim *s)
{
	s->nwlog = 0;
}

void
sim_set_wire(struct macphy_sim *s,
    void (*fn)(void *arg, const uint8_t *frame, size_t len), void *arg)
{
	s->wire_fn = fn;
	s->wire_arg = arg;
}

/* a and b must be different simulators. */
void
sim_link(struct macphy_sim *a, struct macphy_sim *b)
{
	sim_set_wire(a, sim_link_rx, b);
	sim_set_wire(b, sim_link_rx, a);
}

/*
 * Frames shorter than 64 bytes, longer than 1518 (1536 with MAXFS) or
 * with a bad FCS never reach the receive buffer (DS 6.4.9, 5.2.2). With
 * RFCS the FCS is removed first (DS 11.2.2). A frame that does not fit
 * is lost and sets RXBOE (TC6 7.3.8.4).
 */
void
sim_wire_rx(struct macphy_sim *s, const uint8_t *frame, size_t len)
{
	struct sim_frame *f;
	uint32_t ncfgr, fcs;
	size_t i, n, max;

	ncfgr = sim_peek(s, 1, A_MAC_NCFGR);
	if (!sim_answering(s) || !sim_synced(s) ||
	    (sim_peek(s, 1, A_MAC_NCR) & NCR_RXEN) == 0) {
		s->rx_ignored++;
		return;
	}
	max = (ncfgr & NCFGR_MAXFS) != 0 ? SIM_WIRE_MAX : WIRE_MAX_STD;
	if (len < SIM_WIRE_MIN || len > max) {
		s->rx_bad++;
		return;
	}
	fcs = sim_crc32(frame, len - FCS_LEN);
	if (frame[len - 4] != (uint8_t)fcs ||
	    frame[len - 3] != (uint8_t)(fcs >> 8) ||
	    frame[len - 2] != (uint8_t)(fcs >> 16) ||
	    frame[len - 1] != (uint8_t)(fcs >> 24)) {
		s->rx_bad++;
		return;
	}
	if (!sim_rx_match(s, frame)) {
		s->rx_ignored++;
		return;
	}
	n = (ncfgr & NCFGR_RFCS) != 0 ? len - FCS_LEN : len;
	if (s->rxq_count == SIM_RX_FRAMES || s->rx_used + n > SIM_RX_BYTES) {
		*sim_reg0(s, A_STATUS0) |= STATUS0_RXBOE;
		s->rx_overflow++;
		return;
	}
	f = &s->rxq[(s->rxq_head + s->rxq_count) % SIM_RX_FRAMES];
	f->start = (uint16_t)((s->rx_head + s->rx_used) % SIM_RX_BYTES);
	f->len = (uint16_t)n;
	f->chunks = 0;
	f->fd = s->fault_fd;
	s->fault_fd = false;
	for (i = 0; i < n; i++)
		s->rx_buf[(f->start + i) % SIM_RX_BYTES] = frame[i];
	s->rxq_count++;
	s->rx_used += n;
	s->rx_frames++;
	sim_bufsts(s);
}

void
sim_wire_hold(struct macphy_sim *s, bool on)
{
	s->wire_hold = on;
	if (!on) {
		sim_tx_flush(s);
		sim_bufsts(s);
	}
}

unsigned int
sim_wire_release(struct macphy_sim *s, unsigned int n)
{
	unsigned int sent;

	for (sent = 0; sent < n && s->txq_count > 0; sent++)
		sim_tx_send(s);
	sim_bufsts(s);
	return (sent);
}

/* out may be frame itself. */
size_t
sim_wire_frame(const uint8_t *frame, size_t len, uint8_t *out)
{
	uint32_t fcs;
	size_t n;

	n = len < WIRE_PAD_TO ? WIRE_PAD_TO : len;
	if (out != frame)
		memmove(out, frame, len);
	memset(out + len, 0, n - len);
	fcs = sim_crc32(out, n);
	out[n] = (uint8_t)fcs;
	out[n + 1] = (uint8_t)(fcs >> 8);
	out[n + 2] = (uint8_t)(fcs >> 16);
	out[n + 3] = (uint8_t)(fcs >> 24);
	return (n + FCS_LEN);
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

void
sim_fault_fd(struct macphy_sim *s)
{
	s->fault_fd = true;
}

void
sim_fault_txc_zero(struct macphy_sim *s, unsigned int n)
{
	s->fault_txc0 = n;
}

void
sim_fault_reset(struct macphy_sim *s)
{
	sim_do_reset(s);
}

const struct sim_xfer_rec *
sim_trace(const struct macphy_sim *s, unsigned int back)
{
	if (back >= s->trace_count)
		return (NULL);
	return (&s->trace[(s->trace_next + SIM_TRACE_LEN - 1 - back) %
	    SIM_TRACE_LEN]);
}
