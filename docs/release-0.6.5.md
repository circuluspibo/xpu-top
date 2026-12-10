# XPU-TOP v0.6.5: Windows review and the latest kernel fixes

*Paste this into the GitHub Releases body. Tag: `v0.6.5`.*

---

## Windows

- **GPU engine busy matches Task Manager.** It used to add up engines of the same type, so
  two half-busy video decoders read 100 %. It now takes the busiest engine of each type.
- **No more misleading CPU "max" clock.** Windows reports only the base clock, so a 5.7 GHz
  CPU showed "3700 max". Clk Max is now N/A, and the base clock is listed separately.
- **CPU temperature is no longer guessed.** The firmware "thermal zones" Windows exposes are
  often a fixed 27.8 °C or a chassis sensor, not the CPU. They are listed by name instead.
- **Ryzen AI Max (Strix Halo) is recognised as integrated.** Its large memory carve-out used
  to make it look like a discrete GPU.
- **NPUs stay on screen when idle,** and each NPU gets its own name.
- **NVIDIA GPUs in compute-only (TCC) mode** now show up.
- **Installer:** native ARM64 builds (Snapdragon X, NVIDIA N1X); PATH entries such as
  `%USERPROFILE%` are kept intact; faster downloads on older Windows 10 builds.

## Linux

- **Arc B-series:** a kernel bug before 7.4 reported power limits 8× too high. Those values
  are now hidden.
- Invalid GPU temperature sensors (0 °C, or the memory-controller sensor before Linux 7.4)
  are dropped.
- Guard against an NVIDIA driver bug in 580 / 595.

## Names

GeForce RTX 4090 Ti, VR NVL72 / NVL4.

Full details are in [CHANGELOG.md](https://github.com/circuluspibo/xpu-top/blob/v0.6.5/CHANGELOG.md).

---

*Copyright 2026 Circulus Inc · Apache-2.0*
