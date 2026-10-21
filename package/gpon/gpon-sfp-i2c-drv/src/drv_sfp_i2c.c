// SPDX-License-Identifier: GPL-2.0
/*
 * drv_sfp_i2c.c — SFP EEPROM emulation (mod_sfp_i2c) for the Lantiq/Intel FALC ON GPON SFP.
 *
 * Ported from the 7.5.1 binary oracle; there is no public source for this module. Every offset,
 * width, constant and return code is from the decodes listed in drv_sfp_i2c.h, and the binding
 * summary of adjudications/traps/deviations is
 *     port_scoping/SFP_I2C_PORT_BRIEFING_2026-08-19.md
 *
 * WHAT THIS MODULE IS. The SoC emulates the SFF-8472 A0/A2 EEPROM pages that the host router reads
 * over I2C to identify the module — there is no physical EEPROM chip. The BYTE-LEVEL I2C slave state
 * machine runs on VPE1 out of sfp_i2c_vpe.bin, which we ship byte-identical. This driver owns the
 * shared-memory region the two processors share, the two character devices, and the 14-verb ioctl
 * surface userland uses to program the pages.
 *
 * ⚠ NO LOCKING ANYWHERE, DELIBERATELY. The oracle imports no spin_lock/mutex/down/up of any kind and
 *   its `unlocked_ioctl` is literally unlocked. Races over the shared region — between the two minors,
 *   or between a Linux-side ioctl and VPE1 — exist in stock. Reproducing them is the port; do not add
 *   a lock, because a lock we invent changes timing against a coprocessor we cannot re-time.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/poll.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/firmware.h>
#include <linux/gpio.h>
#include <asm/vpe.h>
/* ltq_sysctl_activate/deactivate. Declared by our kernel patch
 * target/linux/lantiq/patches-6.12/900-falcon-gpon-ext-sysctrl.patch, which adds both the bodies (in
 * arch/mips/lantiq/falcon/sysctrl.c) and the prototypes here. The explicit path is the convention the
 * sibling gpon drivers already use. */
#include <asm/mach-lantiq/falcon/lantiq_soc.h>
/* For read_c0_mvpcontrol / read_c0_vpeconf0 / read_c0_vpeopt — the MT-ASE CP0 accessors used by the
 * three read-modify-writes before the VPE start. ⚠ read_c0_vpeopt/write_c0_vpeopt exist only because
 * target/linux/lantiq/patches-6.12/152-lantiq-VPE.patch adds them; the other two are upstream. */
#include <asm/mipsmtregs.h>

#include "drv_sfp_i2c.h"

#define SFP_I2C_NAME    "sfp_i2c"

/*
 * ⚠ `volatile` IS INFERRED, NOT MEASURED — flagged here because it is exactly the kind of qualifier
 *   a later reader "cleans up". The decode reasons it from -O2 keeping four otherwise-eliminable
 *   loads; the region is genuinely written by another processor, so dropping it would be wrong even
 *   if the inference were shaky.
 * ⚠ THIS IS NOT AN ioremap TARGET. 0x9F200200 is KSEG0 — already-mapped, cached. Physically that is
 *   0x1F200200 (~498 MB), far outside this board's single 64 MB DRAM bank
 *   (falcon_lantiq_falcon-sfp.dts: `memory@0 { reg = <0x0 0x4000000>; }`), so the page allocator never
 *   owns it and init's memset cannot corrupt kernel memory. Verified 2026-08-19.
 */
static volatile struct sfp_i2c_region *i2c_slave_dev;

/* The single global staging buffer. Its size is load-bearing: the dispatcher's size check is
 * literally "does the claimed payload fit in here", comparing against 672. */
static u8 io_buf[SFP_I2C_IO_BUF_SIZE];

/*
 * The `debug` module parameter. It EXISTS because stock's own /opt/lantiq/bin/reload_i2c.sh does
 *   insmod mod_sfp_i2c debug=${DEBUG_LEVEL}
 * and an insmod naming a parameter the module does not declare FAILS OUTRIGHT -- so without this the
 * stock userland we ship byte-identical could not reload the module at all.
 *
 * Everything about it is transcribed from the oracle, not chosen:
 *   name    "debug"        .rodata.__param_str_debug = 64 65 62 75 67 00  -> "debug"
 *   type    byte           .modinfo carries `parmtype=debug:byte`; the module imports param_ops_byte
 *   perm    0              __param+0x8 (u16) reads 0x0000 -> NOT exposed under /sys/module/.../
 *   default 4              .data.sfp_i2c_debug is one byte, 0x04
 *
 * ⚠ AND IT IS A KNOB THAT GATES NOTHING, DELIBERATELY. No oracle code reads it. Measured both ways,
 *   because this module mixes the two relocation forms and checking one would have proved nothing:
 *   the section form `.data.sfp_i2c_debug` -> 0 hits, the bare symbol form `sfp_i2c_debug` -> 0 hits,
 *   and an open sweep for ANY relocation target containing "debug" -> 0. The positive control for
 *   that same instrument is in the same disassembly: `sfp_i2c_eeprom_function_table` -> 4 hits and
 *   `.bss.i2c_slave_dev` -> 15, so a zero here is a real absence and not a probe that did not run.
 *   ⇒ Do NOT wire this into any print or condition. Gating our output on it would be behaviour the
 *   7.5.1 driver does not have, and the whole point of the parameter is to accept the insmod line.
 */
static unsigned char sfp_i2c_debug = 4;
module_param_named(debug, sfp_i2c_debug, byte, 0);

static dev_t i2c_devt;
static struct cdev i2c_cdev;
static struct class *sfp_i2c_class;
static struct device *sfp_i2c_dev[SFP_I2C_INSTANCES];

/* ================================================================================================
 * SECTION 1 — the 14 ioctl handlers, in table (nr) order.
 *
 * Every handler returns a PAYLOAD status, never an errno: the dispatcher stores the value into the
 * caller's control block and ioctl() itself returns 0. SFP_I2C_ERR_RANGE (-3) is this module's own
 * range literal at 8 independent sites — it is NOT mod_onu's -5, and translating it is an ABI break.
 * ============================================================================================== */

/* nr 0 — write a run of bytes into the emulated EEPROM.  size_in 644 = 4-byte header + 640 data. */
static int i2c_eeprom_set(struct sfp_i2c_instance *inst, u8 *in, u8 *out)
{
	const struct sfp_i2c_block_hdr *h = (const struct sfp_i2c_block_hdr *)in;
	u16 len  = SFP_I2C_BE16(h->count_hi, h->count_lo);
	u16 offs = SFP_I2C_BE16(h->start_hi, h->start_lo);
	int i;

	(void)out;

	/* The bound is on the SUM and is evaluated in `int`. Two separate checks
	 * (`offs < 640 && len <= 640`) would admit inputs stock rejects. It is INCLUSIVE of 0x280:
	 * the highest index written is offs+len-1 <= 0x27F, the last byte of data[640]. Exact. */
	if ((int)offs + (int)len >= 0x281)
		return SFP_I2C_ERR_RANGE;

	/* len == 0 is legal and is a no-op, including when offs == 0x280. */
	for (i = 0; i < len; i++)
		inst->data[offs + i] = in[sizeof(*h) + i];

	/* ⚠ NO write-protect consultation, NO dirty flag, NO cursor touch — mechanically verified as
	 * the complete access set of this function. That asymmetry with the byte-level write path is
	 * deliberate: inventing a wr_flags update here would fabricate host-write events that poll()
	 * reports to userland. */
	return 0;
}

/* nr 1 — read a run of bytes back.  ⚠ in == out (the dispatcher passes io_buf twice), so the reply's
 * 4-byte header is the request's header, echoed by aliasing. Do not memset `out` first. */
static int i2c_eeprom_get(struct sfp_i2c_instance *inst, u8 *in, u8 *out)
{
	const struct sfp_i2c_block_hdr *h = (const struct sfp_i2c_block_hdr *)in;
	u16 len  = SFP_I2C_BE16(h->count_hi, h->count_lo);
	u16 offs = SFP_I2C_BE16(h->start_hi, h->start_lo);
	int i;

	if ((int)offs + (int)len >= 0x281)
		return SFP_I2C_ERR_RANGE;

	for (i = 0; i < len; i++)
		out[sizeof(*h) + i] = inst->data[offs + i];

	return 0;
}

/* nr 2 — set this instance's I2C slave address. NO validation whatsoever in the oracle. */
static int drv_sfp_i2c_addr_set(struct sfp_i2c_instance *inst, u8 *in, u8 *out)
{
	(void)out;
	inst->i2c_addr = in[0];
	return 0;
}

/* nr 3 — read it back. size_in 0 / size_out 1. */
static int drv_sfp_i2c_addr_get(struct sfp_i2c_instance *inst, u8 *in, u8 *out)
{
	/* 🔴 WRITES THROUGH `in`, NOT `out`, AND THAT IS DELIBERATE (W38, 2026-08-20).
	 * The oracle's 2-arg handler call site (+0x188) is reached from BOTH sides of the size_in test
	 * — i.e. whenever exactly ONE of size_in/size_out is nonzero — and there the single live buffer
	 * is in $5 (argument 2), NEVER $6. $5/$6 are caller-saved and are clobbered by five earlier
	 * __copy_user calls, so the unset one holds a STALE value. This row is nr 3, in 0 / out 1, so
	 * it lands on that site: the oracle emits `sb $3,0x0($5)` and we were emitting `sb $3,0x0($6)`.
	 * It was correct only because our dispatcher passes the same buffer twice
	 * (`e->handler(inst, buf, buf)`). ⛔ If anyone ever reproduces the oracle's three separate call
	 * sites — considered and rejected in the comment above the dispatcher — writing through `out`
	 * becomes a WILD 1-BYTE STORE. Writing through `in` is register-exact with the oracle, the same
	 * size, and safe either way. Two witnesses for the $5 fact: the dispatcher's control flow, and
	 * the oracle's own i2c_eeprom_set (a 2-arg row) using $6 as free scratch — a compiler never
	 * clobbers a live incoming argument. */
	(void)out;
	in[0] = inst->i2c_addr;
	return 0;
}

/*
 * nr 4 / nr 5 — write-protect a run, or release it.
 *
 * The wire header here is a COUNT and a START, not a start/end pair: the oracle's loop counter is
 * initialised to 0 and compared against the count, and the store index is `start + i`. An inverted
 * range therefore cannot occur; the nearest analogue, count == 0, writes nothing and returns 0.
 *
 * ⚠ `wp[]` is ONE BYTE PER DATA BYTE and is bit-granular WITHIN that byte: a set bit protects the
 *   matching data bit, so 0xFF suppresses the byte entirely. It is NOT a bitmap — `wr_flags`/
 *   `rd_flags` four displacements away ARE. Both conventions live in one struct.
 * ⚠ `_set` and `_clear` are byte-identical in the oracle bar the fill value (0xFF vs 0x00). There is
 *   no bound, argument, return or polarity asymmetry to preserve here, unlike the bosa loopmode pair.
 */
static int sfp_i2c_wp_range_fill(struct sfp_i2c_instance *inst, const u8 *in, u8 fill)
{
	const struct sfp_i2c_block_hdr *h = (const struct sfp_i2c_block_hdr *)in;
	u16 num   = SFP_I2C_BE16(h->count_hi, h->count_lo);
	u16 start = SFP_I2C_BE16(h->start_hi, h->start_lo);
	int i;

	/*
	 * #FAITHFUL-DEVIATION(sfp_i2c bound): stock bounds this at start+num <= 640 — the DATA array's
	 * bound applied to the 256-byte wp[] array, because these handlers are the data accessors with
	 * the array displacement swapped and the bound came along with the copy (proven: a byte diff of
	 * the two sections differs in exactly one 4-byte word). In stock, start+num > 256 walks past the
	 * 976-byte instance and silently corrupts the I2C address, the write-pending latch, the
	 * password, the unlock level and the next instance's data; on minor 1 it reaches the GPIO
	 * numbers cleanup_module later frees. We bound it to wp[]'s own size. In-range behaviour is
	 * byte-identical to stock; 256 is the SFF-8472 A0 page size, so no legitimate request exceeds it.
	 */
	if ((int)start + (int)num > (int)SFP_I2C_WP_SIZE)
		return SFP_I2C_ERR_RANGE;

	for (i = 0; i < num; i++)
		inst->wp[start + i] = fill;

	return 0;
}

static int i2c_eeprom_wp_range_set(struct sfp_i2c_instance *inst, u8 *in, u8 *out)
{
	(void)out;
	return sfp_i2c_wp_range_fill(inst, in, 0xFF);
}

static int i2c_eeprom_wp_range_clear(struct sfp_i2c_instance *inst, u8 *in, u8 *out)
{
	(void)out;
	return sfp_i2c_wp_range_fill(inst, in, 0x00);
}

/*
 * nr 6 / nr 7 — drain the "written"/"read" bitmaps.
 *
 * These are CLEAR-ON-READ: each visited bit is reported into out[4 + i] as 0 or 1 and then cleared.
 * The two functions differ in the oracle by exactly four bytes: the bitmap displacement (0x381 vs
 * 0x3A1) in three instructions, one branch offset, and `wr_get`'s extra clear of write_pending on
 * its success path — `rd_get` has no equivalent instruction.
 */
static int sfp_i2c_flags_drain(struct sfp_i2c_instance *inst, const u8 *in, u8 *out, u8 *bitmap)
{
	const struct sfp_i2c_block_hdr *h = (const struct sfp_i2c_block_hdr *)in;
	u16 num  = SFP_I2C_BE16(h->count_hi, h->count_lo);
	u16 offs = SFP_I2C_BE16(h->start_hi, h->start_lo);
	u16 i;

	/*
	 * #FAITHFUL-DEVIATION(sfp_i2c bound): stock bounds this at offs+num <= 640 while indexing a
	 * 256-BIT (32-byte) bitmap, so for an index >= 256 it both READS and WRITES up to 48 bytes past
	 * the bitmap and 33 bytes past the instance struct — leaking one bit of, and clearing one bit
	 * in, the I2C address, the write-pending latch, the password and the unlock level, then the next
	 * instance's data. Silent: no error, no log. We bound the INDEX SPACE to the bitmap's own 256
	 * bits. In-range behaviour is byte-identical to stock.
	 */
	if ((int)offs + (int)num > (int)SFP_I2C_FLAG_BITS)
		return SFP_I2C_ERR_RANGE;

	for (i = 0; i < num; i++) {
		unsigned int idx = (unsigned int)offs + i;

		out[sizeof(*h) + i] = (u8)((bitmap[idx >> 3] >> (idx & 7)) & 1);
		bitmap[idx >> 3] &= (u8)~(1u << (idx & 7));      /* clear-on-read */
	}

	return 0;
}

static int i2c_eeprom_wr_get(struct sfp_i2c_instance *inst, u8 *in, u8 *out)
{
	int ret = sfp_i2c_flags_drain(inst, in, out, (u8 *)inst->wr_flags);

	/* ⚠ ASYMMETRY WITH rd_get, AND IT IS REAL: only wr_get clears the host-write-pending latch, and
	 * only on the success path. sfp_i2c_poll() gates on that latch, so dropping this clear would
	 * leave poll() permanently reporting a pending write. */
	if (ret == 0)
		inst->write_pending = 0;

	return ret;
}

static int i2c_eeprom_rd_get(struct sfp_i2c_instance *inst, u8 *in, u8 *out)
{
	return sfp_i2c_flags_drain(inst, in, out, (u8 *)inst->rd_flags);
}

/* nr 8 — a pure stub in the oracle: returns 0 and touches nothing. 8 bytes of code. Keep it that
 * way; its name invites "finishing" it. */
static int i2c_eeprom_current_set(struct sfp_i2c_instance *inst, u8 *in, u8 *out)
{
	(void)inst; (void)in; (void)out;
	return 0;
}

/* nr 9 / nr 10 — bulk read/write of the write-protect array. These ARE i2c_eeprom_set/get with the
 * array displacement changed; see the deviation note in sfp_i2c_wp_range_fill for why the bound
 * differs from stock's. */
static int i2c_eeprom_wp_mask_set(struct sfp_i2c_instance *inst, u8 *in, u8 *out)
{
	const struct sfp_i2c_block_hdr *h = (const struct sfp_i2c_block_hdr *)in;
	u16 len  = SFP_I2C_BE16(h->count_hi, h->count_lo);
	u16 offs = SFP_I2C_BE16(h->start_hi, h->start_lo);
	int i;

	(void)out;

	/* #FAITHFUL-DEVIATION(sfp_i2c bound): stock uses 640 against a 256-byte array — see
	 * sfp_i2c_wp_range_fill. In-range behaviour is byte-identical. */
	if ((int)offs + (int)len > (int)SFP_I2C_WP_SIZE)
		return SFP_I2C_ERR_RANGE;

	for (i = 0; i < len; i++)
		inst->wp[offs + i] = in[sizeof(*h) + i];

	return 0;
}

static int i2c_eeprom_wp_mask_get(struct sfp_i2c_instance *inst, u8 *in, u8 *out)
{
	const struct sfp_i2c_block_hdr *h = (const struct sfp_i2c_block_hdr *)in;
	u16 len  = SFP_I2C_BE16(h->count_hi, h->count_lo);
	u16 offs = SFP_I2C_BE16(h->start_hi, h->start_lo);
	int i;

	/* #FAITHFUL-DEVIATION(sfp_i2c bound): as above. */
	if ((int)offs + (int)len > (int)SFP_I2C_WP_SIZE)
		return SFP_I2C_ERR_RANGE;

	for (i = 0; i < len; i++)
		out[sizeof(*h) + i] = inst->wp[offs + i];

	return 0;
}

/*
 * nr 11 — merge one byte under a mask.
 *
 * ⚠⚠ THE MASK POLARITY HERE IS THE INVERSE OF i2c_eeprom_write_byte's. Here a SET mask bit means
 *    WRITE the new bit; in write_byte a set wp[] bit means KEEP the old bit. Two masked-byte-merge
 *    functions in one module with opposite conventions — sharing a helper between them compiles
 *    cleanly and writes the complement.
 * The bound is a single-address check (`addr < 0x280`), correct for data[640]; no deviation needed.
 */
static int i2c_eeprom_masked_set(struct sfp_i2c_instance *inst, u8 *in, u8 *out)
{
	u16 addr = SFP_I2C_BE16(in[0], in[1]);
	u8  val  = in[2];
	u8  mask = in[3];
	u8  old;

	(void)out;

	if (addr >= SFP_I2C_DATA_SIZE)
		return SFP_I2C_ERR_RANGE;

	old = inst->data[addr];
	inst->data[addr] = (u8)((old & (u8)~mask) | (val & mask));
	return 0;
}

/* Writes the doorbell VPE1 polls. ⚠ MUST be a 32-bit store even though the value is masked to 8
 * bits: a byte store would land on the region's 0x7A8 instead of 0x7AB on this big-endian target.
 * The oracle has no NULL check here; reproduced. */
static void sfp_i2c_processing_enable(u8 enable)
{
	i2c_slave_dev->processing_enable = (u32)(enable & 0xFFu);
}

/* nr 12 — booleanise the payload byte and ring the doorbell. */
static int i2c_processing_enable(struct sfp_i2c_instance *inst, u8 *in, u8 *out)
{
	(void)inst; (void)out;
	sfp_i2c_processing_enable(in[0] ? 1 : 0);
	return 0;
}

/*
 * nr 13 — VALIDATE-ONLY. The oracle writes nothing at all: it accepts 0x70 and 0x80 and rejects
 * everything else with -1. ⚠ -1 here, not -3: this one handler has its own literal.
 * ✅ RESOLVED 2026-08-20 (W37 §2.4) — this was `TODO(unspecced): what 0x70 / 0x80 mean`, and the
 * TODO is now CLOSED as BOUNDED rather than answered, which is a stronger result:
 *   (a) THE BEHAVIOUR is fully settled and our C already matches it exactly — read one byte, write
 *       nothing, return 0 for {0x70, 0x80} and -1 for everything else. The TODO never gated the port.
 *   (b) THE MEANING IS NOT IN THE ORACLE, with method and span: the whole of `.rodata.str1.4`
 *       (0x2D4 B, the module's only string section) is 24 strings, none mentioning write protection,
 *       0x70, 0x80 or a page. The only other 0x70/0x80 immediates in any executable section bound the
 *       PAGE byte to {0x70,0x71,0x72} inside the two dead byte-level functions — a different field,
 *       with no evidence in the ELF linking the two.
 *   (c) ⭐ THE MEANING IS UNOBSERVABLE IN THE ENTIRE STOCK DELIVERY. This row's command word
 *       0x8001530D occurs in exactly one userland file (`opt/lantiq/bin/sfp_i2c`), inside a wrapper
 *       at vaddr 0x404A74 that NOTHING CALLS — no jal/jalx targets it and no data word holds its
 *       address — and that wrapper applies the SAME {0x80, 0x70} filter before issuing the ioctl,
 *       returning 0 with no ioctl for any other value.
 * ⇒ There is nothing further to learn from the delivery, so do not re-open this as a decode task.
 * The residual is stated: a client that built the ioctl number arithmetically at runtime would evade
 * the census, and the stock userland does not (all five numbers it uses are literal pool words).
 * Original note follows, still accurate: they are the only accepted values and the function has no
 * side effect, so the meaning lives in the userland caller, which is outside the oracle's .ko.
 */
static int drv_sfp_i2c_a0_eeprom_wp_set(struct sfp_i2c_instance *inst, u8 *in, u8 *out)
{
	(void)inst; (void)out;

	if (in[0] == 0x70 || in[0] == 0x80)
		return 0;

	return SFP_I2C_ERR_BADVALUE;
}

/* ================================================================================================
 * SECTION 2 — the dispatch table. NR ORDER IS THE ABI: the id in each row must equal its index, and
 * the dispatcher re-checks that per call as defence in depth.
 * ============================================================================================== */

static const struct sfp_i2c_entry sfp_i2c_eeprom_function_table[SFP_I2C_TABLE_ENTRIES] = {
	/* word0 is the LITERAL userland ioctl number, transcribed from the oracle's own
	 *   .rodata.sfp_i2c_eeprom_function_table (224 B = 14 x 16), NOT computed from _IOC() here.
	 *   Transcribed rather than computed on purpose: computing it would assert OUR kernel's
	 *   _IOC bit layout, when the thing that must match is the 2017 uClibc userland's #define.
	 *   It decodes as _IOC(dir,'S',nr,max(size_in,size_out)) on all 14 rows — dir bit31 = write,
	 *   bit30 = read, and row 8 is _IOC_NONE (0x20000000) because it carries no payload at all. */
	{ 0x82845300u, 644,   0, i2c_eeprom_set              },  /* _IOW ('S', 0, 644) */
	{ 0xc2845301u,   4, 644, i2c_eeprom_get              },  /* _IOWR('S', 1, 644) */
	{ 0x80015302u,   1,   0, drv_sfp_i2c_addr_set        },  /* _IOW ('S', 2,   1) */
	{ 0x40015303u,   0,   1, drv_sfp_i2c_addr_get        },  /* _IOR ('S', 3,   1) */
	{ 0x80045304u,   4,   0, i2c_eeprom_wp_range_set     },  /* _IOW ('S', 4,   4) */
	{ 0x80045305u,   4,   0, i2c_eeprom_wp_range_clear   },  /* _IOW ('S', 5,   4) */
	{ 0xc2845306u,   4, 644, i2c_eeprom_wr_get           },  /* _IOWR('S', 6, 644) */
	{ 0xc2845307u,   4, 644, i2c_eeprom_rd_get           },  /* _IOWR('S', 7, 644) */
	{ 0x20005308u,   0,   0, i2c_eeprom_current_set      },  /* _IO  ('S', 8)      */
	{ 0x82845309u, 644,   0, i2c_eeprom_wp_mask_set      },  /* _IOW ('S', 9, 644) */
	{ 0xc284530au,   4, 644, i2c_eeprom_wp_mask_get      },  /* _IOWR('S',10, 644) */
	{ 0x8004530bu,   4,   0, i2c_eeprom_masked_set       },  /* _IOW ('S',11,   4) */
	{ 0x8001530cu,   1,   0, i2c_processing_enable       },  /* _IOW ('S',12,   1) */
	{ 0x8001530du,   1,   0, drv_sfp_i2c_a0_eeprom_wp_set},  /* _IOW ('S',13,   1) */
};
/* 🔴 THE TODO THAT USED TO SIT HERE IS DELETED, AND IT WAS WRONG. It read: "byte 2 of every oracle
 *    word0 is 0x53 and is tested by neither the dispatcher nor the table checker, so it is
 *    reproduced as nothing." Byte 2 IS 'S' and it IS tested — against _IOC_TYPE(cmd) at +0x60 — and
 *    the whole word is the userland #define, not an internal flag soup. It is now reproduced
 *    exactly, and sfp_i2c_ioctl_table_check asserts both halves mechanically. */


/*
 * Run once from init. Three checks, and a violation aborts the module load — which is the point: a
 * wrong id or a direction flag that disagrees with its size is caught loudly here rather than
 * mis-dispatching silently later. ⚠ It does NOT check the handler pointer for NULL (the oracle never
 * loads entry+0xc), so a missing handler is not caught here.
 */
static int sfp_i2c_ioctl_table_check(const struct sfp_i2c_entry *table, u32 count)
{
	u32 i;
	/* W35 D1, 2026-08-20: the oracle scans ALL `count` rows and reports every bad one; we used to
	 * early-return on the first. Internal only (init aborts either way, and this runs once at
	 * insmod on a compile-time-constant table), but matching it costs nothing and a full report is
	 * strictly more useful when a row IS wrong. */
	int bad = 0;

	for (i = 0; i < count; i++) {
		const struct sfp_i2c_entry *e = &table[i];

		if ((e->flags_id & 0xFFu) != i) {
			pr_err("[%s] table id mismatch at %u\n", SFP_I2C_NAME, i);
			bad = -1;
		}
		if ((e->flags_id & SFP_I2C_F_HAS_IN) && e->size_in == 0) {
			pr_err("[%s] dir mismatch: write with size_in 0\n", SFP_I2C_NAME);
			bad = -1;
		}
		if ((e->flags_id & SFP_I2C_F_HAS_OUT) && e->size_out == 0) {
			pr_err("[%s] dir mismatch: read with size_out 0\n", SFP_I2C_NAME);
			bad = -1;
		}
		/* ⭐ ADDED 2026-08-19, and these two are not defence-in-depth for its own sake — they are
		 *    the clauses that would have CAUGHT the refuted 0x53 reading. Both hold for all 14 rows
		 *    of the oracle's own table, verified against its .rodata bytes before being written. */
		if (SFP_I2C_IOC_TYPE(e->flags_id) != SFP_I2C_IOC_MAGIC) {
			pr_err("[%s] table row %u is not an 'S' command\n", SFP_I2C_NAME, i);
			bad = -1;
		}
		if (SFP_I2C_IOC_SIZE(e->flags_id) !=
		    (e->size_in > e->size_out ? e->size_in : e->size_out)) {
			pr_err("[%s] table row %u size field disagrees with its payload sizes\n",
			       SFP_I2C_NAME, i);
			bad = -1;
		}
	}

	/* ⚠ OURS-ONLY DEVIATION, marked per W35 D2: the two checks above (the 'S' type and the size
	 * field) do not exist in the oracle's checker. They are correct for all 14 rows — verified
	 * against its own .rodata bytes — and they are the clauses that would have caught the refuted
	 * 0x53 reading. They are NOT oracle behaviour; do not cite them as such. */
	return bad;
}

/* ================================================================================================
 * SECTION 3 — the dispatcher.  🔴 NOT FINISHED. READ THIS BEFORE WIRING THE MODULE UP.
 * ============================================================================================== */

/*
 * The dispatcher — PORTED 2026-08-19 from W14_SFP_I2C_EEPROM_IOCTL_CTRL_BLOCK.md, which settled the
 * one thing that had kept this a stub: the layout of the 12-byte userland control block. Every field
 * of it is now `verified` against the disassembly, so nothing here is invented.
 *
 * ORDER IS THE SPEC. The oracle's checks run in exactly this sequence, and two of them are ordered in
 * a way that matters:
 *   +0x04  _IOC_SIZE(cmd) >= 672  -> printk + return -0x16.  This is FIRST, before the type check, so
 *                                   an oversized command is reported as a size error even when its
 *                                   type is wrong. 672 == sizeof(io_buf), from readelf -SW.
 *   +0x60  _IOC_TYPE(cmd) != 'S'  -> return -5.  ⚠ THIS is the 0x53 test. See the long note on
 *                                   `state` in the header: it is NOT a check on instance+0x3C1.
 *   +0x6c  nr >= 14               -> return -5
 *   +0x84  table[nr] id != nr     -> return -5   (byte 3 of word0, re-checked per call)
 *
 * ⚠ NO -EFAULT EXISTS ANYWHERE IN THIS FUNCTION. All five __copy_user residuals are discarded, and
 *   the oracle even returns 0 at +0x238 when access_ok() on the control block fails AFTER the handler
 *   has already run. So a bad userland pointer produces a silent partial operation, not an error.
 *   That is faithful, it is strange, and it must not be "fixed" -- the stock userland's error
 *   handling is written against this behaviour.
 *
 * ⚠ ARITY: the oracle has THREE call sites, picked by (size_in!=0, size_out!=0) -- 3-arg at +0x16c
 *   with in and out ALIASED to the same io_buf, 2-arg at +0x190, 1-arg at +0x1a4. Our handlers all
 *   share one 3-arg signature, so we always pass three; on O32 the surplus arguments are harmless
 *   and every handler that lacks a payload ignores them. The aliasing on the 3-arg path is NOT an
 *   accident to be tidied away -- it IS the ABI, and i2c_eeprom_get/wr_get/rd_get rely on reading
 *   their input out of the same buffer they write their output into.
 */
static long sfp_i2c_eeprom_ioctl(struct sfp_i2c_instance *inst, unsigned int cmd,
				 unsigned long arg, u8 *buf)
{
	struct sfp_i2c_ioctl_ctrl ctrl = { 0, 0, 0 };
	const struct sfp_i2c_entry *e;
	u32 nr, len;
	int rc;

	if (SFP_I2C_IOC_SIZE(cmd) >= SFP_I2C_IO_BUF_SIZE) {
		/* W35 D10: no trailing newline in the oracle's format string. */
		pr_err("[%s] buffer size", SFP_I2C_NAME);
		return SFP_I2C_ERR_BUFSIZE;
	}

	if (SFP_I2C_IOC_TYPE(cmd) != SFP_I2C_IOC_MAGIC)
		return SFP_I2C_ERR_DISPATCH;

	nr = cmd & 0xffu;
	if (nr >= SFP_I2C_TABLE_ENTRIES)
		return SFP_I2C_ERR_DISPATCH;

	e = &sfp_i2c_eeprom_function_table[nr];
	if ((e->flags_id & 0xffu) != nr)
		return SFP_I2C_ERR_DISPATCH;

	/* The block is read whole. Its rc field is pre-zeroed (+0x28) and never loaded, so whatever
	 * userland put there is irrelevant; the zeroing only matters on a path that copies the block
	 * back without having reached a handler. A failed copy leaves the zeros in place. */
	if (copy_from_user(&ctrl, (void __user *)arg, sizeof(ctrl))) {
		/* residual deliberately discarded -- see the NO -EFAULT note above */
	}
	ctrl.rc = 0;

	if (e->size_in) {
		/* UNSIGNED compare, and userland's length CAPS ours rather than overriding it. */
		len = (ctrl.len < e->size_in) ? ctrl.len : e->size_in;
		if (copy_from_user(buf, (void __user *)(uintptr_t)ctrl.pdata, len)) {
			/* residual deliberately discarded */
		}
	}

	/* ⛔ THE UNIFORM 3-ARG CALL IS LOAD-BEARING, NOT A STYLE CHOICE (W38 A0.1, 2026-08-20).
	 * The oracle has THREE call sites, and on its 2-ARG site — reached whenever exactly ONE of
	 * `size_in`/`size_out` is nonzero — the single live buffer is in **$5, argument 2, never $6**.
	 * $5/$6 are caller-saved and are clobbered by the five earlier `__copy_user` calls, so whichever
	 * one the oracle did not set holds a STALE value. Passing `buf` twice here makes every handler
	 * correct regardless of which register it reads.
	 * ⇒ If you ever split this into the oracle's three arities, audit every row with exactly one
	 *   nonzero size field, because each lands on that 2-arg site. Audited 2026-08-20: only nr 3
	 *   (`drv_sfp_i2c_addr_get`) both lands there AND writes to its buffer, and it has since been
	 *   made register-exact (`in[0] = ...`, i.e. $5). nr 12 already reads `in`/$5. Every row with
	 *   BOTH sizes nonzero uses the 3-arg site and is unaffected. */
	rc = e->handler(inst, buf, buf);

	ctrl.rc = (u32)rc;

	if (e->size_out) {
		if (copy_to_user((void __user *)(uintptr_t)ctrl.pdata, buf, e->size_out)) {
			/* residual deliberately discarded */
		}
	}

	/* The oracle's two stores (+0x1f8 size_out, +0x1fc zero) collapse to one assignment.
	 * 🔴 THE REASON THIS COMMENT USED TO GIVE WAS FALSE (W35 D9, corrected 2026-08-20). It claimed
	 * "table_check has already established size_out == 0 exactly when HAS_OUT is clear". It has not:
	 * table_check only checks `HAS_OUT => size_out != 0`, never the converse. The equivalence holds
	 * because the fourteen SHIPPED rows happen to have `size_out == 0` on every bit30-clear row —
	 * not because anything enforces it. Our own extra check (`_IOC_SIZE == max(size_in,size_out)`)
	 * makes it almost enforced, but a row with `size_in >= size_out != 0` and bit30 clear would
	 * still slip through. ⇒ The collapse is correct for THIS TABLE, which is a compile-time
	 * constant, so it is safe — but it rests on the table's contents, not on a checked invariant.
	 * ⚠ Related, same function: we gate the two copies on `size_in`/`size_out` where the oracle
	 * gates them on word0 bit31/bit30 (`bgez` at +0xd0, `ext $2,$2,0x1e,0x1` at +0x1b4). Identical
	 * for all 14 shipped rows; internal only. */
	ctrl.len = e->size_out;

	if (copy_to_user((void __user *)arg, &ctrl, sizeof(ctrl))) {
		/* residual deliberately discarded -- the oracle returns 0 here too (+0x238) */
	}

	return 0;
}

/* ================================================================================================
 * SECTION 4 — the file operations.
 * ============================================================================================== */

static int sfp_i2c_open(struct inode *inode, struct file *filp)
{
	unsigned int minor = iminor(inode);

	if (minor >= SFP_I2C_INSTANCES)
		return SFP_I2C_ERR_NODEV;
	if (!i2c_slave_dev)
		return SFP_I2C_ERR_NODEV;

	/* The oracle computes minor*61*16 == minor*0x3D0 by shifts; indexing the array is the same
	 * arithmetic and keeps the stride tied to the struct the assertions pin. */
	filp->private_data = (void *)&i2c_slave_dev->inst[minor];
	return 0;
}
/* ⚠ There is no .release handler in the oracle, and none is needed: open() allocates nothing, it
 * just computes a pointer into an always-present region. */

static long sfp_i2c_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct sfp_i2c_instance *inst = filp->private_data;

	/* The oracle's sfp_i2c_ioctl is a 4-instruction tail call that injects &io_buf as a 4th
	 * argument the kernel's own ioctl triplet does not carry. */
	return sfp_i2c_eeprom_ioctl(inst, cmd, arg, io_buf);
}

/*
 * Non-blocking by construction: the oracle never calls poll_wait and never references the
 * poll_table at all. It scans the 32 write-flag bytes and gates on the write-pending latch.
 */
static __poll_t sfp_i2c_poll(struct file *filp, struct poll_table_struct *wait)
{
	struct sfp_i2c_instance *inst = filp->private_data;
	unsigned int i;

	(void)wait;

	for (i = 0; i < SFP_I2C_FLAG_BYTES; i++) {
		if (inst->wr_flags[i] && inst->write_pending)
			return 1;
	}

	return 0;
}

static ssize_t sfp_i2c_read(struct file *filp, char __user *ubuf, size_t len, loff_t *ppos)
{
	struct sfp_i2c_instance *inst = filp->private_data;

	/* `inst->data` is deliberately `inst + 1`: data[] starts at instance +0x001 because +0x000 is
	 * the cursor. This is the call that proves it. */
	return simple_read_from_buffer(ubuf, len, ppos, (void *)inst->data, SFP_I2C_DATA_SIZE);
}

static ssize_t sfp_i2c_write(struct file *filp, const char __user *ubuf, size_t len, loff_t *ppos)
{
	struct sfp_i2c_instance *inst = filp->private_data;

	return simple_write_to_buffer((void *)inst->data, SFP_I2C_DATA_SIZE, ppos, ubuf, len);
}

static const struct file_operations i2c_fops = {
	.owner		= THIS_MODULE,
	.read		= sfp_i2c_read,
	.write		= sfp_i2c_write,
	.poll		= sfp_i2c_poll,
	.unlocked_ioctl	= sfp_i2c_ioctl,
	.open		= sfp_i2c_open,
	/* no .release, no .llseek, no .compat_ioctl — the oracle's fops has exactly these six slots
	 * populated and nothing else. */
};

/* ================================================================================================
 * SECTION 5 — functions that are UNREACHABLE in the shipped stock module.
 *
 * Three independent witnesses agree these five are referenced by ZERO relocations anywhere in the
 * oracle .ko: an exhaustive relocation census over all 24 .rel* sections with 19 positive controls,
 * plus two later per-function decode passes. They are the software I2C-MASTER bit-bang primitive set;
 * the byte-level state machine that actually runs lives in sfp_i2c_vpe.bin on VPE1.
 *
 * They are kept because they DOCUMENT the struct semantics in code — the cursor's wrap, the write
 * protect polarity, the page window. ⛔ Nothing references them, and nothing should: wiring one up
 * would put a second writer on state the coprocessor owns.
 * ============================================================================================== */

/* ⚠ MASK POLARITY IS THE OPPOSITE OF i2c_eeprom_masked_set's: a SET wp[] bit KEEPS the old bit. */
static void __maybe_unused i2c_eeprom_write_byte(struct sfp_i2c_instance *inst, u8 addr, u8 value)
{
	u8 keep = inst->wp[addr];

	inst->data[addr] = (u8)((inst->data[addr] & keep) | (value & (u8)~keep));
}

static void __maybe_unused i2c_eeprom_set_offs(struct sfp_i2c_instance *inst, u8 offs)
{
	inst->cursor = offs;
}

/* 8-bit WRAPPING read-modify-write of the cursor — the wrap is the semantic, not an accident. */
static void __maybe_unused i2c_eeprom_adjust_offs(struct sfp_i2c_instance *inst, u8 delta)
{
	inst->cursor = (u8)(inst->cursor + delta);
}

static u8 __maybe_unused i2c_eeprom_read_next_byte(struct sfp_i2c_instance *inst)
{
	u8 v = inst->data[inst->cursor];

	inst->cursor = (u8)(inst->cursor + 1);          /* wraps at 256 */
	return v;
}

/*
 * 🔴 NOT PORTED, ON PURPOSE — this is a decision, not an omission.
 * `i2c_eeprom_write_next_byte` is 612 bytes — **12.6% of the oracle module's 4,840 executable
 * bytes** (this said "17%" until 2026-08-20; that figure used a `.text.*`-only denominator of 3,568 B
 * which EXCLUDES `.init.text` 1,096 B and `.exit.text` 176 B. W16's "26.5%" for the whole dead set
 * shares the same inflated denominator and is 19.5% on the honest one. State the denominator) — and entirely
 * unreachable in the shipped .ko. A half-transcribed 21-block state machine would be worse than
 * nothing: it would look portable and be wrong. The complete decode — the unlock levels (0x10 upper
 * half / 0x15 lower + page-0 upper except 0xE6 / 0x20 everything incl. pages 0x70-0x72), the
 * hard-coded password 0x7E755D4F, the two soft passwords at data[0x178]/data[0x17C], GPIO34 driven
 * LOW on unlock and HIGH on failure, and the fact that the cursor advances on EVERY path so a
 * refused write leaves a HOLE rather than shifting later bytes — is in
 * port_scoping/a4_specs/W13_SFP_I2C_BIG_BODIES.md §3. Port it from there if a reason ever appears.
 */

/* ================================================================================================
 * SECTION 6 — module init and exit.
 *
 * ⚠ SEVERAL STEPS BELOW LOOK LIKE BUGS AND ARE REPRODUCED DELIBERATELY. Each is measured in the
 *   oracle's .init.text/.exit.text; "fixing" one silently diverges the port:
 *     · the region memset is the FIRST substantive act, before the table check;
 *     · GPIO 34 is requested and configured and NEVER freed — a rmmod leaks it, and its number is
 *       never even stored where cleanup could find it;
 *     · GPIO 34's request LABEL is the literal string "gpio34 request failed\n" — a vendor
 *       copy-paste slip, reproduced verbatim;
 *     · gpio_direction_output(34, 1)'s return value is not checked;
 *     · if the GPIO 34 request fails, GPIOs 39/40 are NOT freed on that path, though other paths
 *       do free them;
 *     · NONE of the four VPE/firmware failures makes init return nonzero.
 * ============================================================================================== */

static int __init sfp_i2c_init(void)
{
	const struct firmware *fw;
	u32 load_addr;
	unsigned int i;
	int ret;

	/* ⛔ NO VERSION BANNER HERE, DELIBERATELY (removed 2026-08-19). We used to print
	 * "[sfp_i2c] SFP EEPROM emulation, version 2.2.1" and the ORACLE HAS NO SUCH STRING — its whole
	 * message set is five format strings and that is not one of them. Measured on the bench: stock
	 * prints exactly ONE [sfp_i2c] line for a successful init (the "vpe code <...> loaded!" one), we
	 * printed three. The stock userland's own monitors read dmesg, so an extra line is a real if small
	 * divergence, and it costs nothing to not print it. */
	/* 🔴 THE BANNER IS BACK, AND ITS DELETION IS THE MOST INSTRUCTIVE MISTAKE IN THIS MODULE.
	 * It was removed 2026-08-19 on the grounds that "the ORACLE HAS NO SUCH STRING — its whole
	 * message set is five format strings and that is not one of them", backed by a bench count of
	 * `[sfp_i2c]` lines (stock 1, ours 3). Both halves were wrong, and W36 found it 2026-08-20:
	 *   · the oracle's $LC0 IS this string, printed as init's FIRST act, BEFORE the memset;
	 *   · it is in stock's own dmesg (stock_dmesg_baseline.txt:38);
	 *   · it carries NO `[%s]` and NO argument — so a probe that counts `[sfp_i2c]`-prefixed lines
	 *     is STRUCTURALLY BLIND to it. The measurement that justified the deletion could not see
	 *     the evidence that refutes it.
	 * ⭐ That is a sharper failure than METHOD 4's "a probe that did not run": this probe RAN, and
	 *    its selector excluded the answer. Verified three ways before restoring (stock dmesg, the
	 *    oracle .ko, and absence from ours). ⛔ Do not delete it again on a line-count argument. */
	printk(KERN_INFO "GPON SFP I2C Slave Driver, Version 2.2.1 "
			 "(c) Copyright 2015, Lantiq Beteiligungs-GmbH & Co. KG\n");

	i2c_slave_dev = (volatile struct sfp_i2c_region *)SFP_I2C_SLAVE_BASE;
	memset((void *)i2c_slave_dev, 0, SFP_I2C_REGION_SIZE);
	/* The region is now all-zero. That is the whole story, and the note that used to sit here was
	 * WRONG in a way that mattered:
	 *
	 * 🔴 IT CLAIMED "instance->state is 0 and NOT 0x53 — so every ioctl would be rejected with -5
	 *    until something writes the magic", and hypothesised a VPE1 ready-handshake. REFUTED
	 *    2026-08-19 (W14). The 0x53 test in sfp_i2c_eeprom_ioctl is on **_IOC_TYPE(cmd)** — the
	 *    command word — not on this byte. The oracle does `lbu $4,0x3c1($3)` at +0x24 and then
	 *    DESTROYS $4 at +0x2c with `ext $4,$5,0x8,0x8` before the `bne` at +0x60, so the load is
	 *    dead and instance+0x3C1 gates nothing. Nobody needs to write it and no handshake is
	 *    implied. An all-zero region is fully functional, which the r185 bench run confirms: all
	 *    fourteen verbs are reachable with the region left at zero.
	 * ⇒ Nothing is owed here. Do not add a seed, and do not re-file the handshake question. */

	/* W36 D3: EVERY nonzero return in the oracle's .init.text is a PROPAGATED value — the section
	 * contains NO `addiu $2,$zero,-N` anywhere. We used to substitute our own constants here
	 * (-EINVAL / -EBUSY x3), which is `insmod`-observable. Reproduced 2026-08-20:
	 *   · the table check's own -1 is returned verbatim (W35 reached the same -1 from the
	 *     checker's end, independently — two agents, two methods, one answer);
	 *   · each gpio_request failure returns THE CALLEE's errno. */
	ret = sfp_i2c_ioctl_table_check(sfp_i2c_eeprom_function_table,
					SFP_I2C_TABLE_ENTRIES);
	if (ret != 0)
		return ret;

	ret = gpio_request(SFP_I2C_GPIO_SDA, "sfp_i2c:sda");
	if (ret)
		return ret;
	ret = gpio_request(SFP_I2C_GPIO_SCL, "sfp_i2c:scl");
	if (ret) {
		/* ⚠ $LC15 — printed on ALL THREE gpio_request failures in the oracle, and it was ABSENT
		 * from our module entirely until 2026-08-20 (W36 D4, confirmed by `strings -a` with
		 * `vpe code` as the positive control). */
		pr_err("[%s] I2C pin setup failed!", SFP_I2C_NAME);
		gpio_free(SFP_I2C_GPIO_SDA);
		return ret;
	}
	/* ⚠ The label really is an error sentence in the oracle. Reproduced, not tidied. */
	ret = gpio_request(SFP_I2C_GPIO_UNLOCK, "gpio34 request failed\n");
	if (ret) {
		/* ⚠ AND 39/40 ARE DELIBERATELY NOT FREED HERE — stock jumps straight to the error
		 * printer on this path, skipping the two gpio_free calls its other paths perform. */
		pr_err("[%s] I2C pin setup failed!", SFP_I2C_NAME);
		return ret;     /* W36 D3: the callee's errno, not a hard -EBUSY */
	}
	/* Return value deliberately unchecked, as in stock. */
	gpio_direction_output(SFP_I2C_GPIO_UNLOCK, 1);

	i2c_slave_dev->gpio_sda = SFP_I2C_GPIO_SDA;
	i2c_slave_dev->gpio_scl = SFP_I2C_GPIO_SCL;

	ret = alloc_chrdev_region(&i2c_devt, 0, SFP_I2C_INSTANCES, SFP_I2C_NAME);
	if (ret) {
		pr_err("[%s] alloc_chrdev_region failed\n", SFP_I2C_NAME);
		gpio_free(SFP_I2C_GPIO_SCL);
		gpio_free(SFP_I2C_GPIO_SDA);
		return ret;
	}

	cdev_init(&i2c_cdev, &i2c_fops);
	ret = cdev_add(&i2c_cdev, i2c_devt, SFP_I2C_INSTANCES);
	if (ret) {
		unregister_chrdev_region(i2c_devt, SFP_I2C_INSTANCES);
		gpio_free(SFP_I2C_GPIO_SCL);
		gpio_free(SFP_I2C_GPIO_SDA);
		return ret;
	}

	/* ⚠ 6.12 class_create() takes ONE argument; the oracle's __class_create(owner, name) form does
	 * not compile. ⚠ And a failure here does NOT propagate in stock — it unwinds and still reports
	 * success. Reproduced. */
	sfp_i2c_class = class_create(SFP_I2C_NAME);
	if (IS_ERR(sfp_i2c_class)) {
		pr_err("[%s] class_create failed\n", SFP_I2C_NAME);
		cdev_del(&i2c_cdev);
		/* W36 D2, 2026-08-20: the brief's claim that stock "unwinds and still returns 0" here is
		 * REFUTED. The oracle's +0x1b0 loads $16 from .bss.sfp_i2c_class, which +0x18c has just
		 * filled with the ERR_PTR, and that path never reaches the `move $16,$zero` at +0x3a4 —
		 * so it returns PTR_ERR(class). Its `j 0x3c4` at +0x1b4 ALSO passes through
		 * unregister_chrdev_region (a0 set in the j's delay slot), which we were skipping. */
		unregister_chrdev_region(i2c_devt, SFP_I2C_INSTANCES);
		gpio_free(SFP_I2C_GPIO_SCL);
		gpio_free(SFP_I2C_GPIO_SDA);
		return PTR_ERR(sfp_i2c_class);
	}

	for (i = 0; i < SFP_I2C_INSTANCES; i++)
		sfp_i2c_dev[i] = device_create(sfp_i2c_class, NULL,
					       MKDEV(MAJOR(i2c_devt), i), NULL,
					       "sfp_eeprom%u", i);

	ltq_sysctl_activate(SFP_I2C_SYSCTL_MODULE, SFP_I2C_SYSCTL_MASK);

	/* 🔴 W36 D1, FIXED 2026-08-20 — AND THE COMMENT THAT USED TO SIT HERE WAS REFUTED.
	 * It said: "Zero means no VPE memory, and stock then skips the whole firmware load AND the VPE
	 * start, still returning success." The second half is WRONG. Both early bail-outs are
	 * `j 0x35c` in the oracle (+0x240 for a zero load_addr, +0x27c for a request_firmware
	 * failure) and `0x35c` is THE FIRST `mfc0`. There is no test anywhere in +0x35c..+0x384 and
	 * nothing branches around +0x388/+0x398, so `+0x35c` has three inbound edges and ALL of them
	 * run the CP0 triple, re-fetch the load address, and call vpe1_sw_start. We were omitting five
	 * operations per failure path.
	 * ⚠ `insmod` returns 0 either way, so NOTHING IN-BAND would ever have reported this. The
	 *   instrument that found it was the ordered callee diff, not a size delta — none of W36's four
	 *   defects is size-positive.
	 * ⚠ HAZARD, stated rather than left to luck: the faithful path can call vpe1_sw_start with a
	 *   ZERO load address. That is what stock does. On this bench neither predicate can fire — the
	 *   blob is present and md5-verified in all three locations, and vpe1_load_addr=0x83f00000 is in
	 *   the cmdline — so it is unreachable here, but it is reachable in principle and it is faithful.
	 * ⇒ `goto vpe_start` rather than `return 0`. Do not "tidy" these back into early returns. */
	load_addr = vpe1_get_load_addr(0);
	if (!load_addr) {
		pr_err("[%s] Error: no memory address for vpe!\n", SFP_I2C_NAME);
		goto vpe_start;
	}

	if (request_firmware(&fw, SFP_I2C_FW_NAME, sfp_i2c_dev[0])) {
		pr_err("[%s] Error loading vpe code: %s!\n", SFP_I2C_NAME, SFP_I2C_FW_NAME);
		goto vpe_start;
	}

	/* ⚠ NO TRAILING NEWLINE, DELIBERATELY (W36 D4). The oracle's format string ends at `loaded!`
	 * with a NUL byte immediately after the `!` — verified by reading the raw bytes of both
	 * modules. Consequence: a printk without \n goes to the cont buffer, so this may MERGE with the
	 * following "VPE loader:" line. That is stock's behaviour. Do not add \n to tidy the log. */
	pr_info("[%s] vpe code <%s> with size <%d bytes> loaded!",
		SFP_I2C_NAME, SFP_I2C_FW_NAME, (int)fw->size);

	if (vpe1_get_max_mem(0) < fw->size) {
		/* ⚠ Stock still falls through to the VPE start below on this path — it skips only the
		 * copy and the fixup scan. */
		pr_err("[%s] Error: binary too large!\n", SFP_I2C_NAME);
	} else {
		memcpy((void *)load_addr, fw->data, fw->size);

		/*
		 * THE 0xC0DAFEED BASE-RELOCATION PASS — IMPLEMENTED 2026-08-19 from
		 * port_scoping/a4_specs/W18_SFP_I2C_VPE_IMAGE_FIXUPS.md (oracle `.init.text`
		 * +0x2e4..+0x350 plus the out-of-line message block at +0x400..+0x414).
		 *
		 * 🔴 WHAT WAS HERE BEFORE WAS A STUB THAT PRINTED THE "none found" MESSAGE
		 *    UNCONDITIONALLY, and its comment asserted "finding nothing is the NORMAL outcome for
		 *    the shipped blob". THAT WAS WRONG. Measured on the bench: stock prints exactly ONE
		 *    [sfp_i2c] line for a successful init and it is NOT this one, so stock takes the other
		 *    branch — it finds a marker and applies fixups. Our zero meant the VPE image ran with
		 *    unrelocated absolute pointers, and nothing in-band said so.
		 *
		 * THE SCAN. Full 32-bit unmasked compare against 0xC0DAFEED (`lui 0xc0da` + `ori 0xfeed`,
		 * no relocation on either, so it is a literal). Big-endian: the bytes C0 DA FE ED in
		 * ascending address order; the byte-swapped constant appears nowhere in the module. Stride
		 * 4. ⚠ THE FIRST WORD IS TESTED BEFORE ANY BOUND CHECK — the oracle jumps straight to the
		 * load — and the bound is `p < load_addr + fw->size` compared UNSIGNED (`sltu`). The
		 * increment lives in the `bne`'s DELAY SLOT, which is why the oracle subtracts 4 again on
		 * the match path; expressing it as test-then-increment is the same thing without the fixup.
		 * The scan stops at the FIRST match.
		 *
		 * THE WRITES, with p = the marker's address:
		 *     n   = (int32_t)p[1]                 count, at marker+4
		 *     off = p[2]                          byte offset, at marker+8
		 *     p[0] = load_addr + off              ⚠ THE MARKER WORD IS OVERWRITTEN
		 *     tbl  = (u32 *)(load_addr + off)
		 *     for (int32_t i = 2; i < n; i++) tbl[i] += load_addr
		 * ⚠ `n` IS SIGNED — the oracle's trip test is `slt` (0x2a), NOT the `sltu` (0x2b) it used
		 *   for the scan bound. So n <= 2 gives ZERO iterations rather than a huge unsigned loop.
		 *   That asymmetry between the two comparisons is deliberate in the oracle; keep both.
		 * ⚠ THE TABLE BASE IS DERIVED FROM IMAGE CONTENT, NOT FROM p (`addiu $3,$2,0x8` with
		 *   $2 = load_addr + off), and the first target is &tbl[2].
		 *
		 * ⭐⭐ AND THE SHIPPED BLOB SETTLES THIS — MEASURED 2026-08-19 by reading
		 *   sfp_i2c_vpe.bin (4,060 B) directly, which was W18's own top residual and needed no
		 *   hardware:
		 *       exactly ONE marker, at blob offset 0x6c (word 27), word-aligned
		 *       p[1] count  = 15   (signed)
		 *       p[2] offset = 0xfa0 = 4000
		 *       => tbl = load_addr + 0xfa0, and 0xfa0 != 0x6c, so **tbl != p**
		 *       => the loop relocates tbl[2..14] — 13 words at blob offsets 0xfa8..0xfdb,
		 *          which ends on the blob's LAST byte (4060 == 0xfdc). It fits exactly.
		 *   Controls run alongside: no marker at any UNALIGNED offset, and none for the
		 *   byte-swapped constant — so the big-endian word compare above is the right one.
		 * ⛔ THEREFORE DO NOT COLLAPSE THE TWO-STEP ARITHMETIC into p-relative addressing: the
		 *   real offset points 0xf34 bytes PAST the record, and "it must be the same thing" is
		 *   measurably false for the blob we ship.
		 * ⚠ AND THIS IS WHY THERE IS NO BOUND HERE. Every write from the real record lands inside
		 *   the image, the values are fixed (we ship the blob byte-identical to stock's), and this
		 *   is not a userland payload — so unlike goi_lts_cfg_set's pattern[] or the sfp_i2c flag
		 *   bitmaps, there is no measured hazard to guard. A bound added anyway would be a
		 *   deviation invented for a problem that does not exist, which is the opposite of the
		 *   standard the other two deviations are held to.
		 * ⚠ Every value written is load_addr + <a word read from the copied image>. No kernel
		 *   address is ever installed (the oracle's span carries zero HI16/LO16 relocations).
		 *
		 * THE MESSAGE. Printed iff the scan exhausted the image with no match — and it is NOT an
		 * abort, the oracle falls through to the VPE start either way. The success path prints
		 * NOTHING.
		 * ⚠⚠ AND ITS ABSENCE ALONE DOES NOT PROVE A FIXUP HAPPENED: it is equally absent when
		 *   load_addr is 0, when request_firmware fails, or when the binary is too large. The
		 *   discriminating observable is the TRIPLE — "vpe code <...> loaded!" present AND
		 *   "binary too large!" absent AND this line absent. Since init_module returns 0 on every
		 *   path, insmod's exit status can never show any of it.
		 */
		{
			const u32 SFP_I2C_FIXUP_MAGIC = 0xC0DAFEEDu;
			volatile u32 *p   = (volatile u32 *)load_addr;
			volatile u32 *end = (volatile u32 *)(load_addr + fw->size);
			bool found = false;

			for (;;) {
				if (*p == SFP_I2C_FIXUP_MAGIC) {
					found = true;
					break;
				}
				p++;
				if (!(p < end))          /* unsigned, as the oracle's sltu */
					break;
			}

			if (!found) {
				pr_info("[%s] No address fixups done!\n", SFP_I2C_NAME);
			} else {
				s32 n   = (s32)p[1];     /* SIGNED — see the ⚠ above */
				u32 off = p[2];
				volatile u32 *tbl = (volatile u32 *)(load_addr + off);
				s32 i;

				p[0] = load_addr + off;  /* the marker word itself */

				for (i = 2; i < n; i++)
					tbl[i] += load_addr;
			}
		}
	}

	release_firmware(fw);

	/*
	 * THE THREE CP0 READ-MODIFY-WRITES the oracle performs before starting the VPE.
	 * PORTED 2026-08-19 from port_scoping/a4_specs/W22_SFP_I2C_CP0_SEQUENCE.md, which decoded the
	 * whole 11-instruction sequence (.init.text +0x35c .. +0x384) from the raw encodings and
	 * CONFIRMED all three of W18's rd/sel/bit/polarity triples:
	 *
	 *   +0x35c/+0x364   mfc0/mtc0 (rd=0, sel=1)   ori  0x8      SET   bit 3
	 *   +0x368/+0x378   mfc0/mtc0 (rd=1, sel=2)   and  0xFFFEFFFF  CLEAR bit 16
	 *   +0x37c/+0x384   mfc0/mtc0 (rd=1, sel=7)   ori  0x800    SET   bit 11
	 *
	 * ⭐ WHY THIS IS SAFE TO DO IN ONE GO, despite being MT thread/VPE control registers: all three
	 *    are IDEMPOTENT SINGLE-BIT read-modify-writes on THREE DISJOINT registers, each preserving
	 *    every other bit (W22 §2.4 — the only logic opcodes in the span are ori/lui/and, so nothing
	 *    is toggled and no bitfield is inserted). They therefore COMMUTE, and no intermediate state
	 *    can hold a half-written multi-bit field. W22 §6.2's verdict is "any order, every
	 *    intermediate state individually harmless".
	 *
	 * ⭐ USING THE KERNEL'S ACCESSORS ELIMINATES THE TWO REAL RISK CLASSES W22 §6.1 IDENTIFIES:
	 *    · a WRONG SELECT is impossible here — read_c0_mvpcontrol/vpeconf0/vpeopt hard-code
	 *      ($0,1)/($1,2)/($1,7). Hand-written asm could have hit (0,sel0) = `Index`, corrupting the
	 *      next TLB write.
	 *    · the CLEAR's MASK is generated by the compiler. Written by hand as `andi $2,$2,0xfffe` it
	 *      would look right and be catastrophic: `andi` ZERO-EXTENDS, so the mask becomes
	 *      0x0000FFFE, wiping bits 31:16 AND clearing bit 0 = VPECONF0_VPA — deactivating the very
	 *      VPE executing the instruction. `& ~(1u << 16)` cannot express that.
	 *
	 * ⛔ NO `ehb`, NO `sync`, NO `nop` — and that is FAITHFUL, not an oversight. W22 §3.1 proves by
	 *    opcode scan over all 29 executable sections (4840 bytes, mutation-tested instrument) that
	 *    mod_sfp_i2c.ko contains ZERO ehb/sync/ssnop anywhere. Adding a barrier is a
	 *    BENCH_DEVIATION away from 7.5.1. Do not add one silently.
	 *
	 * ⚠ ORDER IS THE ORACLE'S: (0,1) then (1,2) then (1,7). W22 §6.2 says any order is safe, but
	 *   there is no reason to differ from the binary.
	 *
	 * ⚠⚠ THESE MAY BE ARCHITECTURAL NO-OPS, AND THAT IS THE POINT OF THIS NOTE. The sequence never
	 *   sets MVPCONTROL_VPC, and per the ASE several VPE-level configuration fields are writable
	 *   ONLY in VPE-Configuration state. So bit 3 of MVPControl and bit 16 of VPEConf0 may write
	 *   nothing at all on this silicon (W22 residual #4). ⇒ **"no observable effect" is NEVER
	 *   evidence that a bit or a select is right here** — a wrong bit in a VPC-gated field writes
	 *   nothing and leaves no trace. Correctness rests on the ENCODING, which is why this comment
	 *   carries the addresses. And it is why "VPE1 starts anyway" could never have revealed the
	 *   sequence's purpose: total ineffectiveness predicts exactly the same observation as correct
	 *   operation.
	 * ⛔ DO NOT WRAP THESE IN A VPC BRACKET to "make them work". That is a deviation from 7.5.1 AND
	 *   it performs the single most dangerous operation in the whole sequence (entering
	 *   configuration state) on a live multithreaded kernel, with nothing in this module to leave it.
	 *
	 * ⚠ NOTHING EVER UNDOES THESE BITS. W22 §4.4 opcode-scanned the whole module: exactly six COP0
	 *   instructions exist and all six are the ones above; cleanup_module performs none. So `rmmod`
	 *   leaves them as init left them and they persist until reset — asymmetric teardown, faithfully.
	 *
	 * ⚠ Bit 3 of MVPControl is the one Linux itself never names — our kernel's mipsmtregs.h defines
	 *   only EVP(0), VPC(1), STLB(2) — and bit 16 of VPEConf0 is neither VPA(0), MVP(1) nor XTC(21+).
	 *   The ASE names for what they DO (cache-partitioning enable; unknown) are reference reading,
	 *   not measurement, so the code below is written against the BIT NUMBERS.
	 */
vpe_start:
	write_c0_mvpcontrol(read_c0_mvpcontrol() | (1u << 3));
	write_c0_vpeconf0(read_c0_vpeconf0() & ~(1u << 16));
	write_c0_vpeopt(read_c0_vpeopt() | (1u << 11));

	load_addr = vpe1_get_load_addr(0);
	if (vpe1_sw_start((void *)load_addr, 0, 0))       /* NONZERO == failure */
		pr_err("[%s] vpe start failed!\n", SFP_I2C_NAME);

	return 0;
}

static void __exit sfp_i2c_exit(void)
{
	unsigned int i;

	vpe1_sw_stop(0);
	ltq_sysctl_deactivate(SFP_I2C_SYSCTL_MODULE, SFP_I2C_SYSCTL_MASK);

	for (i = 0; i < SFP_I2C_INSTANCES; i++)
		device_destroy(sfp_i2c_class, MKDEV(MAJOR(i2c_devt), i));

	class_destroy(sfp_i2c_class);
	cdev_del(&i2c_cdev);
	unregister_chrdev_region(i2c_devt, SFP_I2C_INSTANCES);

	/* Stock frees these two by reading their numbers back out of the shared region. */
	gpio_free(i2c_slave_dev->gpio_scl);
	gpio_free(i2c_slave_dev->gpio_sda);
	/* ⚠ GPIO 34 IS NOT FREED. Stock leaks it on every rmmod because its number was never stored
	 * anywhere cleanup can see. Reproduced deliberately — do not "fix" it without recording the
	 * divergence, because a freed-here/leaked-in-stock asymmetry changes what a reload finds. */

	/* W36, 2026-08-20: the oracle's `.exit.text+0xa0` clears the region pointer, and this ONE
	 * missing store was the entire −4 B exit-size delta. Everything else in exit was already
	 * faithful. Note it must come AFTER the two gpio_free calls above, which read their pin
	 * numbers back out of the region. */
	i2c_slave_dev = NULL;
}

module_init(sfp_i2c_init);
module_exit(sfp_i2c_exit);

MODULE_DESCRIPTION("Lantiq FALC ON SFP EEPROM emulation (I2C slave)");
MODULE_AUTHOR("Pedro Teixeira <pedroteixeira@metric4.io>");
MODULE_LICENSE("Dual BSD/GPL");   /* the oracle's .modinfo says exactly `license=Dual BSD/GPL` */
MODULE_VERSION("2.2.1");
MODULE_FIRMWARE(SFP_I2C_FW_NAME);
