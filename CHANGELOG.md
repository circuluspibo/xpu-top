# Changelog

All notable changes to XPU-TOP. This project follows [Semantic Versioning](https://semver.org/).

---

## [0.6.5] — 2026-12

**A Windows review, and the latest kernel fixes.**

### Fixed — Windows, wrong numbers

- **GPU engine busy was summed across engines of one type.** Two half-busy video decoders (or
  NVIDIA's several copy engines) read 100 %. Busy is now summed over processes per *physical*
  engine and the busiest engine of each type is shown — Task Manager's arithmetic.
- **"Clk Max" was the base clock.** `PROCESSOR_POWER_INFORMATION.MaxMhz` is the nominal clock
  (Task Manager's "Base speed"), so a 5.7 GHz part read "3700 max", and the code then raised
  "max" to the current clock. Windows has no public max-turbo interface: Clk Max is N/A, the base
  clock is listed as a sub-unit and is only used to scale the current clock.
- **An ACPI thermal zone was shown as the CPU temperature.** `_TZ` zones are whatever the firmware
  wired up — often a fixed 27.8 °C, a skin or a chassis sensor. They are listed by name and never
  used as the CPU die temperature.
- **The system power meter was put on the CPU row** and could be double-counted with its
  `_Total` instance. It is now a whole-machine sub-unit only.
- **AMD APUs counted as discrete GPUs.** Strix Halo's carveout (up to 96 GB of "dedicated"
  memory) passed the >1 GiB rule. Known APU device IDs and the D3DKMT hybrid-integrated flag now
  mark them integrated, so the header describes the real dGPU.

### Fixed — Windows, missing or unstable rows

- **NPUs no longer vanish when idle.** An MCDM device appears in `\GPU Engine` only while a
  process holds it; `\GPU Adapter Memory` is scanned too. A memory-only device must report the
  D3DKMT compute-only flag, so a virtual display is never taken for an NPU.
- **Each NPU is named from its own adapter** (D3DKMT registry info), not the first Compute
  Accelerator key, so Intel, AMD and Qualcomm NPUs get their own names.
- **NVIDIA GPUs in TCC / compute-only mode** (invisible to DXGI) now get their own NVML rows instead
  of disappearing or being taken for an NPU.
- An all-zero bus address on a non-PCI iGPU (Snapdragon Adreno) is no longer printed.

### Windows installer and build

- **ARM64 Windows** (Snapdragon X, NVIDIA N1X): `install.ps1` builds a native ARM64 binary with
  `vcvarsarm64` or MSYS2 `clang++`, so an ARM64 `nvml.dll` can be loaded. The source also
  syntax-checks clean for `aarch64-w64-mingw32`.
- The user PATH is read and written raw (`REG_EXPAND_SZ`), so entries like `%USERPROFILE%\...` are
  no longer frozen; running programs are notified of the change.
- The uninstaller no longer closes the PowerShell window in the one-line install (`return`, not
  `exit`). TLS 1.2 is enabled and the PS 5.1 progress bar is off, so downloads are fast on old
  Windows 10 builds.
- `build.bat` links MinGW builds `-static`, like the installer.
- 32-bit builds no longer shift past the width of the affinity mask.

### Fixed — Linux

- **xe power limits 8× too high** (Battlemage, Crescent Island; kernel 6.17 to 7.4-rc5, fixed by
  6126421f7b24): a limit above 1.5× the board's rated maximum, or above 1 kW where that is hidden,
  is shown as N/A with a note.
- **xe temperature channels:** a reading of 0 °C or below is invalid and dropped (Battlemage
  reports 0 for absent channels); the memory-controller sensor is shown from 7.4 only, where four
  decode fixes landed.
- **NVML field values:** one spare entry after the requested ones — drivers 580.178 and 595.91 can
  write one past the count.

### Names

- GeForce RTX 4090 Ti (`2682`); `3041` is *VR NVL72 / NVL4* (pci.ids 2026.12.10).

---

## [0.6.4] — 2026-11

**More from AMD and NVIDIA, without root.**

### Changed

- **`install.sh` grants `CAP_PERFMON` by default** (asking for sudo once), so CPU watts, the Intel
  engine view and VRAM *used* work for a normal user from the first run. `--no-perfmon` opts out;
  every failure in this step is a warning, never an abort, and a `nosuid` install directory is
  detected and reported. `setcap` is installed if missing.

### Added — AMD

- **CPU watts without root on Ryzen APUs.** The SMU's `gpu_metrics` table is world-readable.
  On Ryzen AI 300, Strix Halo (Ryzen AI Max) and Krackan (format 3.0) the CPU row now takes
  `average_apu_power` — the APU package: cores, GPU, NPU and SoC, the scope of Intel's RAPL
  package — whenever RAPL is closed, with `average_all_core_power` (cores only, a firmware
  estimate) on its own line. The "needs root" warning is not shown when watts are on screen.
  `average_sys_power` is deliberately not used: it is a u16 in mW and cannot exceed 65.5 W.
- **gpu_metrics 2.1** (Phoenix, Hawk Point, Rembrandt): per-core temperatures and the sum of
  per-core power, no root. Offset 46 (named "gfx power", really the VDDCR_VDD rail) is not read.
- **Radeon detail, all world-readable:** VBIOS version (firmware field), memory clock
  (`freq2_input`), core voltage (`in0_input`), power-limit range (`power1_cap_min/max`), fan
  maximum, video-engine busy (`vcn_busy_percent`, Strix Halo and RDNA4), current PCIe link
  (the `*` line of `pp_dpm_pcie`), VRAM vendor.
- **Per-CCD temperatures** from k10temp (Tccd1–16) on Ryzen 7000/9000, Threadripper and EPYC, on
  one line. The temperature scan now reaches temp18 instead of temp8.
- **Strix Halo iGPU** is named *Radeon 8050S / 8060S*.

### Fixed — wrong number

- **Socket power on gpu_metrics 2.1 APUs wrapped at 65.5 W.** Phoenix, Hawk Point, Rembrandt and
  the Raphael / Granite Ridge desktop iGPU carry socket power as a 16-bit mW field, so an 8700G at
  80 W read 14 W on the "socket power" line. That line is no longer shown on those parts.

### Added — NVIDIA (all unprivileged NVML reads; any one may be N/A)

- VBIOS version (firmware field); architecture, CUDA cores and memory-bus width.
- P-state and the active clock-event reasons (power cap, HW slowdown, SW / HW thermal, power
  brake, sync boost, idle …), masked by what the GPU supports.
- Interval-average power from the energy counter (Δ mJ / Δ t), primed at start so a one-shot
  run has it too; a counter that went backwards gives N/A.
- Power-limit default and range; slowdown and shutdown temperatures (absolute values only — the
  T.Limit field values are offsets and are not used).
- Memory temperature (HBM parts), Grace module power (CPU + GPU + memory), PCIe link generation
  and width, PCIe traffic from the byte counters, encoder / decoder / JPEG / OFA busy, every fan,
  ECC volatile uncorrected count and remapped rows.
- Field values are read with the 40-byte `nvmlFieldValue_t` layout checked against nvml.h 13.5,
  and every entry's own return code is honoured.

---

## [0.6.3] — 2026-11

**Install it once, run it anywhere — and keep up with Linux 7.3 / 7.4, NVIDIA 620 and Zen 6.**

### Added — installers

- **`install.sh` (Linux, x86-64 and aarch64).** Builds on the target machine — so the binary matches
  its glibc — and installs to `~/.local/bin` (user) or `/usr/local/bin` (root / `--system`), or
  `--prefix DIR`. Installs `g++` through apt, dnf, yum, zypper, pacman, apk or xbps when no compiler
  is present; links with or without `-ldl` so glibc older and newer than 2.34 both work; adds the
  directory to `PATH` in `.profile` / `.bashrc` / `.zshrc` / fish when needed. Runs straight from
  GitHub (`curl -fsSL …/install.sh | bash`), fetching the source itself. `--perfmon` grants the
  binary `CAP_PERFMON` so perf-based watts, the Intel engine view and VRAM *used* work without
  sudo; `--uninstall` removes the binary and the PATH lines.
- **`install.ps1` / `install.bat` (Windows 10 / 11).** No admin rights. Finds Visual Studio / Build
  Tools through `vswhere`, else `cl.exe` or MinGW-w64 `g++` (linked `-static`), installs to
  `%LOCALAPPDATA%\Programs\xpu-top` and adds it to the user `PATH`. `-Uninstall` reverses it.

- **The "power needs root" warning names the narrow fix.** CPU watts without root come from the perf
  `power` PMU, which on Ubuntu (perf_event_paranoid 4) needs `CAP_PERFMON`; the warning and the
  installer now point to `setcap cap_perfmon+ep` / `install.sh --perfmon` first.

### Fixed — wrong numbers

- **Perf-PMU watts read N× too high on Linux 7.0 – 7.4-rc2.** Kernel commit 525e0064f3d8 made the
  powercap-registered `power` PMU — Panther Lake, Wildcat Lake and every TPMI Xeon — list every CPU
  of the package in `cpumask` (reverted by a74c332aaf46, Cc stable). 0.6.2 opened one counter per
  listed CPU and summed them: ~16× package power on a Panther Lake laptop, on Ubuntu 26.04's 7.0
  kernel included. Counters are now opened once per (package, die), from the CPU topology; if
  that cannot be read the counter is not used.
- **Zen 6 max clock was a placeholder.** Linux 7.4 hands amd-pstate hardcoded maxima for every Zen 6
  client SKU — 5025 / 3524 / 2399 MHz for P / E / LP cores, "temporary hardcoded values" per the
  commit — so a lower SKU read the flagship's clock. Those exact values on a Zen 6 part are N/A,
  with a sub-unit line saying why.
- **NVML MPS-domain enumeration (CUDA 13.5).** With `NVML_MPS_DEVICE_ENUMERATION=1` NVML lists MPS
  locality domains, each with its own slice of memory under the card's PCI address — a slice would
  have printed as the card's VRAM. The variable is cleared before NVML starts, and any two handles
  sharing a PCI address get N/A memory and utilization.
- **Invalid package temperature.** Linux 7.4 coretemp (f63aaa529cbc, Cc stable) returns "no data"
  when the hardware marks a reading invalid, instead of a low plausible value. That is shown as N/A
  with a note, and no other thermal zone is substituted.
- **Hygon CPU temperature.** `k10temp` dropped Hygon as unusable (08e6615c909b, Cc stable); an older
  kernel that still binds it is ignored.

### Added — hardware

- **Jetson Thor GPU clocks and power.** NVML on JetPack 7 reports them as unsupported; they now come
  from the GPC devfreq node and the module's `VDD_GPU` rail ("power consumed by GPU"), only where
  NVML left the field empty.
- **Intel:** Panther Lake-H `b0a1` (Linux 7.4); Crescent Island `6751`, `6754`–`6756`
  (compute-runtime); `e209` is *Arc B580*, as Intel's compute-runtime names it.
- **AMD:** Radeon 660M / 680M (`1681`, previously "680M" on 660M parts), Phoenix 740M–780M
  (`15bf`, `15c8`), Hawk Point (`1900`, `1901`), Krackan 2 820M / 840M (`1902`, now upstream);
  XDNA AIE4 functions `17f1` / `1b0a`; Gorgon Halo NPU is named by the driver (Linux 7.4).
- **NVIDIA:** RTX PRO 5500 Blackwell Workstation Edition, GeForce RTX 5070 SUPER, VR NVL72 (`3041`),
  GR100 `307f`, GB20B `2e02` (also treated as unified memory). `31c3` stays *GB300*: upstream's
  "GB300-252" is one subsystem only.

### Checked, no change needed

Linux 7.3 (released 2026-10-18) and 7.4-rc2: no xe, i915, ivpu or amdxdna sysfs renames; AMD APUs
still publish `gpu_metrics` 3.0 (SMU 14 and 15); Level Zero loader 1.36 keeps `.so.1`; NVML 13.5
(driver 620) removes nothing and the structs are unchanged; ROCm 10.1 keeps the `core-X.Y` layout.

---

## [0.6.2] — 2026-10

**A second review pass — Intel, AMD and NVIDIA — and Ubuntu 26.04.**

Three independent reviews re-checked every data source against Linux 6.8 (Ubuntu 24.04 GA),
6.17 and 7.0 (24.04 HWE, 26.04) and master v7.3-rc7, against nvidia-ml-py 13.615.71 and the
580 / 595 / 615 driver packages in the Ubuntu archives, and against upstream `pci.ids`
2026.10.14. The fixes were then reviewed again. Twelve places could print a plausible number
that was wrong; those come first.

### Fixed — wrong numbers

- **Grace CPU power counted the CPU rail twice.** "Grace Power Socket N" (the socket total)
  *contains* "CPU Power Socket N", and both were summed — about 150 W for a 100 W socket. The
  meters are now two buckets, never added together: the socket total where it covers every
  socket, otherwise the CPU rail, labelled with which one it is.
- **Jetson INA3221 invented a rail.** Channels 4–7 are shunt voltages (µV) and a summed
  current, so `in4 × curr4` printed a plausible ~20 W "ch4" and fed the board total. Only
  channels 1–3 (INA3221) and channel 1 (INA219/226/238) are rails.
- **AGX Orin rails shared with the SoC or the CV engines were claimed.** `VDD_GPU_SOC` was the
  GPU's power and `VDD_CPU_CV` the CPU's; both feed more than that. They are now shown,
  labelled, and claimed by neither. The board line is *module input* on AGX Orin
  (`VDD_GPU_SOC + VDD_CPU_CV + VIN_SYS_5V0`, without the nested `VDDQ` rail) and *sum of
  monitored rails* elsewhere, never "board total". Rails are read on a Tegra device tree only.
- **Any NVML `NOT_SUPPORTED` memory answer gave the GPU the host's RAM.** NVML documents that
  answer for integrated GPUs; MIG, vGPU or a future driver can return it too. The unified-memory
  substitution is now limited to GB10 / GB20B (DGX Spark and partner boxes, N1X) and GB10B
  (Jetson Thor), by device ID; anything else shows N/A.
- **AMD NPU "utilization" was device-awake time.** On Phoenix / Hawk Point, or wherever the
  APU table is unreadable, the runtime-PM fallback was used — and `amdxdna` keeps the NPU awake
  for 5 s after every job (opening the node woke it on 6.14–6.18). An idle NPU read ~90 %. The
  fallback is never used for `amdxdna`.
- **AMD NPU utilization could be divided by 100.** 0.6.1 rescaled the per-column NPU activity
  when the GFX field looked like centi-percent; the NPU field is 0–100 by the PMFW header and
  the AMD PMF driver. 25 % printed as 0.2 %. No rescaling now; a value above 100 is N/A.
- **Intel GPU clock mixed two GTs and printed a requested clock.** The row averaged the render
  GT with the media GT, and a gated GT contributed its GuC *requested* frequency — 1950 and an
  idle 800 printed 1375 MHz. The row is the primary GT's measured `act_freq` only; a gated GT
  is N/A.
- **Perf-PMU CPU power measured socket 0 only.** The fallback opened one CPU; a two-socket EPYC
  or Xeon read half its power, and that number then blocked the correct HSMP reading. One
  counter per package from the PMU's `cpumask`, summed, all or nothing.
- **Intel NPU on kernel 6.8 put the live clock in the max column.** `CORE_CLOCK_RATE` returned
  the current PLL clock (or 0) before 6.9. It is now queried only for `intel_vpu`, on 6.9+, and
  only when sysfs has no maximum — closing an ivpu fd also wakes the NPU. The same ioctl number
  is `CREATE_HWCTX` on `amdxdna`, which no longer receives it.
- **An Intel dGPU whose own power read failed took the iGPU's.** The RAPL `uncore` fallback is
  for integrated GPUs only.
- **xe energy glitches became watts.** xe returns 0 when its telemetry read fails and keeps a
  32-bit accumulator with no reset handling. A 0 after a non-zero reading, or more than 1.5 kW,
  is discarded and never becomes the next baseline.
- **Deltas spanned a runtime suspend.** gtidle residency and the energy accumulator restart in
  D3cold; a delta across the gap read an idle GT as 52 % busy. Every baseline is dropped when
  `power/runtime_suspended_time` changes — which also catches a suspend and resume that both
  happen between two samples.

### Fixed — behaviour

- **Sleeping GPUs are no longer woken.** Opening an `amdgpu` render node, any `amdgpu` sysfs
  read up to 6.12, and any `xe` ioctl or gtidle read wakes a runtime-suspended card, so
  XPU-TOP kept a hybrid laptop's dGPU awake and reported it as such. `power/runtime_status` is
  read first (it never wakes); a suspended card is shown as *runtime-suspended* and left alone,
  at discovery too — it is identified on the first sample that finds it awake.
- **xe per-engine counters are opt-in: `--engines`.** An open xe engine event holds GT
  forcewake and a runtime-PM reference for the whole run, raising the power and temperature
  being measured. Default utilization is idle residency again.
- **NVIDIA cards NVML does not open are listed.** A DRM card was hidden whenever NVML loaded;
  now only when NVML returned a handle for that PCI address. A pre-Turing GPU on driver 590+,
  a Blackwell card on the proprietary module, or a GPU hidden from this user shows by name,
  with the reason.
- **Windows: two identical NVIDIA cards cannot swap readings** through the device-ID fallback;
  it applies only when exactly one adapter and one NVML device carry that ID.
- **Perf-PMU power is used when powercap is absent,** not only when it is unreadable — upstream
  6.8–6.11 has no powercap for Zen 5, Ubuntu 6.8 none for Arrow Lake-U. The power hint is
  decided after the counters are read, so it no longer warns while watts are on screen.
- **AMD dGPU detection without `gpu_metrics`** uses `mem_info_vram_vendor` (hidden on APUs)
  before the VRAM-size guess; the APU's GFX power is applied only to the card it was read from;
  xe/i915 memory ioctls are sent only to xe/i915.
- **CPUID core-type fallbacks (Intel and AMD) are all or nothing,** so a cpuset that blocks some
  cores cannot leave a half-classified grid.
- **AMD NPU clock** from `gpu_metrics` is a time-filtered *target*; it moved from the row's
  "Clk Cur" to a labelled sub-unit line.
- **xe VRAM "used"** is trusted for every caller on 6.18+, where xe stopped withholding it.

### Added

- **Ubuntu 26.04 LTS.** Built with g++ 15.2 and clang 21.1 (C++17 and C++20, `-Wall -Wextra
  -Werror`, ASan/UBSan) in a 26.04 userland and run there; one binary runs on 24.04 and 26.04
  (glibc 2.38+). Detection for 26.04's packaging: ROCm 7.1 from universe via the
  `libamdhip64` soname when `librocm-core1` is absent (no package pulls it in); the Level Zero
  legacy GPU runtime (`libze_intel_gpu_legacy1`); aarch64 library directories for sonames.
- **NVIDIA:** MIG-enabled GPUs say why whole-GPU utilization is N/A; JetPack's
  `aarch64-linux-gnu/nvidia/` NVML path; names for L2, L4, B200, Rubin GR100 / GR102, GB110 and
  the GB10B iGPU (`3400`). `2e12` is *GB10 Grace Blackwell* — partner boxes ship it too.
  Removed four PCIe root ports (`2f95`–`2f98`, "TB500 RP") that had been named as Vera Rubin
  GPUs. B100 stays unnamed, as before.
- **ivpu 7.2** moved the `hw_*` frequency attributes under `device/freq/`; both layouts are read.

### Docs

- Intel NPU busy time needs kernel **6.11**, not 6.10. Ubuntu's 6.8 already binds `k10temp` on
  Strix Halo and Krackan. Nova Lake: NVL-S since 6.19, NVL-P since 7.1 (force-probe).
- `build.sh`: no `intel-level-zero-npu` package exists in Ubuntu — the NPU runtime comes from
  Intel's GitHub releases; 24.04 needs the HWE kernel for `amdxdna` and HSMP; `sudo -E` is
  ignored by 26.04's sudo-rs.

---

## [0.6.1] — 2026-09

**An audit against the latest Intel and AMD silicon.**

Every sysfs path, ioctl and perf event XPU-TOP reads was re-checked against Linux v6.8 → v7.3-rc4,
the `amdxdna` and ROCm sources and upstream `pci.ids` 2026.09.25, with Panther Lake, Wildcat Lake,
Nova Lake, Arrow Lake-H, Lunar Lake, Battlemage, Strix Point, Strix Halo, Krackan Point, RDNA4 and
EPYC Turin in mind, and the result was checked by an independent review pass against the same
sources. Seven places were printing a plausible number that was wrong; those come first.

### Fixed — wrong numbers

- **AMD APU "GPU power" was the whole socket.** On a Ryzen APU, `amdgpu`'s hwmon `power1` is
  CPU + GPU + NPU (the amdgpu ABI: *"On APUs this includes the CPU"*), and it was shown as the
  iGPU's draw — ~28 W on a Radeon 890M drawing 9. It is now a *socket power* sub-unit line; the
  GPU row takes the GFX-only figure from `gpu_metrics` 3.0 (Ryzen AI 300 and later) or shows N/A.
  `power1_cap` on an APU is likewise shown as the socket limit, not the GPU's.
- **A large-carveout APU passed for a discrete card.** "Discrete" was decided by VRAM > 2 GiB, so a
  Strix Halo set to a 64–96 GiB carveout was treated as a dGPU — socket power and all. An AMD card
  is now classified by its `gpu_metrics` format (1.x dGPU, 2.x/3.x APU); VRAM size is only the
  fallback.
- **AMD `rapl:core` is one core, not all of them.** The powercap `core` zone on AMD reads the
  per-core energy MSR on the package's lead CPU only. It was never summed into CPU power, but its
  sub-unit line read like all-core power; it is now labelled *(one core only)*.
- **Idle core clocks were stale.** On x86, `cpuinfo_avg_freq` and `scaling_cur_freq` both end in
  `arch_freq_get_on_cpu()`, which measures APERF/MPERF over the last scheduler tick; a core idle for
  more than 20 ms gets the last requested clock or the base clock instead. The previous comment
  claiming `cpuinfo_avg_freq` returns an error on an idle core was wrong. A core busy < 2 % of the
  interval now shows N/A and is left out of the averages (and out of the `/proc/cpuinfo` fallback,
  which reads the same function). A sub-unit line counts the excluded cores. This narrows the
  window rather than closing it — a lightly loaded core can still be between ticks — and the help
  text says so.
- **AMD `pcie_bw` bandwidth was meaningless.** The file is not a since-boot counter: the driver
  resets the counters, sleeps one second inside the read and returns that second's packets. Two
  reads were being subtracted. It is now a single read, shown as *pcie bandwidth <= N MiB/s
  (last 1 s)* — packets × max payload is an upper bound.
- **MI300A power.** MI300A is an APU (Zen 4 cores on the package) that uses the 1.x dGPU metrics
  layout, so its hwmon `power1` is socket power; `1002:74a0` is special-cased as an APU.
- **An Intel iGPU could borrow the dGPU's temperature and power.** The "top-level hwmon named after
  the driver" fallback matched by name only, and on a Panther Lake + Arc machine both are `xe`. It
  now runs only for discrete cards and never reads a hwmon whose device link names another card.

### Fixed — values that were missing

- **xe engine utilization was always empty.** `xe` (Battlemage, Lunar Lake, Panther Lake) has no
  `-busy` events: it publishes `engine-active-ticks` / `engine-total-ticks` with no `.unit` file,
  one event per engine selected by the `gt` / `engine_class` / `engine_instance` fields under
  `format/`. The ns-only rule dropped all of them. Engines are now probed per (gt, class, instance)
  — gaps from fused-off instances included — and busy = Δactive / Δtotal (N/A when the total did
  not advance; a sample far above 100 % is discarded).
  **Caveat, handled:** `xe_pmu_event_init()` takes GT forcewake for every engine event and holds it
  until the event is closed, so a watched GT cannot enter C6. Its idle residency then stops
  advancing, and `100 − idle` would read ~100 % on an idle GPU. While xe engine events are open,
  each GT's utilization is the busiest engine on it and the card's is the busiest overall, and a
  sub-unit line says why.
- **One-shot mode lost every delta counter first read in the sample.** Since 0.6.0 made a single
  snapshot the default, per-engine GPU busy, hwmon energy-based GPU power and `pcie_bw` were never
  primed and always printed N/A. They are now primed in init.
- **Battlemage temperature and power.** Temperatures are matched by label: `temp1` does not exist,
  `temp2` is `pkg` (the row value), `temp3` `vram` and higher channels are listed. `xe` has no
  `power*_input`, so watts come from `energy1_input` (card) or `energy2_input` (package, the only
  channel on DG2 under `xe`), with a sub-unit note for the latter. All 21 xe temperature channels
  (pkg, vram, mctrl, pcie, vram_ch_0–15) and `fan1`–`fan3` are listed.
- **Arrow Lake-H LP-E cores were unclassified.** Kernel 6.13+ puts its Crestmont LP-E island in a
  third perf group, `cpu_lowpower`, which was never read.
- **Lunar Lake / Wildcat Lake LP-E cores read as plain E-cores.** The LP-E rule needed *both* L3 and
  no-L3 Atom cores; a part whose only Atom cores are the LP-E island never qualified. Now an Atom
  core with no L3 is LP-E whenever the P-cores do report an L3.
- **Hybrid Intel parts on an older kernel lost the P/E split.** The perf groups exist only once perf
  knows the model (Panther Lake 6.15, Wildcat Lake 6.18, Nova Lake 7.0). CPUID leaf `0x1A`, read
  pinned per core, is now the fallback — all or nothing, so a cpuset that blocks some cores cannot
  leave a half-classified grid.
- **AMD XDNA NPU names never resolved.** The NPU is PCI vendor `1022`, not `1002`, and the name
  tables were only consulted for `1002` — and `amdxdna`'s own `vbnv` name was then overwritten.
  One PCI ID (`17f0`) covers Strix, Strix Halo, Krackan 1/2 and Gorgon Point 1/2/3, told apart only
  by the revision the *firmware* reports, so the die name now comes from the driver's `vbnv`
  (`NPU Strix Halo` → *Strix Halo NPU*). Without it the family is shown: *Phoenix/Hawk Point NPU
  (XDNA)*, *Ryzen AI NPU (XDNA 2)*, and *Ryzen AI NPU (AIE4)* for `17f2`/`1b0b` (`17f3`/`1b0c` the
  virtual function) — the `npu3` parts of kernel 7.2, not XDNA 2 as previously labelled.
- **Strix Halo CPU temperature.** `k10temp` does not bind to it before kernel 6.18; the hottest core
  from `gpu_metrics` is used instead, with a sub-unit note.

### Added

- **AMD APU `gpu_metrics` 3.0 reader** (Strix Point, Krackan Point, Strix Halo, SMU 15 parts):
  world-readable, 0xFF-filled fields treated as N/A, units per the PMFW headers (centi-°C, mW, %).
  It supplies the iGPU's GFX-only power, and for the **XDNA NPU**: utilization (mean of the
  per-column activity), NPU power and NPU clock — without waking the NPU, which the `amdxdna`
  sensor ioctl does on every call. The runtime-PM "resumed" proxy is no longer used when this is
  available. Activity fields documented as 0–100 have shipped ×100 on some PMFW (VCN always, GFX
  up to 0x5d4600), so a GFX or IPU value above 100 switches the run to centi-percent. The NPU clock
  is the time-filtered *target* and is shown only while the NPU is busy. SMU 15 parts publish the
  table without the NPU fields, and the sub-unit line says exactly that.
- **Hygon** CPUs get the same *(one core only)* RAPL label — they use AMD's RAPL MSRs.
- **APU memory:** the larger of GTT and the VRAM carveout takes the row (`GTT` or `Carveout` in the
  memory-kind field), and the other pool is listed on its own line. They are never summed.
- **EPYC power cap.** `amd_hsmp_hwmon` (kernel 6.16+) gives per-socket power and the socket power
  limit without root; the cap column is no longer always N/A on EPYC.
- **ROCm 10 layout.** `core-X.Y/.info/version` under `$ROCM_PATH`, `/opt/rocm` and `/opt/rocm-*`;
  versions compare numerically, so `10.0` outranks `7.2`.
- **Device names.** Wildcat Lake NPU (`8086:fd3e`), Nova Lake NPU (`d71d`), Nova Lake-S/U/H/HX/P
  graphics (`d740`–`d75f`), Crescent Island (`674c`–`6750`); `pci.ids` 2026.09.25 deltas —
  Radeon 610M (`13c0` Granite Ridge, `164e` Raphael), RX 580 2048SP / RX 590 GME, RTX 5070
  (`2c09`), RTX Spark N1X (`2e13`).

### Verified unchanged

`cpu_core`/`cpu_atom` on Meteor Lake through Nova Lake · coretemp / `x86_pkg_temp` · RAPL control
type names incl. Xeon 6 TPMI · MSR/MMIO de-duplication · xe `gtidle` / `freq0` paths · the xe and
i915 memory-region query structs (xe VRAM "used": zero is withheld on 6.12–6.17, filled for everyone
from 6.18) · Intel NPU frequency, busy time and memory · AMD CPUID `0x80000026` · k10temp `Tctl`
(Zen 5 has no `Tdie`) · RDNA4's `power1_average`-only hwmon · `-EPERM` from a runtime-suspended
Radeon read as N/A.

---

## [0.6.0] — 2026-08

**AMD and NVIDIA support. aarch64. A table that follows your terminal.**

The first release opened Intel only — that was what we had validated on real hardware, and
shipping a monitoring tool with guessed numbers is worse than shipping nothing. This release
opens the other two.

### Added

**NVIDIA — GeForce, RTX PRO, datacenter, DGX Spark and Jetson**

- NVML backend resolved at run time with `dlopen("libnvidia-ml.so.1")` / `LoadLibrary("nvml.dll")`.
  Never linked, so one binary runs unchanged on a machine with no NVIDIA driver.
- Utilization, memory, clocks, temperature, fan, power draw and the **enforced** power limit
  (`nvmlDeviceGetEnforcedPowerLimit` — the figure `nvidia-smi` prints after the slash).
- Driver, CUDA and NVML versions in the header.
- **On Windows this is the one vendor that reports real watts.** WDDM has no public
  per-adapter power API; NVML is a userspace library and works identically on both operating
  systems. DXGI stays authoritative for adapter identity, PDH for the per-engine breakdown,
  NVML for everything sensor-like — correlated by **PCI bus address**, not device ID, so two
  identical cards cannot swap readings.
- `nvmlDeviceGetTemperatureV` with a fallback to `nvmlDeviceGetTemperature`, which is
  deprecated as of NVML 13.

**Unified memory on ARM SOC parts (DGX Spark GB10, Jetson Thor, Jetson Orin)**

- The GPU is integrated, has no framebuffer, and shares one pool with the CPU, so NVML
  answers `NVML_ERROR_NOT_SUPPORTED` to the memory query **by design** — the same reason
  `nvidia-smi` prints `Memory-Usage: Not Supported` on a Spark. The GPU row now reports
  exactly what the CPU row reports, from the same read. Two rows agreeing is the correct
  answer, not double counting.

**Jetson Orin (no NVML, not a DRM device)**

- Orin's compute GPU is `nvgpu` on host1x. Its `/sys/class/drm/card0` is the Tegra *display*
  controller, which is now explicitly excluded rather than mislabelled as the GPU.
- devfreq clocks (Hz), `load` in **per-mille** (the node is 10× percentage), thermal zones,
  and INA3221 / INA238 power rails — with both unit traps handled: the INA3221 exposes no
  power attribute at all (watts are `in<c>_input` mV × `curr<c>_input` mA), while the INA238's
  `power1_input` is **microwatts**.
- A rail whose label names both the CPU and the GPU (`VDD_CPU_GPU_CV` on Orin Nano/NX) is
  shown but never claimed as either device's power. A `VIN` / `VDD_IN` / `POM_5V_IN` rail is
  the board total and replaces the sum rather than adding to it.

**Grace CPU power**

- Server Grace (GH200/GB200) ACPI power meter: `power1_average` in microwatts, selected by
  `power1_oem_info` and summed across sockets. A meter labelled `Module` is rejected — on
  GH200 it includes the GPU and its HBM.
- **GB10 (DGX Spark) reports N/A**, because NVIDIA has stated there is no method to monitor
  its CPU power and no plan to expose the rails.

**AMD — ROCm**

- ROCm release version in the header, the AMD counterpart to CUDA and Level Zero. Read from
  `/opt/rocm/.info/version` (plus `$ROCM_PATH`, `/opt/rocm-*/`, and the
  `librocm-core.so.1.0.N` soname for distro-native packages that ship no `.info` directory).
- Deliberately a **file read, never a `dlopen`**: every HIP entry point begins with
  `HIP_INIT`, which runs the full runtime bring-up — it opens `/dev/kfd` and every render
  node, needs the `render` group, spawns worker threads and **wakes a suspended dGPU**.
  Asking for a version string must not do that. (NVML *may* be dlopen'd because
  `nvmlSystemGetCudaDriverVersion` touches no GPU at all.)

**aarch64**

- Builds clean on ARM64 — the architecture DGX Spark, Jetson Thor and Jetson Orin run. The
  x86-only CPUID paths compile out.

**PCI ID tables**

- Regenerated from a current upstream `pci.ids`: ~2,200 Intel, AMD and NVIDIA graphics
  device IDs compiled in, so an Arc Pro B70, a Radeon AI PRO R9700, an RTX 5090, a GB10 or a
  Jetson Thor is named correctly even where the installed `/usr/share/hwdata/pci.ids` is a
  year behind.
- **Panther Lake and Wildcat Lake are named properly.** `Arc B370` / `B390` and
  `Arc Pro B370` / `B390` for the `b08x` block, `Panther Lake Graphics` and
  `Wildcat Lake Graphics` for the rows upstream leaves generic.
- **Names are normalised.** A bracket alias that names no model — `[Intel Graphics]`, shared
  by nine generations — is replaced by the codename in front of it, and the boilerplate
  (`Integrated Graphics Controller`, the `Core Ultra NNN Series Processors` prefix, a
  trailing ` GPU`) is dropped. `8086:64a0` reads `Arc Graphics 130V/140V` instead of a
  60-character sentence, and the number of Intel rows too long for the name column fell from
  122 to 60. The compiled table and the runtime `pci.ids` parser apply the same rule, so
  they cannot disagree.
- **NPUs are named after the die, derived rather than guessed.** `pci.ids` names an NPU after
  the marketing series (`Core Ultra Processors (Series 3) NPU`) and never after the die — but
  the die name is in the file, on the GPU rows of the same device-ID family. It is taken from
  there only when every GPU sibling agrees, giving `Panther Lake NPU` (`b0xx` is unanimously
  Panther Lake) and `Lunar Lake NPU`. `7d1d` spans Meteor Lake and Arrow Lake, so it keeps the
  marketing name, shortened to `Core Ultra 200H/200V NPU`.
- Resolution order is now **built-in table, then installed `pci.ids`** — ours is generated
  from a recent upstream and normalised; the installed copy is of arbitrary vintage and is
  the fallback for silicon newer than our snapshot.
- B100 is deliberately left unnamed: upstream carries two conflicting rows and no
  NVIDIA-authored table corroborates either.

**Interface**

- `-l` / `--loop` — refresh continuously until Ctrl+C.
- `-w` / `--width COLS` — force the frame width instead of following the terminal.

### Changed

- **Default is now one snapshot, then exit.** `xpu-top` behaves like every other `*-smi`
  tool rather than like `top`. `-l` asks for the live view; `-n 0` also works.
- **The table follows the terminal.** 95 columns by default, growing to 155; every extra
  column goes to the Name field, so widening the window reveals a name the narrow frame had
  to cut. A live resize takes effect on the next refresh. Output that is *not* a terminal —
  a pipe, or `-o FILE` — is always 95 columns so saved runs stay diffable.
- **Header redesigned** into two lines: what the tool is and what it is talking to, then what
  it found and what it is running on.
  ```
  XPU-TOP 0.6.0             Linux - nvidia 580.95.05                                CUDA 13.0
  3 devices / Ubuntu 24.04.3 LTS - kernel 6.14.0-32-generic        Copyright 2026 Circulus Inc
  ```
- **The header describes the discrete GPU on a hybrid machine** — its driver version and its
  compute runtime. Enumeration order is not a ranking: on an Intel-iGPU + Radeon laptop,
  `card0` is the iGPU. Every GPU still gets its own row.
- **The compute-runtime slot follows the vendor, not whichever version string is non-empty.**
  CUDA on NVIDIA, ROCm on AMD, Level Zero on Intel. An NVIDIA workstation that happens to
  have a `rocm-core` package installed no longer reads `ROCm` beside a driver field saying
  `nvidia`. A vendor's own runtime showing `N/A` is real information.
- **Long names are cut at the end and marked `...`**, and the separate full-name line above
  the row is gone — widening the terminal is now how you see the rest. The full name is
  always intact in CSV, JSON and `-L`.
- **AMD CPU names fit on one line.** `/proc/cpuinfo` gives AMD parts two suffixes Intel does
  not — `w/ Radeon 780M Graphics` names the iGPU (which has its own row) and `16-Core` the
  core count (which the core grid states exactly). Both are dropped, so
  `AMD Ryzen Threadripper PRO 7995WX` fits, model number and all.
- Sub-unit table columns re-flowed so explanatory notes are no longer truncated.
- `-d` no longer truncates a long Windows adapter name mid-word inside its parentheses.

### Fixed

- **`power1_input` was read as milliwatts. It is microwatts.** On any driver that implements
  `power1_input` but not `power1_average`, a 220 W card reported 220000 W. *(Pre-existing;
  1000× error.)*
- **A Jetson rail named for both the CPU and the GPU was counted twice**, once as each
  device's power, so summing the rows gave double the real figure.
- **A Grace machine could report one socket's draw as the whole CPU's**, and a GH200 could
  report its module meter — which includes the GPU — in the CPU row.
- **A devfreq GPU on any ARM board was reported as an NVIDIA Tegra.** A Rockchip RK3588's
  Mali sits at `/sys/class/devfreq/fb000000.gpu` and matched. Now gated on the device tree.
- **The CPU temperature could come from an SOC zone while a real CPU zone existed**, because
  the zone list is sorted lexicographically. Now two passes, and the row says which zone it used.
- **On Windows the NVML sensors appeared in the first frame and then vanished**, because the
  NVML↔DXGI claim flags were never reset between samples.
- **An NVIDIA card whose NVML memory query was refused could show the host's RAM as its
  VRAM.** `NOT_SUPPORTED` (no framebuffer) and `NO_PERMISSION` (unknown) are now
  distinguished by return code; only the former substitutes the system pool.
- **An NVIDIA card was invisible when the kernel driver was bound but `libnvidia-ml.so.1` was
  missing** — routine inside containers. It is now listed with its name and bus address, and
  a sub-unit says why the sensors are blank.
- `-w -999999999999` produced the *maximum* frame width, because `atoi` saturates an
  out-of-range string and the narrowing to `int` flipped the sign.
- The memory utilization percentage is no longer computed from two different measurements.
- **`8086:fd80` and `fd81` were labelled Panther Lake. They are Wildcat Lake.** A curated
  guess sat in front of upstream and hid the correct name — which is also why the curated
  table is now reduced to the two IDs upstream does not carry at all.

### Notes

- Nothing about the CSV or JSON schema changed: still 31 columns, still the same keys. The
  `versions` object gained `cuda`, `nvml` and `rocm`.
- The project rule is unchanged and load-bearing: **never invent a number.** Where a platform
  cannot supply a value, the field is `N/A` — never a nearby sensor, never a TDP percentage
  scaled into a plausible wattage.

---

## [0.1.0] — Initial release

Intel only: Core / Core Ultra / Xeon with P/E/LP-E core breakdown, `i915` and `xe` graphics,
AI Boost NPU (`intel_vpu`), on Linux and Windows. Table, CSV and JSON output. One C++17 file,
zero dependencies.
