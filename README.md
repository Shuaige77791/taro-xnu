# taro-xnu

iOS 16 XNU bring-up for **OnePlus Ace Pro (ovaltine, SM8475 "taro")**.

Route: bare-metal shim boots XNU directly (based on `MakrSas/ios-topaz` /
`dipa-studio/ios-sweet`). No UEFI.

## Contents

| Path | What |
|---|---|
| `shim_taro.tar.gz` | the shim, **already running on the device** (M0 passing): GIC `0x17100000`, UFS `0x1d84000`, framebuffer `0xB8000000`, VTIMER INTID 27, CPU MPIDR stride `0x100` |
| `tools.tar.gz` | `mkadt_taro.py` (Apple Device Tree for taro), `adt.py`, `mkpayload.py`, verifiers |
| `patches.tar.gz` | XNU patch set (from ios-topaz); unpacked by CI into `xnu/patches/` |
| `docs.tar.gz` | port plan, hardware parameters with sources, milestones |

## Hardware facts (measured on the device)

- CPU: 4x A510 (MPIDR 0x000-0x300) + 3x A710 (0x400-0x600) + 1x X2 (0x700)
- `ID_AA64MMFR0_EL1 = 0x00101122` -> **TGran16 = 1** (16K pages OK), PARange = 40-bit
- `MIDR = 0x410FD463` (Cortex-A510), boot CPU MPIDR 0x000
- GIC: GICD `0x17100000`, GICR `0x17180000` (+2 MiB)
- Timer: 19.2 MHz, virtual timer PPI 11 -> INTID 27
- UFS: `0x1d84000`, ver 0x300, hce=1, hcs=0x10f
- Panel: 1080x2412, framebuffer at `0xB8000000`
- DRAM: 5 banks; ADT uses `0x9_00000000 + 6 GiB` (largest contiguous)

## CI

`xnu` workflow builds xnu-8796 (iOS 16 era) on macos-14 and uploads `xnu-kernel`.
