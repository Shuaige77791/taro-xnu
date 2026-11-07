/*
 * hakios.adreno7.c -- the GPU of the OPPO PGP110 (taro/"Cape"), an Adreno 730 v3, woken step by
 * step up to the point where a register read proves it (M2: power the CX half, enable the GMU clock,
 * and watch the GMU always-on counter increment).
 *
 * TARGET: Adreno 730 / SM8475 / silicon "Cape", board record PGP110.
 *   getprop on a retail unit may answer PLK110, but the hardware in hand is PGP110 (SM8475,
 *   Adreno730v3, DT compatible "qcom,adreno-gpu-gen7-4-0" / "qcom,kgsl-3d0", chipid 0x07030002).
 *   Treat PLK110 as a build/asset name, not as a different GPU; all hardware facts below are the
 *   PGP110/SM8475 ones.
 *
 * DERIVATION: this file takes the *structure* of drivers/gpu/hakios.adreno.c (the 22-step bring-up,
 *   the generic bus/register access helpers, the SMMU page-table builder, the HakiosGPU 14-function
 *   contract, the step dispatcher) and replaces the a660 hardware layer with a730 / gen7 values
 *   taken from gpu-a730-port-plan.md (and its companions gpu-a730-hardware.md and
 *   docs/OVALTINE-GMU-SEQUENCE.md). Only the hardware layer is different; the generic machinery is
 *   shared with the a660 backend and is not duplicated here -- this scaffold only fixes the a730
 *   constants and the 14 public entry points into recognisable stubs.
 *
 * STATUS: M2. The a730 hardware windows and constants are fixed (section 1) and the first three of
 *   the 22 bring-up steps -- step_gpucc, step_cx_power, step_clocks -- are implemented far enough to
 *   *verify power and clocks from the kernel*: the CX GDSC is switched on, the GMU's clock and the
 *   GPU block's register-bus clock are enabled, and the GMU always-on counter (0x3D7E220) is polled
 *   twice, a delay apart, to prove it increments -- that increment is the M2 pass criterion
 *   (plan §6 Step 1 / R1). A single diagnostic line records the GDSC state, the two clock-enable
 *   register values, both counter samples and PASS/FAIL. Everything past step_clocks (GMU firmware,
 *   HFI, SMMU, ZAP, PM4) is M3+ and stays a stub with // TODO(a730). The register/offset tables the
 *   later steps need are still skeletons: their values are not filled in until they are measured.
 *   Nothing here is built into a kernel and no device is touched by this file alone.
 */
#ifndef HAKIOS_ADRENO7_C
#define HAKIOS_ADRENO7_C

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* The register access layer below is the same one hakios.adreno.c uses (a plain load/store of a
 * general register, so the hypervisor's imitation of the SMMU works with it); these are the XNU
 * declarations that make ml_io_map(), delay_for_interval() and the loader's log available here. */
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <sys/systm.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void loader_log_putc(char c);

/* =====================================================================================================
 * 0. Register access, mapped on first use -- mirroring hakios.adreno.c (its lines 123-273).
 *
 * This file is its own compilation unit and cannot see the `static` helpers of hakios.adreno.c, so
 * the same conventions are spelled out here under a730_ names. The style is copied exactly: a step
 * says what it is about to touch before it touches it and what it found after, reads come before
 * writes, and every line goes to the loader's log (loader_log_putc) as well as the kernel's printf.
 * ===================================================================================================== */

static int a730_say(const char *format, ...) __printflike(1, 2);

static int
a730_say(const char *format, ...)
{
	char line[400];
	va_list list;

	va_start(list, format);
	vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	for (const char *c = line; *c != 0; c++) {
		loader_log_putc(*c);
	}
	return printf("%s", line);
}
#define printf a730_say

static void
a730_sleep_us(uint32_t us)
{
	delay_for_interval(us, NSEC_PER_USEC);
}

static void
a730_sleep_ms(uint32_t ms)
{
	delay_for_interval(ms, NSEC_PER_MSEC);
}

/* One access is one plain load or store of a general register (see hakios.adreno.c:153-184). */
static uint32_t __attribute__((noinline))
a730_rd(vm_offset_t address)
{
	uint32_t value;

	__asm__ volatile ("ldr %w0, [%1]" : "=r" (value) : "r" (address) : "memory");
	return value;
}

static void __attribute__((noinline))
a730_wr(vm_offset_t address, uint32_t value)
{
	__asm__ volatile ("str %w0, [%1]" : : "r" (value), "r" (address) : "memory");
}

/* A stretch of registers; mapped when a step first needs it (mirrors struct block, hakios.adreno.c:186). */
struct a730_block {
	const char *name;
	uint32_t phys, size;
	vm_offset_t base;
};

static void
a730_need(struct a730_block *b)
{
	if (b->base == 0) {
		b->base = ml_io_map(b->phys, b->size);
	}
}

static uint32_t
a730_get(struct a730_block *b, const char *name, uint32_t offset)
{
	uint32_t value;

	a730_need(b);
	value = a730_rd(b->base + offset);
	printf("adreno7: %s %s (%#x) = %#x\n", b->name, name, b->phys + offset, value);
	return value;
}

static void
a730_put(struct a730_block *b, const char *name, uint32_t offset, uint32_t value)
{
	a730_need(b);
	printf("adreno7: about to write %s %s at %#x: %#x\n", b->name, name, b->phys + offset, value);
	a730_wr(b->base + offset, value);
}

/* Set bits of a register unless they are set. Returns what the register holds afterwards. */
static uint32_t
a730_set(struct a730_block *b, const char *name, uint32_t offset, uint32_t bits)
{
	uint32_t was = a730_get(b, name, offset);

	if ((was & bits) == bits) {
		return was;
	}
	a730_put(b, name, offset, was | bits);
	return a730_get(b, name, offset);
}


/* =====================================================================================================
 * 1. a730 / gen7 hardware windows
 *
 * Each constant carries its provenance. "DT" is the authoritative device tree
 * (ovaltine.dts, cited by line in gpu-a730-port-plan.md / gpu-a730-hardware.md). Where DT and a
 * measured value disagree the measured/effective value wins and the discrepancy is noted.
 * ===================================================================================================== */

/* GPU core (kgsl_3d0_reg_memory). DT ovaltine.dts:19905, reg-name "kgsl_3d0_reg_memory".
 * plan §1.2 window 0. Same base/size as the a660 (unchanged from hakios.adreno.c:2266). */
#define A730_GPU_BASE                   0x3D00000u
#define A730_GPU_SIZE                   0x40000u

/* GMU core, EFFECTIVE CM3 block. Raw DT "gmu" is 0x3D68000 + 0x37000 (ovaltine.dts:20154);
 * CM3 registers start at +0x2000, so the effective window is 0x3D6A000 + 0x34000 and ends at
 * 0x3D9DFFF, just below cx_misc. plan §1.2 "five windows"; measured in gpu-mg0.md:202-227
 * (reads of 0x3D7C070 abort, 0x3D7E070 answer). DT base is vendor-numbered +0x2000 -- do not use
 * 0x3D68000 for the CM3 block. */
#define A730_GMU_BASE                   0x3D6A000u
#define A730_GMU_SIZE                   0x34000u
#define A730_GMU_DT_RAW_BASE            0x3D68000u   /* DT says this; measured correction above */

/* RSCC (RSC/PDC power sequencer for the GPU rail). DT "rscc" is a window of the *GPU* node, not the
 * GMU node: ovaltine.dts:19905, plan §1.2 window 2 / C08. a660 had this at 0x3de0000; a730 moves it
 * to 0x3D50000 (delta 0x90000). */
#define A730_RSCC_BASE                  0x3D50000u
#define A730_RSCC_SIZE                  0x10000u

/* GPU PDC. DT "gmu_pdc" ovaltine.dts:20154, plan §1.2 / C09. A740 sheng uses 0x0B280000; a730 is
 * +0x10000 = 0x0B290000. */
#define A730_PDC_BASE                   0x0B290000u
#define A730_PDC_SIZE                   0x10000u

/* CX misc block ("cx_misc"). DT ovaltine.dts:19905, plan §1.2 window 4 / C11. Some topaz tables say
 * 0x10000 but the DT says 0x1000; DT is authoritative. Only CX_MISC_TCM_RET_CNTL is needed, so
 * 0x1000 suffices. */
#define A730_CX_MISC_BASE               0x3D9E000u
#define A730_CX_MISC_SIZE               0x1000u

/* GPUCC (qcom,cape-gpucc clock-controller@3d90000). DT ovaltine.dts:854-867, reg 0x3d90000 0xa000.
 * a660 had 0x9000; a730 is 0xA000. */
#define A730_GPUCC_BASE                 0x3D90000u
#define A730_GPUCC_SIZE                 0xA000u

/* GPU SMMU (kgsl-smmu@3da0000, qcom,qsmmu-v500). DT reg base 0x3DA0000 + 0x40000
 * (ovaltine.dts:19609), TCU 0x3DE6000 + 0x20. a660 had size 0x20000; a730 is 0x40000. */
#define A730_SMMU_BASE                  0x3DA0000u
#define A730_SMMU_SIZE                  0x40000u

/* SMMU context banks: DT override says 0x15 = 21 (ovaltine.dts:19614), but the measured IDR1 =
 * 0x40000016 decodes to 22 (gpu-mg0.md:392-396, log 151540). Use 22 (hardware). plan §4.2 / C27. */
#define A730_SMMU_CONTEXTS              22
#define A730_SMMU_CONTEXTS_DT           21          /* DT says this; measured value above */

/* GPU chip id (qcom,chipid). DT ovaltine.dts:19914 -> 0x07030002 ("Adreno730v3"). plan §1.1 / C01.
 * The pinned a6xx_catalog lists only 0x07030001 for a730; do not substitute it. */
#define A730_CHIP_ID                    0x07030002u

/* The 13-entry OPP table (qcom,gpu-pwrlevels). ovaltine.dts:19932-20079; plan §1.5. Frequencies in
 * Hz, level 0 (fastest) .. level 12 (slowest). Initial level qcom,initial-pwrlevel = 0x0b = index 11
 * (285 MHz). No voltage field exists; qcom,level / qcom,cx-level are RPMh ARC levels, not mV. */
#define A730_OPP_COUNT                  13
#define A730_OPP_INITIAL_LEVEL          11          /* DT qcom,initial-pwrlevel = 0x0b */
static const uint32_t a730_opp_hz[A730_OPP_COUNT] = {
	0x35A4E900u,   /*  0: 900 MHz  level 0x1A0 cx 0x1A0 */
	0x33611380u,   /*  1: 862 MHz  level 0x180 cx 0x180 */
	0x3093E9C0u,   /*  2: 815 MHz  level 0x140 cx 0x140 */
	0x2D98F940u,   /*  3: 765 MHz  level 0x100 cx 0x100 */
	0x2A51BD80u,   /*  4: 710 MHz  level 0x0E0 cx 0x100 */
	0x2671EB40u,   /*  5: 645 MHz  level 0x0C0 cx 0x0C0 */
	0x22921900u,   /*  6: 580 MHz  level 0x090 cx 0x0C0 */
	0x1EB246C0u,   /*  7: 515 MHz  level 0x080 cx 0x080 */
	0x1A2A9BC0u,   /*  8: 439 MHz  level 0x060 cx 0x080 */
	0x15B23300u,   /*  9: 364 MHz  level 0x050 cx 0x080 */
	0x134FD900u,   /* 10: 324 MHz  level 0x040 cx 0x040 */
	0x10FCC140u,   /* 11: 285 MHz  level 0x038 cx 0x040  (initial-pwrlevel) */
	0x0D1CEF00u,   /* 12: 220 MHz  level 0x030 cx 0x040 */
};

/* Firmware names. plan §3.7 / §4.1-4.2. NOTE: a730_gmu.bin DOES NOT EXIST -- the correct gen7 GMU
 * blob is gmu_gen70000.bin (57,272 B). SQE is a730_sqe.fw (75,924 B). Zap is a730_zap.mdt (+ .b02
 * segment); the zap no-map carveout is at 0x8B91A000 (0x2000), bootloader-reserved. */
#define A730_FW_GMU                     "gmu_gen70000.bin"
#define A730_FW_SQE                     "a730_sqe.fw"
#define A730_FW_ZAP                     "a730_zap.mdt"
#define A730_FW_ZAP_SEG                 "a730_zap.b02"

/* =====================================================================================================
 * 2. M1 verification registers (plan §6, "Recommended first three steps")
 *
 * These are the registers Step 1-3 read/write to prove the GPU is powered and answering BEFORE any
 * real bring-up is attempted. Provenance: gpu-a730-hardware.md §5.4 (measured values), plan §6.
 * ===================================================================================================== */

/* Step 1: power CX and start the GMU clock, then watch the always-on counter.
 * gpu_cc_cx_gdsc: bit 0 (SW_COLLAPSE) clear = powered. Write 0x22F000, read back 0xF822F000
 * (PWR_ON bit31=1, SW_COLLAPSE bit0=0). DT gdsc@3d99108. plan §6 Step 1 / R1. */
#define A730_GPUCC_CX_GDSC              (A730_GPUCC_BASE + 0x9108u)   /* 0x3D99108 */

/* gpu_cc_cx_gmu_clk: GMU CX clock. Reads 0x2221 when running. plan §6 Step 1. */
#define A730_GPUCC_CX_GMU_CLK           (A730_GPUCC_BASE + 0x913Cu)   /* 0x3D9913C */

/* gpu_cc_ahb_clk: the register bus inside the GPU block. plan §6 Step 1 / R1. */
#define A730_GPUCC_AHB_CLK              (A730_GPUCC_BASE + 0x911Cu)   /* 0x3D9911C */

/* GMU always-on counter (low word). Effective GMU base 0x3D6A000 + dword 0x5088*4 = +0x14220 =
 * 0x3D7E220. Increments ~192,000 counts per 10 ms off the 19.2 MHz XO. plan §6 Step 1. */
#define A730_GMU_ALWAYS_ON_COUNTER_L    (A730_GMU_BASE + 0x14220u)    /* 0x3D7E220 */

/* CM3_SYSRESET: dword 0x5000 -> byte 0x14000 from effective GMU base = 0x3D7E000. Expect 1 (held).
 * Reading 0x3D7C000 (the raw 0x3D68000 base) instead would abort and proves the wrong base.
 * plan §6 Step 2 / R2. */
#define A730_GMU_CM3_SYSRESET           (A730_GMU_BASE + 0x14000u)    /* 0x3D7E000 */

/* RBBM_STATUS: GPU window dword 0x210 -> byte 0x840 = 0x3D00840. Expect a plausible nonzero value.
 * plan §6 Step 2 / R2. */
#define A730_RBBM_STATUS                (A730_GPU_BASE + 0x840u)      /* 0x3D00840 */

/* Step 3: hwinit verification. After the clock-gating pass, RBBM_CLOCK_CNTL (GPU dword 0xAE ->
 * byte 0x2B8) must read 0x8AA8AA82 (the last a730_hwcg entry and the guard). The GM CGC mode for
 * a730 is 0x00020000 (A740 is 0x00020202). plan §6 Step 3 / R5, §3.4 C22. */
#define A730_RBBM_CLOCK_CNTL            (A730_GPU_BASE + 0x2B8u)      /* 0x3D002B8 */
#define A730_RBBM_CLOCK_CNTL_EXPECTED   0x8AA8AA82u
#define A730_GMU_CGC_MODE               0x00020000u

/*
 * TODO(a730): the 25 GPUCC register offsets and the 41 GMU register offsets (gpu-a730-hardware.md
 * §6.1-6.6) belong here too. They are A7XX-shared per plan §3.3. Of them, only the ones the first
 * three steps touch are fixed now (below); the rest are added as each step is implemented.
 */

/* =====================================================================================================
 * 2b. M2 -- step_gpucc, step_cx_power, step_clocks far enough to verify power and clocks
 *
 * The first three of the 22 bring-up steps, in the order and with the reads-before-writes style of
 * hakios.adreno.c:487-687. Their job: make the GPU clock controller answer, switch the CX half on,
 * enable the GMU clock and the GPU's register-bus clock, and then PROVE the GMU is alive by watching
 * its always-on counter increment (plan §6 Step 1 / R1 -- the M2 pass criterion). Each register
 * access below carries the offset's provenance.
 *
 * GPUCC (qcom,cape-gpucc) offsets are block-relative to A730_GPUCC_BASE (0x3D90000); the absolute
 * addresses are the same ones section 2 already fixed. Register meanings are those of the SM8475
 * gpucc driver (drivers/clk/qcom/gpucc-waipio.c; see gpu-a730-vendor-kernel.md §2a) and the A730
 * board power facts (gpu-a730-port-plan.md §3.9 / C37).
 * ===================================================================================================== */

static struct a730_block a730_gpucc = { "gpucc", A730_GPUCC_BASE, A730_GPUCC_SIZE };  /* dt clock-controller@3d90000 */
static struct a730_block a730_gmu   = { "gmu",   A730_GMU_BASE,   A730_GMU_SIZE   };  /* dt qcom,gmu, effective CM3 block */

/* Block-relative offsets (== the absolute addresses in section 2 minus A730_GPUCC_BASE 0x3D90000).
 *   gpu_cc_cx_gdsc   absolute 0x3D99108 -> 0x9108  (gpu-a730-port-plan.md §3.9 C37; gpucc-waipio.c
 *                    GDSC list -- cx_gdsc; the same register the a660 tree calls GPUCC_CX_GDSCR).
 *   gpu_cc_cx_gmu_clk absolute 0x3D9913C -> 0x913C (gpucc-waipio.c:462, gpu_cc_cx_gmu_clk CBCR).
 *   gpu_cc_ahb_clk    absolute 0x3D9911C -> 0x911C (gpucc-waipio.c:395, gpu_cc_ahb_clk CBCR).
 * Provenance for all three: gpu-a730-port-plan.md §6 Step 1 and gpu-a730-vendor-kernel.md §2a. */
#define A730_GPUCC_CX_GDSC_OFF   0x9108u    /* gpu_cc_cx_gdsc: 0x3D99108, bit0 SW_COLLAPSE clear = powered */
#define A730_GPUCC_CX_GMU_OFF    0x913Cu    /* gpu_cc_cx_gmu_clk: 0x3D9913C, reads 0x2221 running */
#define A730_GPUCC_AHB_OFF       0x911Cu    /* gpu_cc_ahb_clk:   0x3D9911C, register bus in the GPU block */

/* GMU always-on counter, block-relative to A730_GMU_BASE (0x3D6A000): dword 0x5088 -> +0x14220 =
 * 0x3D7E220. Off the 19.2 MHz XO it should step ~192,000 counts in 10 ms (plan §6 Step 1, gpu-mg0.md
 * :204-209). If it does not move, the CX half is not powered, the GMU clock is not running, or the
 * effective GMU base is wrong -- do not touch GMU registers past this point. */
#define A730_GMU_AO_COUNTER_OFF  0x14220u   /* 0x3D7E220 */

/* GDSC control bits (drivers/clk/qcom/gdsc.h, as in hakios.adreno.c:482-484). */
#define A730_GDSC_SW_COLLAPSE    (1u << 0)  /* bit 0 clear: the switch is on */
#define A730_GDSC_POWER_ON       (1u << 31) /* bit 31 set: hardware reports the domain powered */

/* The two clock-enable registers are branch clocks: bit0 ENABLE, bit31 "off" (halt status). */
#define A730_CBCR_ENABLE         (1u << 0)
#define A730_CBCR_OFF            (1u << 31)

/* How long to wait for the CX domain to come up, and how long apart to sample the counter. */
#define A730_CX_ON_WAIT_US       50000u     /* 500 x 100 us */
#define A730_COUNTER_GAP_US      10000u     /* 10 ms between the two counter samples */

static bool
a730_cx_is_on(void)
{
	/* GDSC powered when bit 31 is set (the hardware's own report in the control register). */
	return (a730_rd(a730_gpucc.base + A730_GPUCC_CX_GDSC_OFF) & A730_GDSC_POWER_ON) != 0;
}

/*
 * step_gpucc: make the GPU clock controller answer, then read it as the boot loader left it. On the
 * a660 the answer depended on gcc_gpu_cfg_ahb (hakios.adreno.c:489-495); here the first access to
 * the GPU's part of the SoC is the read of its GDSC, which is also the read step_cx_power needs.
 */
static bool
a730_step_gpucc(void)
{
	printf("adreno7: step gpucc: read the GPU's clock controller (0x3d90000): the first access to the GPU's SoC part\n");
	a730_need(&a730_gpucc);
	a730_get(&a730_gpucc, "cx_gdsc", A730_GPUCC_CX_GDSC_OFF);
	return true;
}

/*
 * step_cx_power: switch the CX half of the GPU block on by clearing the collapse bit of gpu_cc_cx_gdsc
 * (0x3D99108), then wait for bit 31 (plan §6 Step 1: write 0x22F000, read back 0xF822F000 as the
 * vendor's gdsc-regulator.c does).
 */
static bool
a730_step_cx_power(uint32_t *gdsc_after)
{
	uint32_t gdscr;

	a730_need(&a730_gpucc);
	printf("adreno7: step cx_power: switch the CX half on (gpu_cc_cx_gdsc 0x3D99108): clear the collapse bit\n");
	gdscr = a730_get(&a730_gpucc, "cx_gdsc", A730_GPUCC_CX_GDSC_OFF);
	if (a730_cx_is_on()) {
		printf("adreno7: step cx_power: CX is on already: going on with it as it is\n");
		*gdsc_after = gdscr;
		return true;
	}
	a730_put(&a730_gpucc, "cx_gdsc", A730_GPUCC_CX_GDSC_OFF, gdscr & ~A730_GDSC_SW_COLLAPSE);
	for (uint32_t spent = 0; spent < A730_CX_ON_WAIT_US && !a730_cx_is_on(); spent += 100) {
		a730_sleep_us(100);
	}
	*gdsc_after = a730_get(&a730_gpucc, "cx_gdsc", A730_GPUCC_CX_GDSC_OFF);
	if (!a730_cx_is_on()) {
		printf("adreno7: step cx_power: CX does not come on (gdsc %#x)\n", *gdsc_after);
		return false;
	}
	printf("adreno7: step cx_power: CX is on (gdsc %#x)\n", *gdsc_after);
	return true;
}

/*
 * step_clocks: enable gpu_cc_cx_gmu_clk (0x3D9913C, the GMU's clock) and gpu_cc_ahb_clk (0x3D9911C,
 * the GPU block's register bus). Reads before writes, and reads the two clock-enable registers back
 * for the diagnostic. Enough for M2: it does not start either GPU PLL (both clocks hang off the
 * always-on XO/GPLL tap) and does not set clock rates -- that is M3+.
 */
static bool
a730_step_clocks(uint32_t *cx_gmu_after, uint32_t *ahb_after)
{
	a730_need(&a730_gpucc);
	printf("adreno7: step clocks: enable the GMU clock (gpu_cc_cx_gmu_clk 0x3D9913C) and the register bus (gpu_cc_ahb_clk 0x3D9911C)\n");
	*cx_gmu_after = a730_set(&a730_gpucc, "cx_gmu_clk", A730_GPUCC_CX_GMU_OFF, A730_CBCR_ENABLE);
	*ahb_after = a730_set(&a730_gpucc, "ahb_clk", A730_GPUCC_AHB_OFF, A730_CBCR_ENABLE);
	return true;
}

/*
 * The M2 pass criterion: poll the GMU always-on counter (0x3D7E220) twice, A730_COUNTER_GAP_US apart,
 * and report whether it incremented (a wrapped 32-bit difference still compares correctly). Returns
 * true only if it moved -- that is the smallest proof the CX half is powered, the GMU clock runs, and
 * the effective GMU base (0x3D6A000) is right.
 */
static bool
a730_gmu_counter_runs(uint32_t *sample1, uint32_t *sample2)
{
	a730_need(&a730_gmu);
	*sample1 = a730_rd(a730_gmu.base + A730_GMU_AO_COUNTER_OFF);
	a730_sleep_us(A730_COUNTER_GAP_US);
	*sample2 = a730_rd(a730_gmu.base + A730_GMU_AO_COUNTER_OFF);
	return *sample2 != *sample1;
}

/*
 * M2, all of it: the first three steps, then the counter probe and the one diagnostic line. Idempotent
 * enough to be the body of hakios_gpu_ready(); returns true when the GMU counter incremented.
 */
static bool
a730_m2_power_and_clocks(void)
{
	uint32_t gdsc_after = 0, cx_gmu_after = 0, ahb_after = 0;
	uint32_t sample1 = 0, sample2 = 0;
	bool counter_ok;

	if (!a730_step_gpucc()) {
		return false;
	}
	if (!a730_step_cx_power(&gdsc_after)) {
		printf("adreno7: M2 DIAG: gdsc_after=%#x cx_gmu_clk=%#x ahb_clk=%#x counter1=%#x counter2=%#x "
		    "counter_incremented=FAIL (CX did not power)\n", gdsc_after, cx_gmu_after, ahb_after, sample1, sample2);
		return false;
	}
	if (!a730_step_clocks(&cx_gmu_after, &ahb_after)) {
		return false;
	}
	counter_ok = a730_gmu_counter_runs(&sample1, &sample2);

	/* THE M2 DIAGNOSTIC LINE: GDSC state after power-on, the two clock-enable register values, the
	 * two counter samples, and PASS/FAIL for "counter incremented" (plan §6 Step 1 / R1). */
	printf("adreno7: M2 DIAG: gdsc_after=%#x cx_gmu_clk=%#x ahb_clk=%#x counter1=%#x counter2=%#x "
	    "counter_incremented=%s\n", gdsc_after, cx_gmu_after, ahb_after, sample1, sample2,
	    counter_ok ? "PASS" : "FAIL");
	return counter_ok;
}

/* =====================================================================================================
 * 3. a730 hwinit table -- SKELETON ONLY
 *
 * The a730 hardware-init / clock-gating table has 53 entries (a6xx_catalog.c:1195-1250), versus 54
 * for a740. 43 entries are byte-identical, 9 values differ, 2 a740-only entries are dropped and 1
 * a730-only entry is added. The values come from gpu-a730-port-plan.md §3.5 (and the a730 catalog
 * entry it cites), NOT from measurement here.
 *
 * TODO(a730): fill in the 53 (register_offset, value) pairs from gpu-a730-port-plan.md §3.5.1 once
 * the a730 catalog entry is re-pinned. 9 of the underlying change items remain UNKNOWN pending
 * measurement: C05 gmem base/range, C06 UBWC bank/swizzle/macrotile, C21 a730 RSC sequencer values,
 * C27 SMMU context count (21 vs 22), C28 SMMU input address width, C30 GPU kernel-buffer IOVA vs
 * GMEM, C33 MX OPP table, C34 GMxC OPP presence, C35 GPU bandwidth/kBps table. Until measured, the
 * "value" fields below stay 0 and must not be programmed blindly.
 * ===================================================================================================== */
#define A730_HWCG_ENTRIES               53

struct a730_hwcg_entry {
	uint32_t offset;   /* byte offset within a730_hwcg's register block (RBBM etc., GPU window) */
	uint32_t value;    /* value to write at that offset */
};

static const struct a730_hwcg_entry a730_hwcg[A730_HWCG_ENTRIES] = {
	/* TODO(a730): 53 entries from gpu-a730-port-plan.md §3.5.1; 9 change items still UNKNOWN.
	 * The last entry is RBBM_CLOCK_CNTL = 0x8AA8AA82, the Step-3 guard (see A730_RBBM_CLOCK_CNTL). */
	{ 0, 0 }, /* placeholder entry 0 -- not to be programmed */
};

/* =====================================================================================================
 * 4. The 14-function public contract (declared xnu/files/bsd/sys/hakios.input.h:111-124).
 *
 * Signatures are copied EXACTLY from hakios.input.h. Bodies are minimal stubs: each returns a
 * failure code where the contract has one, else return 0, with a // TODO(a730) line naming the real
 * work and which of the 22 bring-up steps it belongs to. No hardware logic is written yet.
 *
 * The step number in each TODO(a730) refers to the 22-step list in hakios.adreno.c:18-41.
 * ===================================================================================================== */

/* Defines the M2 probe these stubs will eventually drive; declared in this file so the compiler
 * sees a use. gpu_ready gates every user-client request (hakios.gpu.cpp). */
bool hakios_gpu_ready(void)
{
	/* M2: the first three steps plus the GMU counter probe (a730_m2_power_and_clocks) are wired in
	 * here -- enough to prove CX is powered, the GMU clock runs and the counter increments. The GPU
	 * is not yet *usable* (that is M3+: GMU firmware, HFI, SMMU, ZAP, PM4), so this still answers
	 * "not ready" to the window server; the M2 result is recorded in its diagnostic line. */
	// TODO(a730): step "22/frame + lifecycle" -- true only once the full bring-up has proven the GPU
	// up (five windows bound, hwinit guard 0x8AA8AA82, 3D core writing memory). M2 only verifies power.
	if (!a730_m2_power_and_clocks()) {
		printf("adreno7: M2: the GMU counter did not increment: not ready\n");
	}
	return 0;
}

bool hakios_gpu_parameter(uint32_t which, uint64_t *value)
{
	/* TODO(a730): step "identity" (chipid A730_CHIP_ID 0x07030002, MAX_FREQ from opp_hz[0],
	 * GMEM_SIZE 2 MiB, TIMESTAMP) for Linux msm GET_PARAM. */
	// TODO(a730)
	(void)which;
	(void)value;
	return 0;
}

uint64_t hakios_gpu_address(uint64_t size)
{
	/* TODO(a730): step "18/correct-core-space" -- 64K-aligned buffer address in the 3D core's
	 * SMMU space (C30 IOVA layout vs GMEM is UNKNOWN). */
	// TODO(a730)
	(void)size;
	return 0;
}

void hakios_gpu_address_free(uint64_t address, uint64_t size)
{
	/* TODO(a730): step "18/correct-core-space" -- return a range allocated by hakios_gpu_address. */
	// TODO(a730)
	(void)address;
	(void)size;
}

bool hakios_gpu_map(uint64_t address, uint64_t phys, bool read_only)
{
	/* TODO(a730): step "18/correct-core-space" -- map one 4K page into the core's SMMU context. */
	// TODO(a730)
	(void)address;
	(void)phys;
	(void)read_only;
	return 0;
}

void hakios_gpu_mapped(void)
{
	/* TODO(a730): step "18/correct-core-space" -- commit/TLBI after the last map of a buffer. */
	// TODO(a730)
}

void hakios_gpu_unmap(uint64_t address, uint64_t size)
{
	/* TODO(a730): step "18/correct-core-space" -- unmap a range and TLBI the context. */
	// TODO(a730)
	(void)address;
	(void)size;
}

void hakios_gpu_to_memory(void *start, uint64_t size)
{
	/* TODO(a730): step "20/correct-core-start" -- flush a write-combined range to memory. */
	// TODO(a730)
	(void)start;
	(void)size;
}

uint32_t hakios_gpu_submit(const uint64_t *addresses, const uint32_t *words, uint32_t count)
{
	/* TODO(a730): step "20/correct-core-start / 21/correct-core-commands" -- ring submit as Linux
	 * a6xx_submit; returns submission number (0 = ring full). Needs the a730_sqe.fw image. */
	// TODO(a730)
	(void)addresses;
	(void)words;
	(void)count;
	return 0;
}

bool hakios_gpu_done(uint32_t fence)
{
	/* TODO(a730): step "20/correct-core-start" -- scratch-page fence word >= fence. */
	// TODO(a730)
	(void)fence;
	return 0;
}

uint32_t hakios_gpu_last(void)
{
	/* TODO(a730): step "20/correct-core-start" -- number of the last submission (current fence). */
	// TODO(a730)
	return 0;
}

void hakios_gpu_worked(uint64_t *microseconds, uint32_t *submissions, uint32_t by[7])
{
	/* TODO(a730): step "22/frame" -- since last asked: core time, submission count, and a
	 * duration histogram. */
	// TODO(a730)
	(void)microseconds;
	(void)submissions;
	(void)by;
}

void hakios_gpu_report(const char *why)
{
	/* TODO(a730): diagnosis -- dump core/SMMU state when a submission never comes back. */
	// TODO(a730)
	(void)why;
}

void hakios_gpu_stop(void)
{
	/* TODO(a730): lifecycle -- give the GPU back in order (wait <=0.5 s, then unwind steps in
	 * reverse and switch the CX half off; cf. hakios.adreno.c gpu_block_stop/hakios_adreno_stop). */
	// TODO(a730)
}

#endif /* HAKIOS_ADRENO7_C */
