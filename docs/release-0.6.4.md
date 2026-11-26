# XPU-TOP v0.6.4: more from AMD and NVIDIA, without root

*Paste this into the GitHub Releases body. Tag: `v0.6.4`.*

---

## AMD

- **CPU watts without root on Ryzen APUs.** On Ryzen AI 300, Strix Halo (Ryzen AI Max) and
  Krackan, the CPU row now shows the **APU package power** read from the SMU's
  world-readable `gpu_metrics` table. That figure covers the cores, GPU, NPU and SoC, the
  same scope as Intel's RAPL package. A cores-only estimate is listed beside it.
- **Phoenix, Hawk Point and Rembrandt** now show per-core temperatures and per-core power.
- **Radeon detail**, also without root: VBIOS version, memory clock, core voltage, power-limit
  range, maximum fan speed, video-engine busy, PCIe link speed and width, and VRAM vendor.
- **Per-CCD temperatures** on Ryzen 7000/9000, Threadripper and EPYC.
- **Fixed:** on Phoenix, Hawk Point, Rembrandt and the Ryzen 7000/9000 desktop iGPU, the
  socket-power line could read far too low. The firmware stores the value in a field that
  wraps at 65.5 W, so an 8700G drawing 80 W read 14 W. That line is no longer shown on these
  parts.

Desktop Ryzen without an iGPU still has no unprivileged power source. That is now covered by
the installer: see below.

## Installer: watts without sudo, by default

`install.sh` now gives the binary `CAP_PERFMON`, asking for sudo once. From then on CPU watts
(Intel and AMD), the Intel per-engine view and VRAM *used* work without `sudo`. To skip this,
use `--no-perfmon`.

## NVIDIA

Everything `nvidia-smi -q` shows without root. Each line appears only where the card
supports it:

- VBIOS version, architecture, CUDA cores and memory-bus width
- **P-state and why the clocks are limited**: power cap, thermal, hardware slowdown and so on
- **Average power over the sample interval**, from the energy counter
- Power-limit default and range, and slowdown and shutdown temperatures
- Memory temperature (on HBM parts) and Grace module power
- PCIe link and traffic, encoder / decoder / JPEG / OFA busy, every fan
- ECC and remapped rows

Full details are in [CHANGELOG.md](https://github.com/circuluspibo/xpu-top/blob/v0.6.4/CHANGELOG.md).

---

*Copyright 2026 Circulus Inc · Apache-2.0*
