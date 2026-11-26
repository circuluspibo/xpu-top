# XPU-TOP v0.6.0 — AMD and NVIDIA

*Paste this into the GitHub Releases body. Tag: `v0.6.0`.*
*Note: a Releases body does not resolve repo-relative paths — either drag the three images
into the GitHub editor (which rewrites them to `user-images.githubusercontent.com` URLs), or
swap each `docs/images/x.png` for
`https://raw.githubusercontent.com/circuluspibo/xpu-top/v0.6.0/docs/images/x.png`.*

---

**One table for every accelerator in the machine.** The first release opened Intel only —
that was what we had validated on real hardware, and shipping a monitoring tool with guessed
numbers is worse than shipping nothing. This release opens the other two.

![What we run on](docs/images/silicon-fleet.png)

Circulus builds the brain of robots. We ship on Intel Panther Lake and Arc Pro B70, develop
on NVIDIA Jetson Thor and RTX PRO 6000, fine-tune on H100, and keep AMD Ryzen AI Max+ 395 +
Radeon AI PRO R9700 as a live second path. Profiling one robot workload meant five tools,
five unit conventions and no shared clock — which leaves the only question that matters
unanswerable: *when the robot got slow, which engine was the bottleneck?*

## What's new

**NVIDIA** — GeForce, RTX PRO, datacenter, **DGX Spark** and **Jetson**. NVML is resolved
with `dlopen` at run time and never linked, so the same binary runs unchanged on a machine
with no NVIDIA driver. Utilization, memory, clocks, temperature, fan, watts and the enforced
power cap. **On Windows this is the one vendor that reports real watts** — WDDM has no public
per-adapter power API, but NVML is userspace and works on both operating systems.

**AMD** — ROCm release version in the header, the counterpart to CUDA and Level Zero. Read
from `/opt/rocm/.info/version`, deliberately a file read and never a `dlopen`: every HIP
entry point runs the full runtime bring-up, which opens `/dev/kfd`, needs the `render` group
and **wakes a suspended dGPU**. Asking for a version string must not do that.

**aarch64** — builds clean on ARM64, the architecture DGX Spark, Jetson Thor and Jetson Orin
actually run.

**Unified memory** — on GB10, Thor and Orin the GPU is integrated and shares one pool with
the CPU, which is why NVML declines the memory query by design. The GPU row now reports
exactly what the CPU row reports, from the same read.

**Jetson Orin** — no NVML there, and its compute GPU is `nvgpu` on host1x, not DRM. Its
`card0` is the Tegra *display* controller and is now excluded rather than mislabelled. Read
from devfreq, thermal zones and INA3221/INA238 rails instead — with both 1000× unit traps
handled.

**~2,200 PCI IDs** compiled in, regenerated from a current upstream `pci.ids`, so an Arc Pro
B70, an RTX 5090, a GB10 or a Jetson Thor is named correctly on a system whose
`/usr/share/hwdata/pci.ids` is a year out of date.

## Two changes you will notice immediately

**`xpu-top` now prints one snapshot and exits.** It behaves like every other `*-smi` tool
rather than like `top`. Use `-l` for the live view.

**The table follows your terminal.** 95 columns by default, growing to 155; every extra
column goes to the Name field, so widening the window reveals a name the narrow frame had to
cut with `...`. A pipe or `-o FILE` always gets 95 columns, so saved runs stay diffable.

```
XPU-TOP 0.6.0             Linux - nvidia 580.95.05                                CUDA 13.0
3 devices / Ubuntu 24.04.3 LTS - kernel 6.14.0-32-generic        Copyright 2026 Circulus Inc
```

## Notable fixes

- **`power1_input` was read as milliwatts. It is microwatts.** A 220 W card could report
  220000 W on any driver implementing `power1_input` but not `power1_average`.
- A Jetson rail named for both the CPU and the GPU was counted as **both devices' power**.
- A Grace machine could report **one socket** as the whole CPU, or a GH200's module meter —
  which includes the GPU — in the CPU row.
- **Any ARM board with a devfreq GPU was reported as an NVIDIA Tegra** (a Rockchip RK3588's
  Mali matched). Now gated on the device tree.
- On Windows the NVML sensors appeared in the first frame and then vanished.
- An NVIDIA card whose NVML memory query was *refused* could show the host's RAM as its VRAM;
  `NOT_SUPPORTED` and `NO_PERMISSION` are now distinguished.

Full detail in [CHANGELOG.md](https://github.com/circuluspibo/xpu-top/blob/v0.6.0/CHANGELOG.md).

## Build

```bash
git clone https://github.com/circuluspibo/xpu-top.git
cd xpu-top && ./build.sh      # Linux  (build.bat on Windows)
sudo ./xpu-top                # sudo unlocks RAPL watts
sudo ./xpu-top -l             # live view
```

One C++17 file. No dependencies. g++ 11+ / MSVC 2019+. Linux kernel 6.2+, Windows 10/11,
x86-64 or aarch64. NVIDIA and ROCm are both optional — absent is fine, those columns simply
are not shown.

## What this was for

![AERO.X results](docs/images/results.png)

XPU-TOP is not the product; it is the instrument we needed before we could build the product.
**AERO.X** is our edge inference engine, and its speedups did not come from a clever kernel —
they came from finally being able to see where the time went across engines, in one
time-aligned view. On an Intel Arc Pro B70, against `openvino_genai` continuous-batching
greedy: **4.62× at 128-token context, and 4.17× still at 65,536**. Context grew 512× and
throughput fell 10%.

AERO.X, its methodology and reproduction steps follow when it is ready.

> **XPU-TOP is the instrument. AERO.X is what the instrument found.**

---

**If you build silicon, a runtime or a driver for the edge:** we will test on your hardware
and publish what we find with the same schema we publish everyone else's. Reports from
Panther Lake, Battlemage, Strix Point, Radeon RX 9000, RTX 50-series, DGX Spark and Jetson
Thor systems are especially useful.

Apache-2.0 · Copyright 2026 Circulus Inc · [circul.us](https://circul.us)
