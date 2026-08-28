// SPDX-License-Identifier: GPL-2.0
/*
 * free_horses — substitutes a Unicode horse for tty and pty input characters.
 *
 * A kretprobe on tty_ldisc_receive_buf() rewrites the buffer on its way from
 * the flip buffer to the line discipline, so the horse is echoed and
 * line-edited exactly like a typed character. Both the symbol name and its
 * register-level signature are unchanged from Linux 5.0 to 6.18, which is why
 * this file needs no version-conditional code. See README.md.
 */

#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/ptrace.h>
#include <linux/random.h>
#include <linux/slab.h>
#include <linux/string.h>

#ifndef CONFIG_X86_64
#error "free_horses reads call arguments from x86-64 registers; port horse_entry() first"
#endif

static unsigned int chance = 100;
module_param(chance, uint, 0644);
MODULE_PARM_DESC(chance, "replace each eligible character with probability 1-in-N (default 100)");

/* Read-only: the encoded form below is built once at load, so letting this
 * change at runtime would race with handlers reading it. */
static unsigned int codepoint = 0x1F40E;
module_param(codepoint, uint, 0444);
MODULE_PARM_DESC(codepoint, "code point to substitute (default 0x1F40E, HORSE)");

static bool printable_only = true;
module_param(printable_only, bool, 0644);
MODULE_PARM_DESC(printable_only, "only replace printable ASCII 0x20-0x7e (default Y)");

/* Escape-sequence bytes are never eligible regardless of this; see
 * horse_next_state(). This only widens eligibility within ordinary text. */

static bool enabled = true;
module_param(enabled, bool, 0644);
MODULE_PARM_DESC(enabled, "master switch; write 0 to disarm without rmmod");

#define HORSE_MAX_UTF8	4
#define HORSE_MAX_SUBS	64	/* per call; bounds ctx size and buffer growth */
#define HORSE_MAX_COUNT	65535	/* subs[] holds source offsets as u16 */

/* TTY_NORMAL. Defined here so we do not depend on which tty header exports it
 * in a given release; this module otherwise includes no tty headers at all. */
#define HORSE_FLAG_NORMAL 0

static u8 horse[HORSE_MAX_UTF8];
static size_t horse_len;

/*
 * ECMA-48 escape sequence tracking.
 *
 * Only the ESC introducer is outside printable ASCII; every other byte of a
 * sequence — the '[' of a CSI, its numeric parameters, its final letter, an
 * OSC payload — is in 0x20-0x7e and would otherwise be a substitution
 * candidate. Replacing any of them corrupts the sequence: the terminal is not
 * decoding UTF-8 in that state, so the horse's bytes are consumed as sequence
 * bytes and the remainder is orphaned. Left arrow (ESC [ D) has two eligible
 * bytes out of three.
 *
 * Substitution is therefore allowed only in GROUND state.
 */
enum horse_pstate {
	HORSE_GROUND = 0,
	HORSE_ESC,		/* saw ESC */
	HORSE_ESC_INT,		/* ESC + intermediate 0x20-0x2f */
	HORSE_CSI,		/* ESC [ ... */
	HORSE_SS3,		/* ESC O, one byte follows */
	HORSE_STR,		/* ESC P/]/^/_ ... string until BEL or ST */
	HORSE_STR_ESC,		/* ESC inside a string; ESC \ terminates */
};

static u8 horse_next_state(u8 state, u8 c)
{
	switch (state) {
	case HORSE_ESC:
		switch (c) {
		case '[':
			return HORSE_CSI;
		case 'O':
			return HORSE_SS3;
		case 'P': case ']': case '^': case '_':
			return HORSE_STR;
		}
		if (c >= 0x20 && c <= 0x2f)
			return HORSE_ESC_INT;
		return HORSE_GROUND;

	case HORSE_ESC_INT:
		return (c >= 0x20 && c <= 0x2f) ? HORSE_ESC_INT : HORSE_GROUND;

	case HORSE_CSI:
		if (c == 0x1b)
			return HORSE_ESC;
		/* params 0x30-0x3f and intermediates 0x20-0x2f continue it */
		return (c >= 0x40 && c <= 0x7e) ? HORSE_GROUND : HORSE_CSI;

	case HORSE_SS3:
		return HORSE_GROUND;

	case HORSE_STR:
		if (c == 0x07)
			return HORSE_GROUND;
		return (c == 0x1b) ? HORSE_STR_ESC : HORSE_STR;

	case HORSE_STR_ESC:
		return (c == '\\') ? HORSE_GROUND : HORSE_STR;
	}

	return (c == 0x1b) ? HORSE_ESC : HORSE_GROUND;
}

/*
 * The parser runs buffer-local: it restarts from GROUND on every call and
 * keeps no state between them. That works because a sequence is normally
 * delivered whole — a terminal writes "\e[D" in one write(), pty_write()
 * inserts all of it into the flip buffer before pushing, so it arrives here as
 * a single count=3 call rather than three count=1 calls.
 *
 * The residual: a sequence straddling a 256-byte flip buffer chunk boundary
 * (~1% for a 3-byte sequence), or arriving over hardware serial where each
 * byte is its own IRQ, is split across calls. The tail is then parsed as if it
 * were ordinary text and can be substituted. Combined with the 1-in-`chance`
 * roll that is rare enough to accept, and it costs none of the per-tty state
 * cache that closing it would need.
 */

/*
 * Lives in kretprobe_instance->data.
 *
 * Discipline rule: touch ONLY ri->data, never any other member of struct
 * kretprobe_instance. That struct was reworked three times between 5.0 and
 * 6.18 (5.11 scalability, 5.14 kretprobe_holder, 5.17 rethook); ri->data is
 * the one member that survived all three, sitting outside the
 * CONFIG_KRETPROBE_ON_RETHOOK #ifdef that swaps out everything else. ri->rp
 * and ri->task in particular are gone since ~5.14 — use the global
 * horse_krp and current instead.
 */
struct horse_ctx {
	u8 *buf;		/* rewritten data, followed by flags if the caller had any */
	u8 *flags;
	size_t count;		/* bytes the caller passed in */
	size_t newlen;		/* bytes we passed on */
	unsigned int nsubs;
	u16 subs[HORSE_MAX_SUBS];	/* substituted source offsets, ascending */
};

static size_t utf8_encode(u32 cp, u8 *out)
{
	if (cp < 0x80) {
		out[0] = cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = 0xc0 | (cp >> 6);
		out[1] = 0x80 | (cp & 0x3f);
		return 2;
	}
	if (cp < 0x10000) {
		if (cp >= 0xd800 && cp <= 0xdfff)	/* surrogate half */
			return 0;
		out[0] = 0xe0 | (cp >> 12);
		out[1] = 0x80 | ((cp >> 6) & 0x3f);
		out[2] = 0x80 | (cp & 0x3f);
		return 3;
	}
	if (cp <= 0x10ffff) {
		out[0] = 0xf0 | (cp >> 18);
		out[1] = 0x80 | ((cp >> 12) & 0x3f);
		out[2] = 0x80 | ((cp >> 6) & 0x3f);
		out[3] = 0x80 | (cp & 0x3f);
		return 4;
	}
	return 0;
}

/*
 * Byte-level eligibility; the caller additionally requires GROUND state.
 *
 * ESC is never eligible, even with printable_only off, or we would destroy the
 * introducer of the very sequences the parser exists to protect. Bytes >= 0x80
 * are never eligible either: replacing one splits a multi-byte character
 * mid-sequence. printable_only additionally excludes the C0 controls, which
 * carry line editing and job control.
 */
static bool horse_eligible(u8 c)
{
	if (c == 0x1b || c >= 0x80)
		return false;

	return READ_ONCE(printable_only) ? (c >= 0x20 && c <= 0x7e) : true;
}

/*
 * tty_ldisc_receive_buf(struct tty_ldisc *ld, const u8 *p, const u8 *f, size_t count)
 *                                       rdi          rsi          rdx           rcx
 */
static int horse_entry(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	struct horse_ctx *ctx = (struct horse_ctx *)ri->data;
	const u8 *p = (const u8 *)regs->si;
	const u8 *f = (const u8 *)regs->dx;
	/* count is int before 6.5 and size_t after, so the upper half of rcx is
	 * undefined on older kernels. Real counts never approach 4 GiB. */
	size_t count = (u32)regs->cx;
	unsigned int n = READ_ONCE(chance);
	size_t si, di;
	unsigned int k;
	u8 state = HORSE_GROUND;

	if (!READ_ONCE(enabled) || !p || !count || count > HORSE_MAX_COUNT)
		return 1;	/* non-zero: skip the return handler entirely */

	if (n < 1)
		n = 1;

	ctx->nsubs = 0;
	for (si = 0; si < count && ctx->nsubs < HORSE_MAX_SUBS; si++) {
		u8 c = p[si];
		bool ground = state == HORSE_GROUND;

		state = horse_next_state(state, c);

		if (ground && horse_eligible(c) && get_random_u32() % n == 0)
			ctx->subs[ctx->nsubs++] = si;
	}

	if (!ctx->nsubs)
		return 1;

	ctx->count = count;
	ctx->newlen = count + (horse_len - 1) * ctx->nsubs;

	/* Handlers run with preemption disabled, so this must not sleep. */
	ctx->buf = kmalloc(f ? ctx->newlen * 2 : ctx->newlen, GFP_ATOMIC);
	if (!ctx->buf)
		return 1;
	ctx->flags = f ? ctx->buf + ctx->newlen : NULL;

	for (si = 0, di = 0, k = 0; si < count; si++) {
		if (k < ctx->nsubs && ctx->subs[k] == si) {
			memcpy(ctx->buf + di, horse, horse_len);
			if (ctx->flags)
				memset(ctx->flags + di, HORSE_FLAG_NORMAL, horse_len);
			di += horse_len;
			k++;
		} else {
			ctx->buf[di] = p[si];
			if (ctx->flags)
				ctx->flags[di] = f[si];
			di++;
		}
	}

	regs->si = (unsigned long)ctx->buf;
	regs->dx = (unsigned long)ctx->flags;
	regs->cx = ctx->newlen;
	return 0;
}
NOKPROBE_SYMBOL(horse_entry);

static int horse_ret(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	struct horse_ctx *ctx = (struct horse_ctx *)ri->data;
	size_t out = regs_return_value(regs);
	size_t si, di;
	unsigned int k;

	if (out >= ctx->newlen) {
		si = ctx->count;
	} else {
		/* Partial consumption: report only source bytes fully covered, so
		 * a half-emitted horse is re-delivered rather than truncated. */
		for (si = 0, di = 0, k = 0; si < ctx->count; si++) {
			bool sub = k < ctx->nsubs && ctx->subs[k] == si;
			size_t w = sub ? horse_len : 1;

			if (di + w > out)
				break;
			di += w;
			if (sub)
				k++;
		}
	}

	/* Never report more than the caller handed us: this value decides how
	 * much flip buffer the tty layer retires, and over-reporting silently
	 * discards real input. */
	regs_set_return_value(regs, min(si, ctx->count));

	kfree(ctx->buf);
	return 0;
}
NOKPROBE_SYMBOL(horse_ret);

static struct kretprobe horse_krp = {
	.kp.symbol_name	= "tty_ldisc_receive_buf",
	.entry_handler	= horse_entry,
	.handler	= horse_ret,
	.data_size	= sizeof(struct horse_ctx),
	.maxactive	= 64,
};

static int __init free_horses_init(void)
{
	int ret;

	horse_len = utf8_encode(codepoint, horse);
	if (!horse_len) {
		pr_err("free_horses: 0x%X is not a valid code point\n", codepoint);
		return -EINVAL;
	}

	ret = register_kretprobe(&horse_krp);
	if (ret < 0) {
		pr_err("free_horses: register_kretprobe(%s) failed: %d\n",
		       horse_krp.kp.symbol_name, ret);
		return ret;
	}

	pr_info("free_horses is now loaded: the horses are now free\n");
	return 0;
}

static void __exit free_horses_exit(void)
{
	unregister_kretprobe(&horse_krp);

	/* nmissed is unsigned long on 5.x and int on 6.x; the cast covers both. */
	if (horse_krp.nmissed)
		pr_info("free_horses: %lu probe hits missed\n",
			(unsigned long)horse_krp.nmissed);

	pr_info("free_horses is unloaded: the horses have been stabled\n");
}

module_init(free_horses_init);
module_exit(free_horses_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("twaddell@hackucf.org");
MODULE_DESCRIPTION("Frees the horses, and 1 in 100 tty input characters with them");
MODULE_VERSION("0.1.0");
