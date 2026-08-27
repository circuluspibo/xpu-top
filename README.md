<div align="center">

![XPU-TOP](docs/images/hero.png)

# XPU-TOP

**One table for every accelerator in the machine — Intel, AMD and NVIDIA; CPU, iGPU, dGPU and NPU; x86 and ARM; Linux and Windows.**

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

OpenVINO can run one model across **CPU, GPU and NPU** — `AUTO`, `HETERO` and `MULTI` will
happily spread a single inference graph over all three. That flexibility is the whole point
of the Intel platform.

Watching it work was another story:

![Tool fragmentation](docs/images/tool-fragmentation.png)

- `top` / `htop` — CPU only, and blind to P-core vs E-core scheduling
- `intel_gpu_top` — GPU engines only, Linux only
- `xpu-smi` — built for data-centre GPUs; on client Arc, `GPU-Util`, `Temp` and `Fan`
  come back `N/A` and process enumeration returns `ZE_RESULT_ERROR_UNSUPPORTED_FEATURE`
- NPU — no official CLI at all; community scripts read one sysfs counter
- Windows Task Manager — shows everything, exports nothing, and has no CLI

So: three terminals, a GUI, no shared units, no shared schema, and no way to log a run.

The same problem shows up the moment a machine is not all one vendor. A workstation with a
Ryzen, a Radeon and an RTX card needs three tools. A DGX Spark needs a fourth. And when a
robot has an Intel NPU doing perception and an NVIDIA GPU doing language models, there is
no single place to watch both.

**XPU-TOP is one binary that reports every engine with one schema, on both operating
systems.** No `intel_gpu_top`, no `xpu-smi`, no `nvidia-smi`, no Level Zero runtime, no
ROCm, no CUDA toolkit — it reads the interfaces the kernel and the OS already ship, and
loads NVML at run time only if it happens to be there.

---

## Quick start

```bash
git clone https://github.com/circuluspibo/xpu-top.git
cd xpu-top && ./build.sh          # -> ./xpu-top
sudo ./xpu-top                    # one snapshot; sudo unlocks RAPL watts
sudo ./xpu-top -l                 # live view, refreshed every second
```

**Windows** — from an *x64 Native Tools Command Prompt*, or with MinGW-w64 on `PATH`:

```bat
build.bat                         :: -> xpu-top.exe
```

No package manager, no submodules, no SDK. One `.cpp` file, C++17, ~3,300 lines.

---

## What it looks like

![Terminal output](docs/images/terminal.png)

```
+---------------------------------------------------------------------------------------------+
| XPU-TOP 0.6.0             Linux - xe 1.1.0                                Level Zero 1.28.6 |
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
| **Integrated graphics** | `i915`, `xe` — through Panther Lake (Core Ultra series 3) | `amdgpu` (Radeon 6xxM–8xxM, 890M) | GB10 (DGX Spark), Jetson Thor, Jetson Orin |
| **Discrete GPU** | Arc, Arc Pro, Battlemage (`xe`) | Radeon RX 7000 / 9000, Radeon PRO, **Radeon AI PRO R9700** | GeForce RTX (incl. 50-series), RTX PRO Blackwell, datacenter A / H / B-series |
| **NPU** | AI Boost (`intel_vpu`) — full utilization | Ryzen AI XDNA (`amdxdna`) — identity and firmware; utilization pending | — (the GPU is the accelerator) |
| **Compute runtime** | Level Zero (loader / GPU / NPU sonames) | ROCm release, from `/opt/rocm/.info/version` | CUDA driver version, from NVML |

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

1. The installed `/usr/share/hwdata/pci.ids`, when it returns something model-specific
2. **Built-in table** — generated from upstream `pci.ids`, covering consumer and
   professional parts back to Haswell / GCN / Fermi: Arc, Iris Xe, UHD, Radeon RX, Radeon
   PRO, Instinct, GeForce, RTX PRO, Tesla — and the newest silicon besides
3. **Curated** — the handful of rows upstream still records as a bare "Intel Graphics"
4. `Intel Graphics [8086:xxxx]` as a last resort — please open an issue with the ID

The built-in table matters because the shipped `pci.ids` is routinely a year behind: a
March 2025 copy has no entry at all for an Arc Pro B70, a Radeon AI PRO R9700, an RTX 5090,
a GB10 or a Jetson Thor.

CPU names need no table — they come from `/proc/cpuinfo` on Linux and the registry on
Windows, so every Core, Core Ultra, Xeon, Ryzen, Threadripper and EPYC reports correctly.

### AMD example

![AMD output](docs/images/terminal-amd.png)

```
+---------------------------------------------------------------------------------------------+
| XPU-TOP 0.6.0             Linux - amdgpu 3.61.0                                  ROCm 6.4.1 |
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
|   0  AMD Ryzen AI NPU (XDNA2)           NPU |    N/A /      N/A MHz |    N/A /      N/A MiB |
|       N/A              N/A /          N/A   | [        N/A        ] |  N/A  amdxdna         |
+---------------------------------------------+-----------------------+-----------------------+
```

Full sample: [`docs/sample-output-amd.txt`](docs/sample-output-amd.txt)

On AMD the `amdgpu` driver is unusually generous: `gpu_busy_percent`, VRAM, clocks, power,
power cap, per-sensor temperatures and fan RPM are **all world-readable** — no root needed
for anything except CPU package power. That is a nicer surface than Intel offers.

Four AMD-specific notes:

* **Zen 5 vs Zen 5c.** Linux exposes the core type only through root-only debugfs, so
  XPU-TOP reads `CPUID` leaf `0x80000026` directly with the thread pinned to each core —
  the same source the kernel itself uses. Dense `Zen*c` cores are grouped under the E-core
  label; they are the same ISA as Zen 5, just lower-clocked with less L3.
* **Idle clock accuracy.** `amd-pstate` implements no `.get`, so `scaling_cur_freq` silently
  reports the nominal TSC clock on an idle core. XPU-TOP prefers `cpuinfo_avg_freq`, which
  returns an error rather than a wrong-but-plausible number.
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
  `/opt/rocm/.info/version` instead (plus `$ROCM_PATH`, `/opt/rocm-*/`, and the
  `librocm-core.so.1.0.N` soname for distro-native packages that ship no `.info` directory).
  This is the one place where the NVIDIA and AMD paths differ on purpose:
  `nvmlSystemGetCudaDriverVersion` touches no GPU at all, so NVIDIA *may* be `dlopen`ed.


### NVIDIA example

A workstation with a Ryzen CPU and two NVIDIA cards, and a DGX Spark — the same schema for
both. (Layout is real; the readings below are illustrative.)

```
+---------------------------------------------------------------------------------------------+
| XPU-TOP 0.6.0             Linux - nvidia 580.95.05                                CUDA 13.0 |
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
`/sys/devices/cpu_core/cpus` and `cpu_atom/cpus` on Linux, `EfficiencyClass` on Windows.
Atom cores with no L3 cache are the off-ring LP-E island on Meteor / Arrow / Lunar Lake.

### Per-engine GPU breakdown

On Intel, `i915` and `xe` each register a perf PMU that counts busy nanoseconds per engine —
the same source `intel_gpu_top` reads. XPU-TOP discovers the PMU and its events at runtime
and uses only counters whose `.unit` is `ns`, so an unfamiliar event is skipped rather than
misread:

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
| CPU clock cur / max | `cpufreq/scaling_cur_freq`, `cpuinfo_max_freq` | `CallNtPowerInformation` × `% Processor Performance` |
| CPU core type | `cpu_core` / `cpu_atom` sysfs; no L3 ⇒ LP-E | `GetLogicalProcessorInformationEx` → `EfficiencyClass` |
| CPU power | RAPL `energy_uj` (**root**), else the perf `power/energy-pkg/` PMU | N/A |
| CPU power cap | RAPL `constraint_0_power_limit_uw` (no root) | N/A |
| CPU temp | hwmon `coretemp` / thermal zone | PDH `\Thermal Zone Information\Temperature` (Kelvin) |
| GPU util | `xe` gtidle / `i915` rc6 residency delta | PDH `\GPU Engine` grouped by LUID |
| GPU clock | `freq0/act_freq` (xe), `rps_act_freq_mhz` (i915) | D3DKMT `KMTQAITYPE_NODEPERFDATA` |
| GPU memory total | `DRM_IOCTL_XE_DEVICE_QUERY` / `DRM_IOCTL_I915_QUERY` on the render node | `\GPU Adapter Memory` + DXGI totals |
| GPU memory used | same ioctl — **needs `CAP_PERFMON`** | `\GPU Adapter Memory` |
| GPU temp / fan | card `hwmon` | D3DKMT `KMTQAITYPE_ADAPTERPERFDATA` |
| GPU power | dGPU: card `hwmon`. iGPU: RAPL `uncore` (PP1), else perf `power/energy-gpu/` | **no public API** — Windows exposes % of TDP only |
| GPU power cap | dGPU: `hwmon` `power1_max` (`0` = *disabled*, not 0 W). iGPU: `uncore` `constraint_0_power_limit_uw` | N/A |
| NPU util | `npu_busy_time_us` (µs); falls back to `power/runtime_active_time` (ms) | `\GPU Engine` LUID owned by no DXGI adapter (MCDM) |
| NPU clock cur / max | ivpu `npu_current_frequency_mhz` / `hw_max_freq`, plus `hw_min_freq` and `hw_efficient_freq` | N/A |
| NPU memory used | ivpu `npu_memory_utilization` (bytes resident) | `\GPU Adapter Memory` by LUID |
| NPU power | **impossible** — see below | **impossible** |
| Driver / firmware | `DRM_IOCTL_VERSION`, `/sys/module/intel_vpu/version`, debugfs `guc_info` | D3DKMT `UMD_DRIVER_VERSION`, device class registry |
| Level Zero | `libze_loader` / `libze_intel_gpu` / `libze_intel_npu` sonames | `ze_loader.dll` VERSIONINFO |
| **GPU per-engine busy** | `i915` / `xe` perf PMU (`rcs0-busy`, `vcs0-busy`, …), unit-gated to `ns` | PDH `\GPU Engine` by `engtype` |
| **AMD GPU util** | `amdgpu` `gpu_busy_percent`, `mem_busy_percent`, `pcie_bw` | PDH `\GPU Engine` (vendor-neutral) |
| **AMD GPU memory** | `mem_info_vram_*`; `mem_info_gtt_*` on an APU | `\GPU Adapter Memory` + DXGI |
| **AMD GPU clock** | hwmon `freq1_input`, peak from `pp_dpm_sclk` | D3DKMT `NODEPERFDATA` |
| **AMD GPU power / cap** | hwmon `power1_average` / `power1_cap` | N/A |
| **AMD GPU temp / fan** | hwmon `temp*_label` (edge / junction / mem), `fan1_input` | D3DKMT `ADAPTERPERFDATA` |
| **AMD CPU temp** | `k10temp`, preferring `Tdie` over `Tctl` | PDH Thermal Zone |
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

* **VRAM *used* needs `CAP_PERFMON`.** Mainline has no sysfs path for Intel VRAM at all, so
  XPU-TOP queries the driver directly. The *total* works unprivileged; both `xe` and `i915`
  gate the *used* figure on `CAP_PERFMON`, so run as root to see it. A sub-unit row says so
  when it is missing.

* **New GPUs may show as "Intel Graphics"** if your `/usr/share/hwdata/pci.ids` predates the
  silicon. XPU-TOP carries a built-in table generated from a current upstream `pci.ids`, so
  an Arc Pro B70 (`8086:e223`) or an RTX 5090 (`10de:2b85`) is named correctly even on an
  old system copy. Newer parts still fall back to `Intel Graphics [8086:xxxx]` — please open
  an issue with the ID.

* **Grace CPU power is not available on DGX Spark.** NVIDIA has stated there is no method to
  monitor GB10 CPU power and no plan to expose the rails, so the field is `N/A`. Server
  Grace (GH200 / GB200) *does* have an ACPI power meter and XPU-TOP reads it — selecting the
  CPU rail by `power1_oem_info` and summing across sockets, and rejecting a meter labelled
  "Module", which on GH200 includes the GPU and its HBM.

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
| **Linux** | Any distro with kernel 6.2+ · 6.10+ for Intel NPU · 6.14+ for AMD XDNA · `render` group for NPU access · optional `hwdata` for PCI marketing names |
| **Windows** | 10 / 11 · elevated prompt improves GPU Engine counter availability |
| **NVIDIA** | Optional. Any driver with `libnvidia-ml.so.1` / `nvml.dll` — no CUDA toolkit needed. Absent is fine; NVIDIA columns are simply not shown |
| **Architecture** | x86-64 and aarch64. ARM64 is what DGX Spark, Jetson Thor and Jetson Orin run; the x86-only CPUID paths compile out cleanly there |
| **Build** | g++ 11+ or MSVC 2019+ · C++17 · no external libraries |

---

## About Circulus

<img src="docs/images/linkedin-card.png" width="420" align="right" alt="XPU-TOP" />

[**Circulus**](https://circul.us) builds the brain of robots — on-device AI stacks that let
machines see, hear and decide without a cloud round-trip.

Our runtime deliberately splits work across the whole chip: **vision and real-time
perception on the NPU, language models on the GPU**, control and orchestration on the CPU.
We ship that stack on [**pibo**](https://pibo.circul.us), our companion robot, in Seoul city
care robots and food-manufacturing robots, and in **Manserro**, a K-humanoid built with
Mandaro and Roboworks. We work with Intel on next-generation physical-AI platforms.

Tuning that NPU/GPU/CPU split is a daily engineering problem for us, and we could not see
it. XPU-TOP is the instrument we built for ourselves, cleaned up and opened.

If you are building on-device or physical AI on Intel silicon, we would like to hear from
you — issues and PRs welcome.

<br clear="right" />

---

## License

Apache License 2.0 — see [LICENSE](LICENSE).

Copyright 2026 Circulus Inc
