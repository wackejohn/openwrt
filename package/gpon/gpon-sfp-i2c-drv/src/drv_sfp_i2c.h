/*
 * drv_sfp_i2c.h — SFP EEPROM emulation (mod_sfp_i2c) for the Lantiq/Intel FALC ON GPON SFP.
 *
 * PORTED FROM THE 7.5.1 BINARY ORACLE. There is no public source for this module; every offset,
 * width, constant and return code below was decoded from `mod_sfp_i2c.ko` (module version string
 * 2.2.1, NOT 7.5.1) and is recorded in:
 *     port_scoping/SFP_I2C_DISPATCH_ORACLE_SPEC_2026-08-17.md   (dispatcher, table, fops, init/exit)
 *     port_scoping/a4_specs/W10_SFP_I2C_LEAVES.md               (9 leaf handlers)
 *     port_scoping/a4_specs/W11_SFP_I2C_WRITE_PROTECT.md        (4 write-protect handlers)
 *     port_scoping/a4_specs/W12_SFP_I2C_ACCESSORS.md            (4 accessors)
 *     port_scoping/a4_specs/W13_SFP_I2C_BIG_BODIES.md           (rd_get, wr_get, write_next_byte)
 *     port_scoping/SFP_I2C_PORT_BRIEFING_2026-08-19.md          (adjudications, traps, deviations)
 *
 * ⚠ THIS MODULE IS INDEPENDENT OF mod_onu AND mod_optic. It imports ZERO `onu_*`/`optic_*` symbols,
 *   and — measured — it does NOT share their error-code conventions. See SFP_I2C_ERR_* below.
 * ⚠ THE MODULE TAKES NO LOCK ANYWHERE. Its `unlocked_ioctl` is literally unlocked: the oracle has no
 *   spin_lock/mutex/down/up import at all. Races over the shared region (between the two minors, or
 *   between a Linux-side ioctl and VPE1) exist in stock and are NOT ours to fix. Do not add a lock.
 */

#ifndef _DRV_SFP_I2C_H
#define _DRV_SFP_I2C_H

#include <linux/types.h>
#include <linux/stddef.h>      /* offsetof() — not guaranteed by linux/types.h */
#include <linux/build_bug.h>   /* static_assert() */

/* ------------------------------------------------------------------------------------------------
 * THE SHARED VPE1 REGION
 *
 * ⚠⚠ `SFP_I2C_SLAVE_BASE` IS A HARD-CODED KSEG0 ADDRESS WITH NO RELOCATION — the oracle materialises
 *    it with `lui 0x9f20` / `addiu 0x200` in init_module and stores it in a global pointer. It is
 *    already-mapped memory, NOT an ioremap target: 0x9F200200 is KSEG0 (cached), i.e. physical
 *    0x1F200200, a fixed shared window between VPE0 (Linux) and VPE1 (the I2C-slave firmware).
 * ⚠⚠ OPEN PLATFORM RISK, carried deliberately and NOT a coding question: the oracle spec itself says
 *    to "verify this address is still correct/mappable on the target mainline 6.12 kernel's memory map
 *    before porting verbatim." If 6.12 hands this window to the page allocator instead of reserving
 *    it, init's `memset(region, 0, 0x7AC)` corrupts whatever was placed there. Tracked separately.
 * ---------------------------------------------------------------------------------------------- */
#define SFP_I2C_SLAVE_BASE      0x9F200200u
#define SFP_I2C_REGION_SIZE     0x7ACu          /* 1964 B — memset to 0 as init's FIRST real act */
#define SFP_I2C_INSTANCES       2               /* two minors, "sfp_eeprom0" and "sfp_eeprom1" */
#define SFP_I2C_INSTANCE_STRIDE 0x3D0u          /* 976 B */

/* Emulated-EEPROM geometry. `data[]` is 640 bytes = the A0 page (256) + the A2 page (256) + 128 more
 * reachable through the 0x70/0x71/0x72 page-select window. `wp[]` covers only the FIRST 256. */
#define SFP_I2C_DATA_SIZE       640u
#define SFP_I2C_WP_SIZE         256u
#define SFP_I2C_FLAG_BYTES      32u             /* 32 B == a 256-bit bitmap, one bit per data byte */
#define SFP_I2C_FLAG_BITS       256u

/*
 * ⚠ TRAP: `data[]` STARTS AT INSTANCE +0x001, NOT +0x000 — +0x000 is the byte cursor.
 *   `((u8 *)inst)[offset]` is therefore off by one and clobbers the cursor at offset 0. The decisive
 *   evidence is the fops handing the kernel helpers `dev + 1`:
 *       simple_read_from_buffer (..., dev + 1, 0x280)   /  simple_write_to_buffer (dev + 1, 0x280, ...)
 *   ⚠ An earlier spec placed `data[]` at +0x000 and left 0x280..0x380 (257 bytes) "UNACCOUNTED FOR";
 *     that reading is SUPERSEDED — the layout below closes the whole 0x7AC region with zero
 *     unexplained bytes, which the earlier one could not.
 */
struct sfp_i2c_instance {
	u8  cursor;                             /* +0x000 the byte cursor: +1 per byte, WRAPS at 256 */
	u8  data[SFP_I2C_DATA_SIZE];            /* +0x001 .. +0x280 emulated EEPROM contents */
	u8  wp[SFP_I2C_WP_SIZE];                /* +0x281 .. +0x380 write protect, see the note below */
	u8  wr_flags[SFP_I2C_FLAG_BYTES];       /* +0x381 .. +0x3A0 "written" bitmap; poll() scans these */
	u8  rd_flags[SFP_I2C_FLAG_BYTES];       /* +0x3A1 .. +0x3C0 "read" bitmap */
	u8  state;                              /* +0x3C1 — see the ⚠ below: NOT a gate, a DEAD LOAD */
	/* 🔴 CORRECTED 2026-08-19 (W14). This field was documented as "MUST be 0x53 or the dispatcher
	 *    rejects (-5)". THAT WAS WRONG, and acting on it would have been severe: the 0x53 test in
	 *    sfp_i2c_eeprom_ioctl is on **_IOC_TYPE(cmd)**, not on this byte. The oracle really does
	 *    `lbu $4,0x3c1($3)` at +0x24 — and then KILLS $4 at +0x2c with `ext $4,$5,0x8,0x8`
	 *    (0x7ca43a00, rt=$4) before the `bne` at +0x60 ever runs. It is a dead load: GCC emitted it
	 *    and the value never reaches a branch. W10:86, W11:93, W12:70 and W13:91 had all already
	 *    recorded the load as dead; the briefing turned it into a requirement anyway.
	 *    ⇒ Reproduce the field, never branch on it. Had the old note been implemented together with
	 *    its companion "do NOT pre-seed state in init", ALL FOURTEEN ioctls would have returned -5
	 *    forever, and the module would have looked correctly built and been entirely inert. */
	u8  i2c_addr;                           /* +0x3C2 this instance's I2C slave address */
	/* +0x3C3 set by the FIRMWARE; cleared by wr_get success (and NOT on its failure path).
	 * ⚠ W38 B2: the per-iteration reload of this byte matches the oracle, but is not GUARANTEED by
	 * our C — `sfp_i2c_open` casts away `volatile` when it stores the region pointer into
	 * `private_data`. Correct in this build; a compiler change could widen the race window. Noted
	 * deliberately without acting: adding a volatile round-trip here would diverge from the oracle's
	 * emitted code for a race that nothing on this hardware can currently lose. */
	u8  write_pending;
	u32 password;                           /* +0x3C4 the host-entered unlock password */
	/* +0x3C8: 4 bytes that NO function in EITHER module reads or writes — measured on both sides,
	 * not assumed. ⇒ BOUNDED, not open work: nothing in the delivery can say what it is, because
	 * only the VPE1 blob could touch it, and we ship that blob byte-identical so its behaviour is
	 * reproduced whatever the bytes mean. Do not file this as a decode task. */
	u8  unknown_3c8[4];
	u32 unlock_level;                       /* +0x3CC access level; see the 32-bit trap below */
};

/*
 * ⚠ TRAP: `wp[]` IS ONE WHOLE BYTE PER DATA BYTE, BIT-GRANULAR WITHIN IT — a set bit PROTECTS the
 *   matching data bit, so 0xFF suppresses the byte entirely. It is NOT a bitmap. `wr_flags`/`rd_flags`
 *   four displacements away ARE bitmaps (1 bit per index, LSB-first). Both conventions live in this
 *   one struct; confusing them is silent.
 * ⚠ `wp[]` is consulted ONLY by the byte-level write path, which runs in the VPE1 firmware — see the
 *   UNREACHABLE note in the .c. So `wp[]` is a CONFIGURATION SURFACE for the firmware: it protects
 *   HOST I2C writes, not driver-side ioctl writes. `i2c_eeprom_set`/`_get`/`_masked_set` bypass it by
 *   design; do not "fix" that.
 */

/* ⚠ TRAP: `processing_enable` and `unlock_level` MUST stay 32-bit fields.
 *   The oracle writes +0x7A8 with a full word even though the value is masked to 8 bits, and reads
 *   +0x3CC with `lw`. Narrow either to u8 and, on BIG-ENDIAN MIPS, GCC's `sb`/`lbu` lands on the
 *   MOST significant byte: the doorbell would be written at 0x7A8 instead of 0x7AB, and the unlock
 *   level would always read 0 — which makes every paged read return 0xAA. */
struct sfp_i2c_region {
	struct sfp_i2c_instance inst[SFP_I2C_INSTANCES];
	u32 gpio_sda;                           /* +0x7A0 = 39 */
	u32 gpio_scl;                           /* +0x7A4 = 40 */
	u32 processing_enable;                  /* +0x7A8 write-only doorbell to VPE1 */
};

/* Layout is load-bearing: it is an ABI with a coprocessor running a blob we ship byte-identical.
 * Assert it so drift fails the BUILD instead of the EEPROM. */
static_assert(offsetof(struct sfp_i2c_instance, cursor)      == 0x000, "cursor moved");
static_assert(offsetof(struct sfp_i2c_instance, data)        == 0x001, "data must start at +1");
static_assert(offsetof(struct sfp_i2c_instance, wp)          == 0x281, "wp moved");
static_assert(offsetof(struct sfp_i2c_instance, wr_flags)    == 0x381, "wr_flags moved");
static_assert(offsetof(struct sfp_i2c_instance, rd_flags)    == 0x3A1, "rd_flags moved");
static_assert(offsetof(struct sfp_i2c_instance, state)       == 0x3C1, "state moved");
static_assert(offsetof(struct sfp_i2c_instance, i2c_addr)    == 0x3C2, "i2c_addr moved");
static_assert(offsetof(struct sfp_i2c_instance, write_pending) == 0x3C3, "write_pending moved");
static_assert(offsetof(struct sfp_i2c_instance, password)    == 0x3C4, "password moved");
static_assert(offsetof(struct sfp_i2c_instance, unlock_level) == 0x3CC, "unlock_level moved");
static_assert(sizeof(struct sfp_i2c_instance) == SFP_I2C_INSTANCE_STRIDE, "instance stride != 0x3D0");
static_assert(offsetof(struct sfp_i2c_region, gpio_sda)          == 0x7A0, "gpio_sda moved");
static_assert(offsetof(struct sfp_i2c_region, gpio_scl)          == 0x7A4, "gpio_scl moved");
static_assert(offsetof(struct sfp_i2c_region, processing_enable) == 0x7A8, "doorbell moved");
static_assert(sizeof(struct sfp_i2c_region) == SFP_I2C_REGION_SIZE, "region != 0x7AC");
static_assert(sizeof(u32) == 4, "u32 assumption");

/* ------------------------------------------------------------------------------------------------
 * GPIOs. SDA/SCL numbers are also published into the region so cleanup_module can find them.
 * ⚠ GPIO 34's number is deliberately NOT stored there — which is exactly why stock never frees it.
 * ---------------------------------------------------------------------------------------------- */
#define SFP_I2C_GPIO_SDA        39
#define SFP_I2C_GPIO_SCL        40
/* ⚠ "driven LOW on unlock, HIGH on failure" DESCRIBES CODE THAT CANNOT RUN (W38, 2026-08-20).
 * `i2c_eeprom_write_next_byte` is the sole consumer of `__gpio_set_value` — 2 relocations, both its
 * own — and that function is unreachable in the shipped .ko (confirmed by a census of all 256
 * relocations, closed in both the data and computed-`jalr` directions). ⇒ **GPIO 34 is never driven
 * after init in stock.** init requests it, sets it output-high once, and nothing touches it again.
 * Kept as documentation of the dead path's intent, not of live behaviour. */
#define SFP_I2C_GPIO_UNLOCK     34

/* Platform clock/reset gate, symmetric between init and cleanup. */
#define SFP_I2C_SYSCTL_MODULE   0
#define SFP_I2C_SYSCTL_MASK     0x02000000u     /* bit 25 */

#define SFP_I2C_FW_NAME         "sfp_i2c_vpe.bin"
/* ⚠ THE BARE NAME IS CORRECT AND LOAD-BEARING. Unlike mod_onu — which prepends a chip-variant
 *   directory and requests "a2x/phy11g.bin", "a2x/tse0.bin" … — this module requests the plain
 *   filename, so the blob belongs at /lib/firmware/sfp_i2c_vpe.bin. Filing it under a2x/ means the
 *   VPE runs nothing, and the failure is SILENT: nothing here reads back what the coprocessor runs. */

#define SFP_I2C_FW_FIXUP_MAGIC  0xC0DAFEEDu
/* The blob may carry a base-relocation table introduced by this magic word. Finding NOTHING is the
 * NORMAL outcome for the shipped image — stock logs that at KERN_INFO, not as an error. */

/* ------------------------------------------------------------------------------------------------
 * THE ioctl ABI
 *
 * `nr` = cmd & 0xff, valid 0..13. `size` = a 13-bit field at bit 16, extracted by
 * `ext $2,$5,0x10,0xd`, compared against 672 = the size of the global staging buffer, so the test is
 * "does the claimed payload fit in io_buf". A size >= 0x2000 is simply unencodable; 672..8191 prints
 * and returns -22.
 *
 * 🔴🔴 THIS BLOCK CARRIED TWO REFUTED CLAIMS UNTIL 2026-08-20, AND IT CONTRADICTED ITSELF FOUR LINES
 * BELOW. Both are corrected here rather than annotated, per PROCESS 8.
 *
 *  (1) It said the 13-bit width is "one bit NARROWER than Linux's 14-bit _IOC_SIZEBITS", and the
 *      macro below was annotated "13 bits, deliberately not 14". WRONG: MIPS defines
 *      `_IOC_SIZEBITS 13` and `_IOC_DIRBITS 3` in arch/mips/include/uapi/asm/ioctl.h. **13 IS the
 *      architecture's own value** — there is no vendor narrowing here and nothing "deliberate" about
 *      it. The error was treating x86's asm-generic 14 as "Linux's" value.
 *
 *  (2) It said "_IOC_TYPE (bits 15:8) and _IOC_DIR (bits 31:30) are NOT CHECKED ANYWHERE … Verified
 *      by a full-body scan of the dispatcher." Both halves are wrong, and the sentence was
 *      self-refuting: SFP_I2C_IOC_MAGIC is defined four lines down as "the _IOC_TYPE every command
 *      must carry".
 *        · _IOC_TYPE **IS** checked: `ext $4,$5,0x8,0x8` at sfp_i2c_eeprom_ioctl+0x2c, `bne` at
 *          +0x60, returning -5. (The `lbu` of instance+0x3C1 at +0x24 is a DEAD LOAD — $4 is
 *          overwritten at +0x2c before any branch — which is the separate, genuinely refuted
 *          "state byte gate".)
 *        · _IOC_DIR is a **3-bit field at 31:29**, not 2 bits at 31:30. Row 8's 0x20000000 is
 *          _IOC_NONE (=1) shifted left by 29, which proves the position, and table_check reads the
 *          dir bits with `srl $4,$3,0x1d` (>>29).
 *      ⇒ This is the exact misreading that SFP_I2C_PORT_BRIEFING §4 was rewritten to kill; it
 *        survived here for a day because nothing cross-checks a header comment against a spec.
 * ---------------------------------------------------------------------------------------------- */
#define SFP_I2C_IOC_NR(cmd)     ((cmd) & 0xffu)
#define SFP_I2C_IOC_SIZE(cmd)   (((cmd) >> 16) & 0x1fffu)   /* 13 bits — MIPS's own _IOC_SIZEBITS */
#define SFP_I2C_IO_BUF_SIZE     672u                        /* == 0x2A0, the size threshold */
#define SFP_I2C_IOC_MAGIC       0x53u   /* 'S' — the _IOC_TYPE every command must carry */
#define SFP_I2C_IOC_TYPE(cmd)   (((cmd) >> 8) & 0xffu)
/* ⚠ RENAMED from SFP_I2C_STATE_MAGIC 2026-08-19. Same constant, completely different meaning: 0x53
 *    is ASCII 'S', the ioctl TYPE byte, and it is compared against the COMMAND — never against
 *    instance->state. The old name encoded the misreading described at `state` above, so it is gone
 *    rather than aliased; an alias would have let the wrong reading survive a grep. */

/*
 * FIVE DISTINCT RETURN CONVENTIONS IN ONE MODULE. Measured, and they must not be conflated — the
 * oracle spec calls this out explicitly because they are easy to "tidy" into one another.
 */
#define SFP_I2C_ERR_BUFSIZE     (-0x16)  /* -22 EINVAL — dispatcher: claimed size >= 672 */
/* ⚠ "bad state byte" USED TO BE LISTED HERE AND IS REFUTED (W35 D13, corrected 2026-08-20) — that
 * was the `instance+0x3C1 == 0x53` gate, which does not exist: the `lbu` at
 * sfp_i2c_eeprom_ioctl+0x24 is a DEAD LOAD, overwritten at +0x2c before any branch. The three real
 * producers of -5 are a wrong _IOC_TYPE, nr >= 14, and a row whose id != nr. */
#define SFP_I2C_ERR_DISPATCH    (-5)     /* dispatcher: wrong _IOC_TYPE, nr >= 14, or id != nr */
#define SFP_I2C_ERR_RANGE       (-3)     /* a HANDLER's own payload-range violation */
#define SFP_I2C_ERR_BADVALUE    (-1)     /* only drv_sfp_i2c_a0_eeprom_wp_set's bad-value case */
#define SFP_I2C_ERR_NODEV       (-0x13)  /* -19 ENODEV — open(): bad minor, or region not set up */
/* ⚠ A HANDLER'S RETURN IS A PAYLOAD, NOT THE SYSCALL RESULT. The dispatcher stores it into the
 *   userland descriptor and ioctl() itself returns 0. The syscall can only ever return
 *   0, SFP_I2C_ERR_DISPATCH or SFP_I2C_ERR_BUFSIZE. So -3 and -1 are values userland READS, and
 *   changing them changes the wire ABI with the stock userland we run. */

/* The 4-byte request header shared by the block handlers.
 * ⚠ There is not ONE halfword access in the entire oracle module: every multi-byte field is
 *   byte-assembled MSB-first. Both fields below are therefore big-endian byte pairs, and payload
 *   byte [0] is the COUNT's most significant byte. */
struct sfp_i2c_block_hdr {
	u8 count_hi, count_lo;                  /* buf[0:2] — number of bytes to transfer */
	u8 start_hi, start_lo;                  /* buf[2:4] — first index */
};
static_assert(sizeof(struct sfp_i2c_block_hdr) == 4, "block header must be 4 bytes");

#define SFP_I2C_BE16(hi, lo)    ((u16)(((u16)(hi) << 8) | (u16)(lo)))

/* One row of the dispatch table. The oracle's rows are 16 bytes: flags|id, size_in, size_out,
 * handler. `id` MUST equal the row index — asserted at init by sfp_i2c_ioctl_table_check() and
 * re-checked per call by the dispatcher as defence in depth. */
#define SFP_I2C_F_HAS_IN        0x80000000u     /* bit31 ⇒ size_in must be nonzero */
#define SFP_I2C_F_HAS_OUT       0x40000000u     /* bit30 ⇒ size_out must be nonzero */

struct sfp_i2c_instance;

/*
 * ⚠ THE HANDLER SIGNATURE IS UNIFORMLY 3-ARG HERE, AND THAT IS AN IMPLEMENTATION CHOICE, NOT A
 *   MEASUREMENT. The oracle's handlers are genuinely mixed arity: the block getters
 *   (`i2c_eeprom_get`, `_wp_mask_get`, `_rd_get`, `_wr_get`) take (instance, in, out) while the rest
 *   take (instance, buf). The dispatcher supplies `io_buf` for BOTH pointer arguments — proven from
 *   its delay slots `move $5,$17` / `move $6,$17` — so the getters' `in` and `out` are THE SAME
 *   BUFFER and their replies echo the request header purely by aliasing.
 *   Calling a 2-arg function through a 3-arg pointer happens to work under o32, but it is undefined
 *   in C, so every handler below is declared with all three and ignores what it does not use. The
 *   aliasing is preserved because the dispatcher still passes one buffer twice.
 */
/*
 * The 12-byte userland CONTROL BLOCK that `arg` points at — the last unknown in this module, decoded
 * 2026-08-19 (W14_SFP_I2C_EEPROM_IOCTL_CTRL_BLOCK.md). The oracle keeps it at sp+0x10 and copies it
 * both ways with a length that is the literal 0xc at all three sites (+0x8c, +0xac, +0x214), so the
 * block size is HARDCODED 12 and is NOT taken from the command word.
 *
 * ⚠ _IOC_SIZE(cmd) is a red herring for this struct: it is bound-checked against 672 at +0x04 and
 *   then NEVER USED AGAIN. It describes the PAYLOAD, not the control block. Proven by the table:
 *   all 14 word0 values decode as _IOC(dir,'S',nr,max(size_in,size_out)), 14/14.
 */
struct sfp_i2c_ioctl_ctrl {
	u32 rc;         /* +0x0 OUT ONLY  — the handler's own status. The oracle has ZERO loads from
	                 *   here, so whatever userland passes in is ignored; it is written at +0x178 /
	                 *   +0x19c / +0x1ac and zeroed at +0x28 for the paths that never reach a
	                 *   handler.  ⚠ This is a PAYLOAD field, not the syscall result — the -3/-1
	                 *   handler codes surface HERE and never as an errno. */
	u32 len;        /* +0x4 IN/OUT, UNSIGNED — in: userland's payload length, which CAPS the
	                 *   copy-in when it is unsigned-less-than size_in (`sltu $4,$6,$2` at +0xe0).
	                 *   out: size_out, or 0 when the verb has no out payload (+0x1f8 / +0x1fc). */
	u32 pdata;      /* +0x8 IN ONLY — the userland payload pointer, read at +0xc8 (copy-in source)
	                 *   and +0x1bc (copy-out destination). The oracle never writes it back. */
};

struct sfp_i2c_entry {
	u32 flags_id;                           /* SFP_I2C_F_* | id, and id == this row's index */
	u32 size_in;
	u32 size_out;
	int (*handler)(struct sfp_i2c_instance *inst, u8 *in, u8 *out);
};

#define SFP_I2C_TABLE_ENTRIES   14

#endif /* _DRV_SFP_I2C_H */
