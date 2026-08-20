<div align="center">

![XPU-TOP](docs/images/hero.png)

# XPU-TOP

**`nvidia-smi` for Intel XPUs — CPU, iGPU, dGPU and NPU in one table.**

[![License](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/platform-Ubuntu%2024.04%20%7C%20Windows%2010%2F11-lightgrey.svg)]()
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

**XPU-TOP is one binary that reports every engine with one schema, on both operating
systems.** No `intel_gpu_top`, no `xpu-smi`, no Level Zero runtime required — it reads the
interfaces the kernel and the OS already ship.

---

## Quick start

```bash
git clone https://github.com/circuluspibo/xpu-top.git
cd xpu-top && ./build.sh          # -> ./xpu-top
sudo ./xpu-top                    # sudo unlocks RAPL watts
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
| XPU-TOP 0.2.0         Devices : 5                                       Level Zero : 1.28.6 |
| Linux / Ubuntu 25.10 / kernel 6.17.0-41-generic                 Copyright 2026 Circulus Inc |
|---------------------------------------------+-----------------------+-----------------------|
| Idx  Name                               Type|Clk Cur /  Clk Max MHz |Mem Use /  Mem Tot MiB |
|      Temp        Power:Use /          Cap   |      Utilization      |  Util%   Driver       |
|=============================================+=======================+=======================|
|   0  Intel Core Ultra 7 265K            CPU |   2470 /     5600 MHz |  12095 /    62713 MiB |
|       56C            30.8W /       250.0W   | [###----------------] |    14%   intel_pstate |
|   P-core     x8    util    16%    clock   2715 /   5600 MHz                                 |
|   E-core     x12   util     6%    clock   2508 /   4600 MHz                                 |
+---------------------------------------------+-----------------------+-----------------------+
|   0  Intel Arc Pro B70                  GPU |    400 /     2800 MHz |     25 /    32656 MiB |
|       56C            45.9W /       230.0W   | [-------------------] |     0%   xe           |
+---------------------------------------------+-----------------------+-----------------------+
|   1  Intel Arrow Lake-S Graphics        GPU |    525 /     2000 MHz |    N/A /      N/A MiB |
|       56C             1.1W /        15.0W   | [######-------------] |    32%   i915         |
+---------------------------------------------+-----------------------+-----------------------+
|   2  Intel Arc Pro B70                  GPU |    400 /     2800 MHz |     25 /    32656 MiB |
|       57C            46.7W /       230.0W   | [-------------------] |     0%   xe           |
+---------------------------------------------+-----------------------+-----------------------+
|   0  Intel Arrow Lake NPU               NPU |   1533 /     1600 MHz |    412 /      N/A MiB |
|       N/A              N/A /          N/A   | [########-----------] |    43%   intel_vpu    |
+---------------------------------------------+-----------------------+-----------------------+
```

Full sample: [`docs/sample-output.txt`](docs/sample-output.txt) ·
with `-d`: [`docs/sample-output-detail.txt`](docs/sample-output-detail.txt)

---

## What you can monitor

![What you can monitor](docs/images/capabilities.png)

| | CPU | Integrated graphics | Discrete GPU | NPU |
|---|:--:|:--:|:--:|:--:|
| **Utilization** — how busy it is | ● | ● | ● | ● |
| **Clock speed** — current and maximum | ● | ● | ● | ● |
| **Memory** — in use and total | ● | — | ● | ● |
| **Power draw** — watts | ◐ | ◐ | ◐ | — |
| **Power limit** — the cap it may reach | ● | ● | ● | — |
| **Temperature** | ● | — | ● | — |
| **Core breakdown** — P / E / low-power | ● | — | — | — |
| **Driver and firmware versions** | ● | ● | ● | ● |

● available &nbsp;·&nbsp; ◐ needs root / administrator &nbsp;·&nbsp; — the hardware has no sensor for it

Anything unavailable shows as `N/A`. XPU-TOP never substitutes a nearby sensor or scales a
percentage into a plausible-looking wattage — an `N/A` you can trust is worth more than a
number you can't.

---

## Logging a run

![CSV and JSON output](docs/images/output-formats.png)

A live table is for you. A benchmark needs a file.

```bash
xpu-top -f csv -o run.csv          # one row per device, per sample
xpu-top -f json | your_dashboard   # one object per sample
```

Both are flushed every sample, so they work through pipes and `tail -f`. Start XPU-TOP, run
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

### Streams, not screenshots

```bash
xpu-top -f csv -o run.csv         # 31 columns, flushed every sample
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
  -n, --count N        Take N samples, then exit
      --once           Shorthand for --count 1
  -f, --format FMT     table (default) | csv | json
  -o, --output FILE    Write to FILE (append) instead of stdout
      --no-header      CSV: suppress the header line
      --no-subunits    table: hide the per-core grid and sub-unit table
  -d, --versions       table: add the driver / firmware / Level Zero detail block
      --no-versions    table: reduce the header to a single line
      --pretty         json: pretty-print instead of one object per line
      --color          Colorize the utilization bars
      --no-clear       table: do not clear the screen between samples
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

JSON adds a top-level `versions` object, a per-device `core_classes` array, and a
`subunits` array (GPU tiles and engines, RAPL power domains, NPU nodes).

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

* **Windows GPU watts do not exist publicly.** `D3DKMT_ADAPTER_PERFDATA.Power` is tenths
  of a percent of TDP, not watts. XPU-TOP reports it as a sub-unit row rather than faking
  a number into the power column.

* **Integrated GPUs have no temperature sensor of their own.** XPU-TOP does not borrow the
  CPU package temperature — on a tiled part like Meteor Lake they are different silicon.

* **Windows does not report watts.** Per-device power is `N/A` there; it is a platform
  limitation, not something a future release will fix.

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

* **`xe 1.1.0` is not a build number.** It is the DRM uAPI version, constant per driver;
  in-tree Linux drivers have no vendor version string.

* **VRAM *used* needs `CAP_PERFMON`.** Mainline has no sysfs path for Intel VRAM at all, so
  XPU-TOP queries the driver directly. The *total* works unprivileged; both `xe` and `i915`
  gate the *used* figure on `CAP_PERFMON`, so run as root to see it. A sub-unit row says so
  when it is missing.

* **New GPUs may show as "Intel Graphics"** if your `/usr/share/hwdata/pci.ids` predates the
  silicon. XPU-TOP carries a small built-in table for recent Arc / Battlemage / Core Ultra
  parts, so an Arc Pro B70 (`8086:e223`) is named correctly even on an old `pci.ids`. Newer
  parts still fall back to `Intel Graphics [8086:xxxx]` — please open an issue with the ID.

---

## Requirements

| | |
|---|---|
| **Linux** | Ubuntu 24.04+, Fedora, RHEL 9+ or any distro with kernel 6.2+ · kernel 6.10+ for NPU utilization (`ivpu`) · `render` group for NPU access · optional `hwdata` for PCI marketing names |
| **Windows** | 10 / 11 · elevated prompt improves GPU Engine counter availability |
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
