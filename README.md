<div align="center">

![XPU-TOP](docs/images/hero.png)

# XPU-TOP

**One table for every accelerator in the machine — Intel, AMD and NVIDIA; CPU, iGPU, dGPU and NPU; x86 and ARM; Linux and Windows.**

[![Release](https://img.shields.io/badge/release-v0.6.5-6EE7B7.svg)](CHANGELOG.md)
[![License](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/platform-Linux%20%7C%20Windows%2010%2F11-lightgrey.svg)]()
[![Vendors](https://img.shields.io/badge/vendors-Intel%20%7C%20AMD%20%7C%20NVIDIA-orange.svg)]()
[![Arch](https://img.shields.io/badge/arch-x86--64%20%7C%20aarch64-blue.svg)]()
[![Language](https://img.shields.io/badge/C%2B%2B-17-00599C.svg)]()
[![Dependencies](https://img.shields.io/badge/dependencies-none-success.svg)]()

*Built by [Circulus](https://circul.us) — on-device AI &amp; physical AI*

</div>

---

## Why

A robot is standing in front of a person. It has to see them, understand what they said,
decide, and answer.

Inside that machine, right now: a vision model is running continuously on the **NPU**. A
language model is generating a reply on the **GPU**. Motion control is holding a real-time
loop on the **CPU**. All three draw from one power envelope, dump heat into one chassis, and
race one clock — the ~300 ms before a human being decides the robot is slow.

That is the engineering problem in Physical AI. Not model accuracy. **Scheduling.** Which
engine runs what, at what precision, right now, under this thermal budget.

And you cannot schedule what you cannot see.

### The silicon is heterogeneous on purpose

![What we run on](docs/images/silicon-fleet.png)

Cloud AI converged on one vendor because it optimizes throughput per dollar in a rack with
effectively unlimited power. Physical AI optimizes **latency per watt inside a moving
object** — and that produced genuinely different silicon. The NPU exists *because* the CPU
and the GPU are the wrong answer for always-on perception. Unified memory on Jetson Thor and
Ryzen AI Max exists *because* copying a frame across PCIe is a luxury a robot doesn't have.

So heterogeneity here is not a phase on the way to a winner. It is a permanent property of
the domain — and so is the tooling gap around it.

### Five tools, five unit conventions, no shared clock

![Tool fragmentation](docs/images/tool-fragmentation.png)

- `top` / `htop` — CPU only, and blind to P-core vs E-core scheduling
- `intel_gpu_top` — GPU engines only, Linux only
- `xpu-smi` — built for data-centre GPUs; on client Arc, `GPU-Util`, `Temp` and `Fan`
  come back `N/A` and process enumeration returns `ZE_RESULT_ERROR_UNSUPPORTED_FEATURE`
- `nvidia-smi` — excellent, and only for NVIDIA
- `rocm-smi` — excellent, and only for AMD
- NPU — no official CLI at all; community scripts read one sysfs counter
- Windows Task Manager — shows everything, exports nothing, and has no CLI

Five tools, five unit conventions, no shared schema, and no shared clock. Which leaves the
only question that matters unanswerable: **when the robot got slow, which engine was the
bottleneck?**

You cannot answer that by alt-tabbing between terminals. A thermal event is 200 milliseconds
wide. If your CPU sample and your GPU sample are not from the same instant, you are not
looking at a system — you are looking at two unrelated graphs and guessing.

**XPU-TOP is one binary that reports every engine with one schema, one set of units and one
timestamp, on both operating systems.** No `intel_gpu_top`, no `xpu-smi`, no `nvidia-smi`, no
Level Zero runtime, no ROCm, no CUDA toolkit — it reads the interfaces the kernel and the OS
already ship, and loads NVML at run time only if it happens to be there.

---

## Quick start

**Install, then run `xpu-top` from anywhere** — the installer builds on your machine (installing
`g++` through apt / dnf / zypper / pacman / apk if it is missing) and puts the binary on `PATH`:

```bash
curl -fsSL https://raw.githubusercontent.com/circuluspibo/xpu-top/main/install.sh | bash
xpu-top                           # one snapshot
sudo xpu-top -l                   # live view; sudo unlocks RAPL watts
```

From a clone: `./install.sh` (per-user `~/.local/bin`, or `/usr/local/bin` as root).
It also grants the binary `CAP_PERFMON` (asking for sudo once), so CPU watts and the Intel engine
view work without sudo from then on; `--no-perfmon` skips that. Other options: `--system`,
`--user`, `--prefix DIR`, `--uninstall`.

**Windows** — no admin rights needed; builds with Visual Studio Build Tools or MinGW-w64 and adds
`%LOCALAPPDATA%\Programs\xpu-top` to the user `PATH`:

```powershell
& ([scriptblock]::Create((irm https://raw.githubusercontent.com/circuluspibo/xpu-top/main/install.ps1)))
```

or `install.bat` from a clone.  To just build in place: `./build.sh` / `build.bat`.

No package manager, no submodules, no SDK. One `.cpp` file, C++17, ~8,300 lines.

---

## What it looks like

![Terminal output](docs/images/terminal.png)

```
+---------------------------------------------------------------------------------------------+
| XPU-TOP 0.6.5             Linux - xe 1.1.0                                Level Zero 1.28.6 |
| 5 devices / Ubuntu 25.10 - kernel 6.17.0-41-generic             Copyright 2026 Circulus Inc |
|---------------------------------------------+-----------------------+-----------------------|
| Idx  Name                               Type|Clk Cur /  Clk Max MHz |Mem Use /  Mem Tot MiB |
|      Temp        Power:Use /          Cap   |      Utilization      |Util%  Driver          |
|=============================================+=======================+=======================|
|   0  Intel Core Ultra 7 265K            CPU |   2470 /     5600 MHz |  12095 /    62713 MiB |
|       56C            30.8W /       250.0W   | [###----------------] |  14%  intel_pstate    |
|   P-core     x8    util    16%    clock   2715 /   5600 MHz                                 |
|   E-core     x12   util     6%    clock   2508 /   4600 MHz                                 |
+---------------------------------------------+-----------------------+-----------------------+
|   0  Intel Arc Pro B70                  GPU |   2350 /     2800 MHz |   9840 /    32656 MiB |
|       68C           182.4W /       230.0W   | [##############-----] |  74%  xe              |
+---------------------------------------------+-----------------------+-----------------------+
|   1  Intel Arrow Lake-S Graphics        GPU |    525 /     2000 MHz |    N/A /      N/A MiB |
|       56C             1.1W /        15.0W   | [######-------------] |  32%  i915            |
+---------------------------------------------+-----------------------+-----------------------+
|   2  Intel Arc Pro B70                  GPU |    400 /     2800 MHz |     25 /    32656 MiB |
|       57C            46.7W /       230.0W   | [-------------------] |   0%  xe              |
+---------------------------------------------+-----------------------+-----------------------+
|   0  Intel Arrow Lake NPU               NPU |   1533 /     1600 MHz |    412 /      N/A MiB |
|       N/A              N/A /          N/A   | [########-----------] |  43%  intel_vpu       |
+---------------------------------------------+-----------------------+-----------------------+
```

Full sample: [`docs/sample-output.txt`](docs/sample-output.txt) ·
with `-d`: [`docs/sample-output-detail.txt`](docs/sample-output-detail.txt)

---

## Supported hardware

| | Intel | AMD | NVIDIA |
|---|---|---|---|
| **CPU** | Core / Core Ultra / Xeon — P / E / LP-E core breakdown | Ryzen / Ryzen AI / EPYC — Zen / Zen\*c dense core breakdown | Grace (aarch64), incl. the Grace half of GB10 / GH200 |
| **Integrated graphics** | `i915`, `xe` — through Panther Lake (Arc B370/B390) and Wildcat Lake | `amdgpu` (Radeon 6xxM–8xxM, 890M) | GB10 (DGX Spark), Jetson Thor, Jetson Orin |
| **Discrete GPU** | Arc, Arc Pro, Battlemage (`xe`) | Radeon RX 7000 / 9000, Radeon PRO, **Radeon AI PRO R9700** | GeForce RTX (incl. 50-series), RTX PRO Blackwell, datacenter A / H / B-series |
| **NPU** | AI Boost (`intel_vpu`) — full utilization, Meteor Lake through Nova Lake | Ryzen AI XDNA (`amdxdna`) — named by die from the driver (Strix, Strix Halo, Krackan, Gorgon Point); utilization, clock and power on Ryzen AI 300 and later | — (the GPU is the accelerator) |
| **Compute runtime** | Level Zero (loader / GPU / NPU sonames) | ROCm release (7.x and 10.x), from `/opt/rocm/.info/version` or `core-X.Y/` | CUDA driver version, from NVML |

The header names only the runtime that belongs to *this* machine's GPU — `CUDA 13.0` on
NVIDIA, `ROCm 6.4.1` on AMD, `Level Zero 1.28.6` on Intel. A vendor's own runtime reading
`N/A` is real information; a runtime from a vendor whose silicon is not present is noise.

On a hybrid machine the header describes the **discrete** GPU — its driver version and its
compute runtime. It is the card doing the work, and enumeration order is not a ranking: on
an Intel-iGPU + Radeon laptop, `card0` is the iGPU. Every GPU still gets its own row below.

**NVIDIA is read through NVML, resolved with `dlopen` at run time.** XPU-TOP never links
against it, so one binary runs unchanged whether or not an NVIDIA driver is installed. On
a machine with no NVIDIA hardware the code is completely inert; on one with it, you get
utilization, memory, clocks, temperature, watts and the enforced power cap — **including on
Windows**, which is the one place NVML fills a gap the OS itself has no interface for.

Two NVIDIA platforms need special handling, and XPU-TOP does it rather than printing
something wrong:

* **Unified memory on ARM — DGX Spark (GB10), Jetson Thor, Jetson Orin.** The GPU is
  integrated and shares **one** memory pool with the CPU. There is no framebuffer, which is
  why `nvmlDeviceGetMemoryInfo` returns `NVML_ERROR_NOT_SUPPORTED` **by design** and why
  `nvidia-smi` itself shows `Memory-Usage: Not Supported` on a Spark. That pool *is* the
  GPU's memory, so XPU-TOP reports it on the GPU row exactly as it reports it on the CPU
  row, read the same way. The two rows showing the same number is the correct answer, not a
  bug.
* **Jetson Orin** has no NVML at all, and its compute GPU is `nvgpu` on host1x — not a DRM
  driver. Its `/sys/class/drm/card0` is the Tegra *display* controller, which XPU-TOP
  explicitly excludes rather than mislabelling as the GPU. Orin is read from devfreq,
  thermal zones and the INA3221 rails instead.

**Device names work on hardware we have never touched.** An NVIDIA GPU is named by NVML and
a Windows adapter by DXGI — authoritative, never overridden. For everything else XPU-TOP
carries ~2,200 compiled-in Intel, AMD and NVIDIA graphics device IDs, resolved in this
order:

1. **Built-in table** — generated from a current upstream `pci.ids`, covering consumer and
   professional parts back to Haswell / GCN / Fermi: Arc, Iris Xe, UHD, Radeon RX, Radeon
   PRO, Instinct, GeForce, RTX PRO, Tesla — and the newest silicon besides
2. The installed `/usr/share/hwdata/pci.ids`, when it returns something model-specific —
   the fallback that covers silicon newer than our snapshot
3. `Intel Graphics [8086:xxxx]` as a last resort — please open an issue with the ID

The built-in table comes first because the installed copy is of arbitrary vintage — a March
2025 copy has no entry at all for an Arc Pro B70, a Radeon AI PRO R9700, an RTX 5090, a GB10
or a Jetson Thor — and because it is normalised.

**Normalisation matters more than it sounds.** `pci.ids` writes a marketing alias in brackets
after the codename, and taking only the bracket throws away the useful half whenever the
alias names no model:

```
Panther Lake [Arc B390]        ->  Arc B390                 the alias names the part
Panther Lake [Intel Graphics]  ->  Panther Lake Graphics    the codename does
Wildcat Lake [Intel Graphics]  ->  Wildcat Lake Graphics
```

An alias with no digit in it names no part — `Intel Graphics` is shared by nine generations
of silicon. The boilerplate the strings are padded with (`Integrated Graphics Controller`, a
`Core Ultra NNN Series Processors` prefix, a trailing ` GPU`) is dropped too, which is how
`8086:64a0` reads `Arc Graphics 130V/140V` rather than a 60-character sentence. Both the
compiled table and the runtime `pci.ids` parser apply the same rule, so they cannot disagree.

**NPUs get their die name the same way — derived, never guessed.** `pci.ids` names an NPU
after the marketing series and never after the die. But the die name *is* in the file, on the
GPU rows of the same device-ID family, so it is taken from there — and only when every GPU
sibling agrees:

```
8086:b03e   b0xx is unanimously Panther Lake  ->  Panther Lake NPU
8086:643e   64xx is unanimously Lunar Lake    ->  Lunar Lake NPU
8086:7d1d   7dxx spans Meteor Lake and Arrow Lake, so the marketing name stays
                                              ->  Core Ultra 200H/200V NPU
```

CPU names need no table — they come from `/proc/cpuinfo` on Linux and the registry on
Windows, so every Core, Core Ultra, Xeon, Ryzen, Threadripper and EPYC reports correctly.

### AMD example

![AMD output](docs/images/terminal-amd.png)

```
+---------------------------------------------------------------------------------------------+
| XPU-TOP 0.6.5             Linux - amdgpu 3.61.0                                  ROCm 6.4.1 |
| 4 devices / Ubuntu 25.10 - kernel 6.17.0-41-generic             Copyright 2026 Circulus Inc |
|---------------------------------------------+-----------------------+-----------------------|
| Idx  Name                               Type|Clk Cur /  Clk Max MHz |Mem Use /  Mem Tot MiB |
|      Temp        Power:Use /          Cap   |      Utilization      |Util%  Driver          |
|=============================================+=======================+=======================|
|   0  AMD Ryzen AI 9 HX 370              CPU |   2884 /     5100 MHz |   7420 /    31512 MiB |
|       52C            21.6W /          N/A   | [##-----------------] |  11%  amd-pstate-epp  |
|   P-core     x8    util    20%    clock   3445 /   5100 MHz                                 |
|   E-core     x16   util     8%    clock   2240 /   3300 MHz                                 |
+---------------------------------------------+-----------------------+-----------------------+
|   0  AMD Radeon AI PRO R9700            GPU |   2410 /     2920 MHz |  18342 /    32752 MiB |
|       64C           214.5W /       300.0W   | [#################--] |  87%  amdgpu          |
+---------------------------------------------+-----------------------+-----------------------+
|   1  AMD Radeon 890M                    GPU |    800 /     2900 MHz |    612 /    15756 MiB |
|       48C             8.4W /          N/A   | [#------------------] |   4%  amdgpu          |
+---------------------------------------------+-----------------------+-----------------------+
|   0  AMD Strix NPU                      NPU |    N/A /      N/A MHz |    N/A /      N/A MiB |
|       N/A             1.8W /          N/A   | [#####--------------] |  25%  amdxdna         |
+---------------------------------------------+-----------------------+-----------------------+
```

Full sample: [`docs/sample-output-amd.txt`](docs/sample-output-amd.txt)

On AMD the `amdgpu` driver is unusually generous: `gpu_busy_percent`, VRAM, clocks, power,
power cap, per-sensor temperatures and fan RPM are **all world-readable** — no root needed.
That is a nicer surface than Intel offers, and since 0.6.4 XPU-TOP uses all of it:

* **CPU watts without root on Ryzen APUs.** The SMU's `gpu_metrics` table is world-readable,
  so on Ryzen AI 300, Strix Halo (Ryzen AI Max) and Krackan the CPU row shows the **APU package
  power** — cores, GPU, NPU and SoC, the same scope as Intel's RAPL package — with a cores-only
  estimate beside it. Phoenix, Hawk Point and Rembrandt give per-core power and temperatures.
  Desktop Ryzen without an iGPU has no unprivileged power source; `install.sh` grants
  `CAP_PERFMON`, which covers it.
* **Radeon detail**, no root: VBIOS version, memory clock, core voltage, power-limit range,
  fan maximum, video-engine busy, PCIe link speed and width, VRAM vendor.
* **Per-CCD temperatures** on Ryzen 7000/9000, Threadripper and EPYC.

Four AMD-specific notes:

* **Zen 5 vs Zen 5c.** Linux exposes the core type only through root-only debugfs, so
  XPU-TOP reads `CPUID` leaf `0x80000026` directly with the thread pinned to each core —
  the same source the kernel itself uses. Dense `Zen*c` cores are grouped under the E-core
  label; they are the same ISA as Zen 5, just lower-clocked with less L3.
* **Idle clock accuracy.** On x86, `cpuinfo_avg_freq` and `scaling_cur_freq` both end in
  the same kernel function, which measures `APERF/MPERF` over the *last scheduler tick*. A
  core that has slept for more than 20 ms has no recent tick, and the kernel quietly returns
  the last requested clock or the base clock instead — a number nobody measured. XPU-TOP
  shows `N/A` for a core that was idle for the interval and leaves it out of the averages.
  (This applies to Intel too; it is noted here because `amd-pstate-epp` documents the value
  as "stale" in so many words.)
* **An APU's power is the socket's.** On a Ryzen APU, `amdgpu`'s hwmon `power1` is the whole
  socket — CPU, GPU and NPU together. Showing it on the GPU row would put ~28 W on a GPU
  drawing 9. XPU-TOP shows it as a *socket* line and takes the GFX-only figure from the
  SMU's `gpu_metrics` table (Ryzen AI 300 and later), or `N/A`. An APU is recognised by the
  `gpu_metrics` format rather than VRAM size — a Strix Halo with a 96 GiB carveout is still
  an iGPU. The same table feeds the **XDNA NPU**: per-column activity, NPU power and clock,
  readable without waking the NPU. The NPU's die name comes from the driver's `vbnv`
  (`NPU Strix Halo`), because one PCI ID covers Strix, Strix Halo, Krackan and Gorgon Point
  and only the firmware can tell them apart.
* **EPYC gets a power cap.** AMD RAPL has no power-limit register. On kernel 6.16+ the
  `amd_hsmp_hwmon` driver publishes per-socket power and the socket power limit, readable
  without root, and XPU-TOP uses it. The AMD powercap `core` zone, by contrast, is the energy
  of *one* core, and is labelled that way.
* **CPU names are trimmed to one line.** `/proc/cpuinfo` gives AMD parts two suffixes Intel
  does not — `AMD Ryzen 7 7840U w/ Radeon 780M Graphics` names the integrated GPU, and
  `AMD Ryzen 9 9950X 16-Core Processor` the core count. Both are already on screen (the iGPU
  has its own GPU row; the core grid states the processor count exactly), and both pushed the
  name past the name column, which then repeated it on a wrapped line above — so the CPU
  appeared twice. XPU-TOP drops both, and every current Ryzen, Threadripper and EPYC name now
  fits on a single row — `AMD Ryzen Threadripper PRO 7995WX` included, model number and all.

  And the frame follows your terminal. Every column past 95 goes to the Name field, so
  **widening the window is what reveals a long name** — a live resize takes effect on the
  next refresh. Anything that still does not fit is cut at the end and marked `...`:

  ```
   95 cols |   1  NVIDIA RTX PRO 6000 Blackwell W... GPU |
  110 cols |   1  NVIDIA RTX PRO 6000 Blackwell Workstation Edition GPU |
  ```

  Output that is *not* a terminal — a pipe, or `-o FILE` — is always 95 columns, so saved
  runs stay comparable and diffable. `-w COLS` overrides both.

* **ROCm is read from a file, never a `dlopen`.** ROCm is AMD's answer to CUDA and Level
  Zero, and the header shows its release version. The tempting way to get it is
  `hipRuntimeGetVersion()` out of `libamdhip64` — but every HIP entry point begins with
  `HIP_INIT`, which runs the full runtime bring-up: it opens `/dev/kfd` and every render
  node, needs the `render` group, spawns worker threads, and **wakes a suspended dGPU**.
  A monitor asking for a version string must not do any of that. So XPU-TOP reads
  `/opt/rocm/.info/version` instead (plus `$ROCM_PATH`, the ROCm 10 `core-X.Y/` layout,
  `/opt/rocm-*/`, and the `librocm-core.so.1.0.N` soname for distro-native packages that ship
  no `.info` directory). Versions are compared numerically, so `10.0` outranks `7.2`.
  This is the one place where the NVIDIA and AMD paths differ on purpose:
  `nvmlSystemGetCudaDriverVersion` touches no GPU at all, so NVIDIA *may* be `dlopen`ed.


### NVIDIA example

A workstation with a Ryzen CPU and two NVIDIA cards, and a DGX Spark — the same schema for
both. (Layout is real; the readings below are illustrative.)

```
+---------------------------------------------------------------------------------------------+
| XPU-TOP 0.6.5             Linux - nvidia 580.95.05                                CUDA 13.0 |
| 3 devices / Ubuntu 24.04.3 LTS - kernel 6.14.0-32-generic       Copyright 2026 Circulus Inc |
|---------------------------------------------+-----------------------+-----------------------|
| Idx  Name                               Type|Clk Cur /  Clk Max MHz |Mem Use /  Mem Tot MiB |
|      Temp        Power:Use /          Cap   |      Utilization      |Util%  Driver          |
|=============================================+=======================+=======================|
|   0  AMD Ryzen 9 9950X                  CPU |   4721 /     5750 MHz |  21440 /    64180 MiB |
|       58C            96.4W /          N/A   | [####---------------] |  19%  amd-pstate-epp  |
+---------------------------------------------+-----------------------+-----------------------+
|   0  NVIDIA GeForce RTX 5090            GPU |   2610 /     2925 MHz |  21504 /    32607 MiB |
|       71C           486.3W /       575.0W   | [##################-] |  94%  nvidia          |
+---------------------------------------------+-----------------------+-----------------------+
|   1  NVIDIA RTX PRO 6000 Blackwell      GPU |   1980 /     2617 MHz |   4096 /    97887 MiB |
|       52C           142.0W /       600.0W   | [######-------------] |  31%  nvidia          |
+---------------------------------------------+-----------------------+-----------------------+
```

On a DGX Spark the memory row is the system pool, shared with the CPU:

```
|   0  NVIDIA Grace                       CPU |   2847 /     3900 MHz |  18432 /   119808 MiB |
|       47C              N/A /          N/A   | [###----------------] |  16%  cpufreq         |
+---------------------------------------------+-----------------------+-----------------------+
|   0  NVIDIA GB10 Grace Blackwell        GPU |   1005 /     1650 MHz |  18432 /   119808 MiB |
|       63C            48.7W /       100.0W   | [########-----------] |  42%  nvidia          |
+---------------------------------------------+-----------------------+-----------------------+
| GPU0     unified memory: shared with the CPU                                                |
```

Full sample: [`docs/sample-output-nvidia.txt`](docs/sample-output-nvidia.txt)

`Mem Tot` is the unified 128 GB pool, not a framebuffer — GB10 has none, which is exactly
why `nvidia-smi` prints `Memory-Usage: Not Supported` there. The GPU and the CPU share that
pool, so both rows show the same figure from the same read. Two rows agreeing is the correct
answer here, not double-counting.

The CPU row on a Spark shows temperature and clocks but `N/A` watts. That is not a gap in
XPU-TOP: NVIDIA has said there is no method to monitor GB10 CPU power and no plan to expose
the rails.

Beyond the table row, every NVIDIA GPU gets what `nvidia-smi -q` shows without root, each line
only where the card supports it:

```
| GPU0     Blackwell, 24064 CUDA cores, 512-bit memory bus             N/A         N/A         N/A |
| GPU0     power limit default 600 W, range 150-600 W                  N/A         N/A         N/A |
| GPU0     temp limits: slowdown 92C shutdown 97C                      N/A         N/A         N/A |
| GPU0     perf state P0  clocks limited by: sw-power-cap              N/A         N/A         N/A |
| GPU0     power, interval average (energy counter)                    N/A         N/A    408.30 W |
| GPU0     pcie link Gen5 x16 (max Gen5 x16)                           N/A         N/A         N/A |
| GPU0     engine enc                                                 12.0         N/A         N/A |
| GPU0     ECC on: 0 uncorrected (volatile)                            N/A         N/A         N/A |
```

The VBIOS version goes in the firmware field (`-d`, CSV, JSON). Memory temperature appears on HBM
parts, module power (CPU + GPU + memory) on Grace systems.

---

## What you can monitor

![What you can monitor](docs/images/capabilities.png)

| | CPU | Integrated graphics | Discrete GPU | NVIDIA GPU | NPU |
|---|:--:|:--:|:--:|:--:|:--:|
| **Utilization** — how busy it is | ● | ● | ● | ● | ● |
| **Clock speed** — current and maximum | ● | ● | ● | ● | ● |
| **Memory** — in use and total | ● | — | ● | ● | ● |
| **Power draw** — watts | ◐ | ◐ | ◐ | ● | — |
| **Power limit** — the cap it may reach | ● | ● | ● | ● | — |
| **Temperature** | ● | — | ● | ● | — |
| **Fan** | — | — | ● | ● | — |
| **Core breakdown** — P / E / low-power | ● | — | — | — | — |
| **Driver and firmware versions** | ● | ● | ● | ● | ● |

● available &nbsp;·&nbsp; ◐ needs root / administrator &nbsp;·&nbsp; — the hardware has no sensor for it

NVIDIA is the one column with no `◐`: NVML answers every one of these unprivileged, on both
Linux and Windows. On a unified-memory part (GB10, Jetson Thor) the memory row is the system
pool rather than a framebuffer — see [Supported hardware](#supported-hardware).

Anything unavailable shows as `N/A`. XPU-TOP never substitutes a nearby sensor or scales a
percentage into a plausible-looking wattage — an `N/A` you can trust is worth more than a
number you can't.

---

## Logging a run

![CSV and JSON output](docs/images/output-formats.png)

A live table is for you. A benchmark needs a file.

```bash
xpu-top -f csv -l -o run.csv          # one row per device, per sample
xpu-top -f json -l | your_dashboard   # one object per sample
```

`-l` is what turns a single snapshot into a stream — without it every format prints once and
exits, the way `nvidia-smi` does. Both are flushed every sample, so they work through pipes
and `tail -f`. Start XPU-TOP, run
your workload, and you have a time series you can plot against your own traces — including
per-core-class utilization, so you can watch the scheduler move work between performance and
efficiency cores while your model runs.

Samples: [`docs/sample.csv`](docs/sample.csv) · [`docs/sample.json`](docs/sample.json)

---

## Features

### Hybrid CPU awareness

![Hybrid cores](docs/images/hybrid-cores.png)

P-cores, E-cores and the low-power E-core island are read from the kernel, never guessed:
`/sys/devices/cpu_core`, `cpu_atom` and `cpu_lowpower` on Linux, `EfficiencyClass` on Windows.
Atom cores with no L3 cache are the off-ring LP-E island on Meteor Lake, Lunar Lake and Panther
Lake; Arrow Lake-H's Crestmont LP-E island has its own `cpu_lowpower` group (kernel 6.13+).
When the kernel is older than the chip — Panther Lake before 6.15, Wildcat Lake before 6.18,
Nova Lake before 7.0 — the perf groups do not exist yet, and XPU-TOP reads `CPUID` leaf `0x1A`
on each core instead.

### Per-engine GPU breakdown

On Intel, `i915` and `xe` each register a perf PMU with per-engine counters — the same
source `intel_gpu_top` and `gputop` read. They count differently: `i915` publishes busy
nanoseconds (`rcs0-busy`, unit `ns`); `xe` — Battlemage, Lunar Lake, Panther Lake — publishes
`engine-active-ticks` against `engine-total-ticks`, one event per engine selected through the
PMU's `format/` fields. XPU-TOP handles both, and still skips an `i915` event in any unit but
`ns` rather than misread it.

On `xe` the engine view is **opt-in, `--engines`**. An open `xe` engine event holds GT
forcewake (and a runtime-PM reference), so the GT cannot enter C6 while it is being watched —
which raises the very power and temperature being measured, and keeps a laptop dGPU awake.
A monitor should not change what it monitors by default. With `--engines`, idle residency is
meaningless, so XPU-TOP reports the busiest engine as the GT's utilization instead:

```
| GPU0     engine rcs0                                           74.1         N/A         N/A |
| GPU0     engine ccs0                                           68.9         N/A         N/A |
| GPU0     engine bcs0                                            3.2         N/A         N/A |
| GPU0     engine vcs0                                            0.0         N/A         N/A |
```

That separates render from compute from copy from video — so you can tell whether your
OpenVINO GPU plugin is actually on the compute engine or quietly falling back to 3D. It
needs `CAP_PERFMON` or `kernel.perf_event_paranoid <= 0`; without it the aggregate GT figure
from idle residency is still shown.

`amdgpu` has no engine PMU, but exposes the same ground through `gpu_busy_percent`,
`mem_busy_percent` and `pcie_bw` (link throughput), all world-readable.

### Streams, not screenshots

```bash
xpu-top -f csv -l -o run.csv      # 31 columns, flushed every sample
xpu-top -f json | your_collector  # NDJSON, one object per sample
xpu-top -f json --pretty --once   # single snapshot
```

Both formats are line-buffered and flushed per sample, so they work through pipes and
`tail -f`. Every metric that a platform cannot supply is `N/A` (`null` in JSON) — the
schema never changes shape between Linux and Windows.

### Driver, firmware and Level Zero versions

`-d` expands the header into the full stack inventory — the equivalent of nvidia-smi's
`Driver Version: … CUDA Version: …`:

```
+---------------------------------------------------------------------------------------------+
| OS: Ubuntu 25.10                                                         Level Zero: 1.28.6 |
| GPU Driver: xe 1.1.0                    (Intel Xe2 Graphics)                                |
|   GPU Firmware: GuC 70.44.1  HuC 8.5.4                                                      |
| NPU Driver: intel_vpu 1.35.0            FW: ARL_CLIENT_SILICON build 1.19.0                 |
| Level Zero: loader 1.28.6           GPU 1.15.38646              NPU 1.35.0                  |
```

---

## Usage

```
XPU-TOP [OPTIONS]

  -i, --interval SEC   Sampling interval in seconds (default 1.0, min 0.1)
  -l, --loop           Refresh continuously until Ctrl+C
                       (default: one snapshot, then exit)
  -n, --count N        Take N samples, then exit.  0 = run until Ctrl+C
      --once           Shorthand for --count 1 (the default)
  -f, --format FMT     table (default) | csv | json
  -o, --output FILE    Write to FILE (append) instead of stdout
      --no-header      CSV: suppress the header line
      --no-subunits    table: hide the per-core grid and sub-unit table
      --engines        Linux xe: per-engine counters (keeps the GT awake; opt-in)
  -d, --versions       table: add the driver / firmware / Level Zero detail block
      --no-versions    table: reduce the header to a single line
      --pretty         json: pretty-print instead of one object per line
      --color          Colorize the utilization bars
      --no-clear       table: do not clear the screen between samples
  -w, --width COLS     table: force the frame width (default: follow the terminal)
  -L, --list           List detected devices and exit
  -h, --help           Full help, including every data source
  -V, --version        Version
```

---

<details>
<summary><h2 style="display:inline">Appendix: where every number comes from</h2></summary>

<br>

Not needed to use the tool — this is for anyone who wants to verify the numbers or port the
approach. Everything is read from interfaces the OS already ships: no vendor SDK, no
`intel_gpu_top`, no `xpu-smi`, no Level Zero runtime.

![Data sources](docs/images/architecture.png)

| Metric | Linux | Windows 10 / 11 |
|---|---|---|
| CPU util | `/proc/stat` | PDH `\Processor Information\% Processor Utility` |
| CPU clock cur / max | `cpufreq/cpuinfo_avg_freq` / `scaling_cur_freq` (N/A on a core idle for the interval), `cpuinfo_max_freq` | base clock (`CallNtPowerInformation`) × `% Processor Performance`; max N/A — Windows exposes no max-turbo API |
| CPU core type | `cpu_core` / `cpu_atom` / `cpu_lowpower` sysfs, else `CPUID` `0x1A`; no L3 ⇒ LP-E | `GetLogicalProcessorInformationEx` → `EfficiencyClass` |
| CPU power | RAPL `energy_uj` (**root**), else the perf `power/energy-pkg/` PMU | N/A |
| CPU power cap | RAPL `constraint_0_power_limit_uw` (no root); EPYC: `amd_hsmp_hwmon` `power1_cap` | N/A |
| CPU temp | hwmon `coretemp` / thermal zone | N/A — ACPI thermal zones are listed as sub-units, but they are firmware sensors, not the die |
| GPU util | `xe` gtidle / `i915` rc6 residency delta | PDH `\GPU Engine` grouped by LUID |
| GPU clock | `freq0/act_freq` (xe), `rps_act_freq_mhz` (i915) | D3DKMT `KMTQAITYPE_NODEPERFDATA` |
| GPU memory total | `DRM_IOCTL_XE_DEVICE_QUERY` / `DRM_IOCTL_I915_QUERY` on the render node | `\GPU Adapter Memory` + DXGI totals |
| GPU memory used | same ioctl — **needs `CAP_PERFMON`** | `\GPU Adapter Memory` |
| GPU temp / fan | card `hwmon`, matched by label (`pkg`, `vram`); `fan1`–`fan3` | D3DKMT `KMTQAITYPE_ADAPTERPERFDATA` |
| GPU power | dGPU: card `hwmon` (`xe`: `energy1_input`, else `energy2_input`). iGPU: RAPL `uncore` (PP1), else perf `power/energy-gpu/` | **no public API** — Windows exposes % of TDP only |
| GPU power cap | dGPU: `hwmon` `power1_max` (`0` = *disabled*, not 0 W). iGPU: `uncore` `constraint_0_power_limit_uw` | N/A |
| NPU util | `npu_busy_time_us` (µs); falls back to `power/runtime_active_time` (ms) | `\GPU Engine` LUID owned by no DXGI adapter (MCDM) |
| NPU clock cur / max | ivpu `npu_current_frequency_mhz` / `hw_max_freq`, plus `hw_min_freq` and `hw_efficient_freq` | N/A |
| NPU memory used | ivpu `npu_memory_utilization` (bytes resident) | `\GPU Adapter Memory` by LUID |
| NPU power | Intel: **impossible** — see below. AMD: `gpu_metrics` `average_ipu_power` | **impossible** |
| Driver / firmware | `DRM_IOCTL_VERSION`, `/sys/module/intel_vpu/version`, debugfs `guc_info` | D3DKMT `UMD_DRIVER_VERSION`, device class registry |
| Level Zero | `libze_loader` / `libze_intel_gpu` / `libze_intel_npu` sonames | `ze_loader.dll` VERSIONINFO |
| **GPU per-engine busy** | `i915` perf PMU (`rcs0-busy`, …, unit `ns`); `xe` `engine-active-ticks` / `engine-total-ticks` | PDH `\GPU Engine` by `engtype` |
| **AMD GPU util** | `amdgpu` `gpu_busy_percent`, `mem_busy_percent`, `pcie_bw` | PDH `\GPU Engine` (vendor-neutral) |
| **AMD GPU memory** | `mem_info_vram_*`; on an APU the larger of GTT and the carveout, the other listed | `\GPU Adapter Memory` + DXGI |
| **AMD GPU clock** | hwmon `freq1_input`, peak from `pp_dpm_sclk` | D3DKMT `NODEPERFDATA` |
| **AMD GPU power / cap** | dGPU: hwmon `power1_average` / `power1_cap`. APU: `gpu_metrics` GFX power; `power1` is the socket | N/A |
| **AMD GPU temp / fan** | hwmon `temp*_label` (edge / junction / mem), `fan1_input` | D3DKMT `ADAPTERPERFDATA` |
| **AMD CPU temp** | `k10temp`, preferring `Tdie` over `Tctl`; else APU `gpu_metrics` core temps | N/A (ACPI zones listed, not the die) |
| **AMD NPU** | `gpu_metrics` 3.0 per-column activity, IPU power and clock; name from `vbnv` | N/A |
| **AMD core type** | `CPUID` `0x80000026` EBX[31:28], pinned per core | `EfficiencyClass`, else the same `CPUID` |

GPU utilization on Linux is `100 − Δidle_ms / Δwall_ms × 100` — the same arithmetic
`turbostat` and `intel_gpu_top` use.

</details>

---

## Schema

31 columns, identical on both platforms:

```
timestamp, platform, index, type, name, driver, driver_version, firmware_version,
bus_id, memory_kind,
util_pct, clock_cur_mhz, clock_max_mhz,
mem_used_mib, mem_total_mib, mem_util_pct,
power_w, power_limit_w, temp_c,
p_core_count,   p_core_util_pct,   p_core_clock_cur_mhz,   p_core_clock_max_mhz,
e_core_count,   e_core_util_pct,   e_core_clock_cur_mhz,   e_core_clock_max_mhz,
lpe_core_count, lpe_core_util_pct, lpe_core_clock_cur_mhz, lpe_core_clock_max_mhz
```

JSON adds a top-level `versions` object — including `cuda`/`nvml` on NVIDIA and `rocm` on AMD — a per-device `core_classes` array, and a `subunits` array (GPU tiles and
engines, RAPL power domains, NPU nodes, NVIDIA fan and memory clock, Jetson power rails).

---

## Known limits — stated, not hidden

* **Linux power needs root.** The RAPL energy counter has been `0400` since
  [CVE-2020-8694](https://nvd.nist.gov/vuln/detail/CVE-2020-8694). Without root the power
  column is `N/A` while the power *limit* still shows, and the header prints a one-line
  hint telling you which case you are in.

  ```bash
  sudo xpu-top                                              # simplest
  sudo chmod a+r /sys/class/powercap/intel-rapl:*/energy_uj  # until reboot
  ```

* **Windows GPU watts do not exist publicly — except on NVIDIA.**
  `D3DKMT_ADAPTER_PERFDATA.Power` is tenths of a percent of TDP, not watts, so on Intel and
  AMD adapters XPU-TOP reports it as a sub-unit row rather than faking a number into the
  power column. NVIDIA cards do get real watts on Windows, because NVML supplies them.

* **Integrated GPUs have no temperature sensor of their own.** XPU-TOP does not borrow the
  CPU package temperature — on a tiled part like Meteor Lake they are different silicon.

* **NPU power is genuinely unavailable — on both operating systems.** This is not a gap in
  XPU-TOP. The `ivpu` driver registers no hwmon and exposes no energy attribute anywhere
  (verified against `drivers/accel/ivpu`, v6.12 → master), and RAPL has no NPU domain — its
  enum is `package` / `core` / `uncore` / `dram` / `psys` and nothing else. The `package` and
  `psys` domains *do* include NPU activity, but they are SoC-wide and cannot be decomposed,
  so attributing them to the NPU would be a fabricated number. Windows has nothing either.
  What the NPU *does* give you: busy time, memory in use, and current / max / min /
  efficient frequency.

* **Watts without root.** The same RAPL counters are also exposed on the perf `power` PMU
  (`energy-pkg`, `energy-gpu`), which needs only `CAP_PERFMON` or
  `kernel.perf_event_paranoid <= 0` rather than root. XPU-TOP opens those automatically when
  the sysfs counters are closed:

  ```bash
  sudo sysctl -w kernel.perf_event_paranoid=0
  ```

* **Firmware versions need root**, because GuC/HuC and NPU firmware strings live in
  debugfs (`0700 root:root` on Ubuntu).

* **`ROCm : N/A` on a Ryzen laptop is correct, not a failure.** Unlike the CUDA version,
  which comes from NVIDIA's kernel driver and therefore exists wherever the driver does,
  ROCm is a separate optional userspace SDK. Most consumer AMD machines have `amdgpu` and no
  ROCm, and `N/A` is the honest report of that. XPU-TOP will not substitute the AMDGPU DRM
  uAPI version (`amdgpu 3.61.0`) into that slot — that is a kernel ABI feature level, not a
  compute runtime version, and putting it under a CUDA-shaped label would invite exactly the
  misreading this project avoids. It is shown on the left of the header instead, where it
  belongs.

* **`xe 1.1.0` is not a build number.** It is the DRM uAPI version, constant per driver;
  in-tree Linux drivers have no vendor version string.

* **VRAM *used* needs `CAP_PERFMON` — on older kernels.** Mainline has no sysfs path for
  Intel VRAM at all, so XPU-TOP queries the driver directly. The *total* works unprivileged.
  `i915`, and `xe` up to 6.17, gate the *used* figure on `CAP_PERFMON`; `xe` on 6.18+ (Ubuntu
  26.04's 7.0, 24.04's HWE 7.0) reports it to everyone. A sub-unit row says so when it is
  missing.

* **A sleeping GPU is left asleep.** Opening an `amdgpu` render node, any `amdgpu` sysfs read
  up to 6.12 and any `xe` ioctl wakes a runtime-suspended card — so a monitor that polls a
  hybrid laptop's dGPU keeps it awake and then reports it busy. XPU-TOP reads
  `power/runtime_status` (which never wakes anything), shows a suspended card as
  *runtime-suspended*, and drops every delta that spans a suspend.

* **NVIDIA GPUs NVML will not open are still listed.** A pre-Turing card on driver 590+ (it
  needs the 580 legacy branch), a Blackwell card on the proprietary module (it needs the open
  module), or a GPU hidden by permissions appears by name, with the reason.

* **New GPUs may show as "Intel Graphics"** if your `/usr/share/hwdata/pci.ids` predates the
  silicon. XPU-TOP carries a built-in table generated from a current upstream `pci.ids`, so
  an Arc Pro B70 (`8086:e223`) or an RTX 5090 (`10de:2b85`) is named correctly even on an
  old system copy. Newer parts still fall back to `Intel Graphics [8086:xxxx]` — please open
  an issue with the ID.

* **Grace CPU power is not available on DGX Spark.** NVIDIA has stated there is no method to
  monitor GB10 CPU power and no plan to expose the rails, so the field is `N/A`. Server
  Grace (GH200 / GB200) *does* have an ACPI power meter and XPU-TOP reads it — by
  `power1_oem_info`, summed across sockets: the *Grace* socket total (CPU + DRAM + SoC) where
  present, else the *CPU* rail — never both, since the rail is inside the total — and never
  the *Module* meter, which includes the GPU and its HBM.

* **NVML is not installed on Jetson Orin**, and that is correct — NVIDIA does not ship it
  there. XPU-TOP falls back to sysfs. On a machine where the NVIDIA kernel driver *is* bound
  but `libnvidia-ml.so.1` is missing (routine inside containers), the card is still listed
  with its name and bus address, and a sub-unit says why the sensors are blank.

* **B100 is deliberately unnamed.** Upstream `pci.ids` carries two conflicting rows both
  annotated "B100" and no NVIDIA-authored table corroborates either, so XPU-TOP prints the
  raw `[10de:xxxx]` rather than guessing.

---

## Requirements

| | |
|---|---|
| **Linux** | Any distro with kernel 6.2+ and glibc 2.38+ · 6.11+ for Intel NPU busy time · 6.14+ for AMD XDNA · `render` group for NPU access · optional `pci.ids` / `hwdata` for PCI marketing names |
| **Ubuntu** | **24.04 and 26.04 LTS**, checked on both. 26.04 (kernel 7.0, g++ 15, clang 21) covers every feature out of the box. 24.04's GA kernel 6.8 has no `amdxdna` or HSMP hwmon and drives neither Battlemage nor Lunar Lake's GPU — install `linux-generic-hwe-24.04` (now 7.0). One binary runs on both releases (it needs glibc 2.38, so not 22.04). 26.04's `sudo-rs` is fine; `sudo -E` is ignored there |
| **Windows** | 10 / 11 · elevated prompt improves GPU Engine counter availability |
| **NVIDIA** | Optional. Any driver with `libnvidia-ml.so.1` / `nvml.dll` — no CUDA toolkit needed. Absent is fine; NVIDIA columns are simply not shown |
| **Architecture** | x86-64 and aarch64. ARM64 is what DGX Spark, Jetson Thor and Jetson Orin run; the x86-only CPUID paths compile out cleanly there |
| **Build** | g++ 11+ (tested 13 and 15), clang 21, or MSVC 2019+ · C++17 (also builds as C++20) · no external libraries |

---

## What it found — AERO.X

![AERO.X results](docs/images/results.png)

XPU-TOP is not the product. It is the instrument we needed before we could build the product.

**AERO.X** is our inference engine for edge deployment — the runtime under our robots'
language and vision stack. It is not released yet. And the speedups in it did not come from a
clever kernel; they came from finally being able to see where the time went across engines,
in one time-aligned view.

Measured on an **Intel Arc Pro B70**, against `openvino_genai` continuous-batching greedy:

| Configuration | tok/s | vs. baseline |
|---|---:|---:|
| `openvino_genai` CB greedy (baseline) | 31.0 | 1.00× |
| Pure greedy decode | 24–26 | 0.8× |
| **AERO.X** — no draft model | **43.6** | **1.41×** |
| **AERO.X** — 128-token context | **143.1** | **4.62×** |
| **AERO.X** — 16,384-token context | **141.3** | **4.56×** |
| **AERO.X** — 65,536-token context | **129.3** | **4.17×** |

Two things worth pulling out. **1.41× with no draft model at all** — that is not speculative
decoding doing the work, that is scheduling and memory movement. And **it holds at long
context**: 4.62× at 128 tokens is a benchmark number, 4.17× at 65,536 tokens is a product.
Context grew 512× and throughput fell 10%.

AERO.X, its methodology and reproduction steps follow when it is ready. The numbers are here
now because they are the argument for why the measurement layer was worth open-sourcing first.

> **XPU-TOP is the instrument. AERO.X is what the instrument found.**

---

## About Circulus

<img src="docs/images/linkedin-card.png" width="420" align="right" alt="XPU-TOP" />

[**Circulus**](https://circul.us) builds the brain of robots — on-device AI stacks that let
machines see, hear and decide without a cloud round-trip.

Our runtime deliberately splits work across the whole chip: **vision and real-time
perception on the NPU, language models on the GPU**, control and orchestration on the CPU.
We ship that stack on [**pibo**](https://pibo.circul.us), our companion robot, in Seoul city
care robots and food-manufacturing robots, and in **Manserro**, a K-humanoid built with
Mandaro and Roboworks.

We ship on Intel, develop on NVIDIA, and keep AMD as a live second path. We are not neutral
because we are diplomatic — we are neutral because our bill of materials is. Tuning the
NPU/GPU/CPU split is a daily engineering problem here, and we could not see it. XPU-TOP is
the instrument we built for ourselves, cleaned up and opened.

**If you build silicon, a runtime or a driver for the edge:** we will test on your hardware,
publish what we find with the same schema we publish everyone else's, and tell you plainly
what our robots need that your platform does not do yet. We already maintain that list for
three vendors.

**If you are building Physical AI:** issues and PRs welcome. Reports from Panther Lake,
Battlemage, Strix Point, Radeon RX 9000, RTX 50-series, DGX Spark and Jetson Thor systems
are especially useful — that is hardware we either cannot reach or have not stressed the way
you have.

<br clear="right" />

---

## Releases

See [CHANGELOG.md](CHANGELOG.md). Current release: **v0.6.5** — a Windows review (engine busy, clocks, NPU rows, APU
classification, ARM64 installer) and the latest kernel fixes. v0.6.4 added AMD CPU watts
without root on Ryzen APUs and the full unprivileged detail set for Radeon and NVIDIA GPUs. v0.6.3 added installers for Linux and
Windows, and fixes for the
latest kernel, driver and silicon releases (Linux 7.3 / 7.4, NVIDIA 620 / CUDA 13.5, Zen 6,
Panther Lake-H, Crescent Island). v0.6.2 was a second review pass across
Intel, AMD and NVIDIA, Ubuntu 26.04 support, and the v0.6.1 audit against the latest silicon.
v0.6.0 added AMD and NVIDIA support, aarch64, and a responsive table.

---

## License

Apache License 2.0 — see [LICENSE](LICENSE).

Copyright 2026 Circulus Inc
