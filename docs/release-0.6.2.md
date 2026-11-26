# XPU-TOP v0.6.2 — Audited against the latest silicon, ready for Ubuntu 26.04

*Paste this into the GitHub Releases body. Tag: `v0.6.2`.*
*This release includes everything from v0.6.1. If v0.6.1 was never tagged, this is the
release that follows v0.6.0.*

---

**Fewer numbers, all of them true.** v0.6.0 opened AMD and NVIDIA. Since then we have re-checked
every value XPU-TOP prints against the kernel, firmware and driver sources: Linux 6.8 through
7.3-rc7, the AMD PMFW headers, `amdxdna`, NVML 13.615 and the Ubuntu 24.04 and 26.04 archives.
We looked at the newest parts we know of: Panther Lake, Wildcat Lake, Nova Lake, Arrow Lake-H,
Lunar Lake and Battlemage from Intel; Strix Point, Strix Halo, Krackan, RDNA4 and EPYC Turin
from AMD; RTX 50, RTX PRO Blackwell, B200, DGX Spark and Jetson Thor / Orin from NVIDIA.

That review found **nineteen places that printed a plausible number that was wrong.** Not
crashes or N/As, but values that look right and aren't. All nineteen are fixed. Where the
hardware does not tell the truth, the field now says `N/A` and a sub-unit line says why.

## Ubuntu 26.04 LTS

XPU-TOP builds clean on 26.04 with g++ 15.2 and clang 21.1 (`-Wall -Wextra -Werror`, C++17 and
C++20, ASan / UBSan clean), and it runs there. **One binary runs on both 24.04 and 26.04.** It
needs glibc 2.38, so it does not run on 22.04.

| | Ubuntu 24.04 | Ubuntu 26.04 |
|---|---|---|
| Kernel | 6.8 GA · **HWE 7.0 recommended** | 7.0 |
| Ryzen AI NPU (`amdxdna`), EPYC HSMP | HWE kernel only | ✓ |
| Battlemage, Lunar Lake GPU | HWE kernel only | ✓ |
| ROCm version | `/opt/rocm` | also universe ROCm 7.1, via the `libamdhip64` soname |
| Level Zero | `libze1`, `libze-intel-gpu1` | also the legacy GPU runtime |
| `sudo` | sudo | sudo-rs: `sudo ./xpu-top` works, `sudo -E` is ignored |

```bash
# Ubuntu 24.04: the HWE kernel unlocks the Ryzen AI NPU, EPYC power caps, Battlemage and Lunar Lake
sudo apt install -y linux-generic-hwe-24.04
```

## Wrong numbers that are gone

**AMD**
- **Ryzen APU "GPU power" was the whole socket** (CPU + GPU + NPU): about 28 W on a Radeon 890M
  drawing 9 W. The GPU row now shows GFX-only power from the SMU table. The socket figure is
  on its own line.
- **A Strix Halo with a 96 GiB carveout passed for a discrete card.** APUs are now identified
  by the SMU table's format, not by VRAM size.
- **`rapl:core` on AMD is a single core,** and is now labelled that way.
- **An idle Ryzen AI NPU read ~90 % busy.** That figure was "device awake" time, and `amdxdna`
  holds the NPU awake for 5 s after every job.
- **Ryzen AI NPU utilization could be divided by 100.**
- **`pcie_bw` was being subtracted.** The file is a one-second window the driver measures
  inside the read, not a counter.
- **MI300A** socket power was shown as GPU power.

**Intel**
- **Idle cores showed a clock nobody measured.** The kernel returns the base clock for a core
  that has had no tick in 20 ms; such a core now shows `N/A`. This applies to AMD as well.
- **The GPU clock averaged the render GT and the media GT,** and used a *requested* clock for
  a GT that was power-gated. 1950 MHz and an idle 800 MHz printed as 1375 MHz.
- **On a Panther Lake + Arc machine the iGPU could borrow the dGPU's temperature and power,**
  and a dGPU whose own power read failed could take the iGPU's.
- **On kernel 6.8 the NPU's live clock landed in the "max" column.**
- **xe energy glitches became watts,** and **a delta that spanned a GPU suspend** read an idle
  GT as 52 % busy.
- **Two-socket CPU power from the perf PMU counted socket 0 only.** This also affected AMD.

**NVIDIA**
- **Grace CPU power counted the CPU rail twice:** ~150 W for a ~100 W socket.
- **Jetson INA3221 invented a ~20 W rail** from two shunt-voltage channels.
- **AGX Orin's `VDD_GPU_SOC` was reported as GPU power.** That rail also feeds the SoC.
- **Any "memory not supported" answer from NVML gave the GPU the host's RAM.** This is now
  limited to the GPUs that really share it: GB10, N1X and Thor.

## Things that now show up

- **Arc / Battlemage / Panther Lake per-engine utilization** (`rcs`, `ccs`, `vcs`, `bcs`), which
  was always empty on `xe`. It is opt-in with `--engines`, because the xe PMU keeps the GPU
  awake while it is watched.
- **Ryzen AI NPU utilization, power and clock** (Ryzen AI 300 and later), read without waking
  the NPU. Named by die: *Strix*, *Strix Halo*, *Krackan*, *Gorgon Point*.
- **Arrow Lake-H LP-E cores,** and the P/E split on a kernel older than the chip (CPUID
  fallback).
- **EPYC power cap** via `amd_hsmp_hwmon`. AMD RAPL has no limit register.
- **Battlemage** temperature, power and fans; **Strix Halo** CPU temperature.
- **NVIDIA GPUs that NVML will not open** are listed with the reason. For example, a pre-Turing
  card needs the 580 legacy branch on driver 590+. GPUs in MIG mode say why utilization is N/A.
- **Sleeping GPUs stay asleep.** A runtime-suspended dGPU is shown as *runtime-suspended*
  instead of being woken by the monitor and reported busy.
- **New names:** Wildcat Lake and Nova Lake NPUs and graphics, Crescent Island, Radeon 610M,
  RTX 5070, L4, B200, Rubin GR100 / GR102.

## Upgrade notes

- **Some fields now read `N/A` where they used to show a number.** For example: an idle core's
  clock, an APU's GPU power on older Ryzen, AGX Orin CPU and GPU rails, and a power-gated GT's
  clock. Each of those numbers was wrong. A sub-unit line says why.
- **Intel per-engine rows need `--engines`** on `xe`. `i915` is unchanged.

Full detail in [CHANGELOG.md](https://github.com/circuluspibo/xpu-top/blob/v0.6.2/CHANGELOG.md).

---

*XPU-TOP is the instrument we use at Circulus to build AERO.X, our edge inference engine for
Physical AI. Copyright 2026 Circulus Inc · Apache-2.0*
