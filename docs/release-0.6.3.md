# XPU-TOP v0.6.3: install once, run anywhere

*Paste this into the GitHub Releases body. Tag: `v0.6.3`.*

---

## One-line install

**Linux** (x86-64 and aarch64: Ubuntu, Debian, Fedora, RHEL, openSUSE, Arch, Alpine and others)

```bash
curl -fsSL https://raw.githubusercontent.com/circuluspibo/xpu-top/main/install.sh | bash
xpu-top
```

**Windows 10 / 11** (no administrator rights needed)

```powershell
& ([scriptblock]::Create((irm https://raw.githubusercontent.com/circuluspibo/xpu-top/main/install.ps1)))
xpu-top
```

The installer builds XPU-TOP on your own machine, so the binary always matches your system.
If no C++ compiler is present, it installs one with your distribution's package manager. It
then puts `xpu-top` on your `PATH`.

Options: `--system`, `--user`, `--prefix DIR`, `--perfmon` and `--uninstall`. `--perfmon`
gives the binary `CAP_PERFMON`, so watts and the Intel per-engine view work without `sudo`.

## Fixes for the latest kernels, drivers and chips

- **Linux 7.0 to 7.4-rc2 could make CPU watts read 16× too high.** This affected Panther
  Lake, Wildcat Lake and Xeon systems, Ubuntu 26.04 included. A kernel change listed every
  CPU where there should be one per package, and v0.6.2 added them all up. Fixed regardless
  of which kernel you run.
- **Zen 6 maximum clocks.** Linux 7.4 reports a fixed placeholder for every Zen 6 model, so
  a lower-end chip showed the flagship's clock. It now shows N/A with the reason.
- **CUDA 13.5 MPS view.** A new NVML mode can list slices of a GPU as if they were whole
  cards. XPU-TOP always lists physical GPUs, and never shows a slice's memory as the card's.
- **Linux 7.4 temperature sensors.** When the CPU marks its temperature reading invalid,
  XPU-TOP shows N/A instead of substituting another sensor. Hygon CPUs no longer read a
  sensor the kernel has dropped as unreliable.
- **Jetson Thor.** GPU clock and power now appear. NVML on JetPack 7 does not provide them,
  so they come from the board's own sensors.

## New device names

| Vendor | Added |
|---|---|
| Intel | Panther Lake-H graphics, more Crescent Island (Intel GPU D Series) IDs, Arc B580 (`e209`) |
| AMD | Radeon 660M / 680M, Phoenix and Hawk Point 740M–780M, Krackan 2 820M / 840M, Gorgon Halo NPU |
| NVIDIA | RTX PRO 5500 Blackwell, GeForce RTX 5070 SUPER, VR NVL72, more GB20B / GR100 IDs |

Full details are in [CHANGELOG.md](https://github.com/circuluspibo/xpu-top/blob/v0.6.3/CHANGELOG.md).

---

*Copyright 2026 Circulus Inc · Apache-2.0*
