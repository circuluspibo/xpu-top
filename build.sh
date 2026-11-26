#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# XPU-TOP build script  (any Linux distribution, kernel 6.2+;
#                        checked on Ubuntu 24.04 and 26.04)
#
# Copyright 2026 Circulus Inc
# ---------------------------------------------------------------------------
set -e
cd "$(dirname "$0")"

SRC="xpu_top.cpp"
OUT="xpu-top"

if ! command -v g++ >/dev/null 2>&1; then
    echo "ERROR: g++ was not found."
    echo "  sudo apt update && sudo apt install -y build-essential"
    exit 1
fi

echo "Building $SRC -> $OUT"
g++ -O2 -std=c++17 -Wall -Wextra -o "$OUT" "$SRC" -pthread -ldl

echo
echo "Build succeeded: ./$OUT   (Copyright 2026 Circulus Inc)"
echo "To run it from anywhere:  ./install.sh   (puts xpu-top on PATH)"
echo
echo "Quick start:"
echo "  ./$OUT                        one snapshot, then exit"
echo "  ./$OUT -l                     live table, 1 second refresh"
echo "  ./$OUT -l -i 2                live table, 2 second refresh"
echo "  ./$OUT -f csv -l -o log.csv   stream CSV to a file"
echo "  ./$OUT -f json -l | your_tool stream NDJSON to another program"
echo "  ./$OUT -h                     full help"
echo
echo "Notes:"
echo "  * Power (watts) needs root: the RAPL energy counter is 0400 since"
echo "    CVE-2020-8694.  The power LIMIT still shows without root."
echo "      sudo ./$OUT"
echo "      sudo chmod a+r /sys/class/powercap/intel-rapl:*/energy_uj  # until reboot"
echo "  * NPU access may require the 'render' group:"
echo "      sudo usermod -aG render \$USER      # re-login required"
echo "  * GuC/HuC and NPU firmware versions come from debugfs, which is root-only:"
echo "      sudo ./$OUT --once      # to see firmware versions"
echo "  * Level Zero versions are read from the installed sonames.  libze1 and"
echo "    libze-intel-gpu1 are in Ubuntu universe (24.04 and 26.04); the NPU"
echo "    runtime comes from Intel's linux-npu-driver release .debs on GitHub."
echo "  * ROCm on Ubuntu 26.04 (universe): the version is read from librocm-core1"
echo "    or, failing that, the libamdhip64 soname - no /opt/rocm needed."
echo "  * PCI marketing names: the 'pci.ids' package (pulled in by hwdata, usually"
echo "    preinstalled).  A compiled-in table covers new silicon either way."
echo "  * Ubuntu 24.04: Ryzen AI NPU (amdxdna) and EPYC HSMP need the HWE kernel"
echo "      sudo apt install -y linux-generic-hwe-24.04"
echo "  * Ubuntu 26.04 uses sudo-rs: 'sudo ./xpu-top' works; 'sudo -E' is ignored."
echo "  * NVIDIA is optional and never linked: xpu-top dlopen's libnvidia-ml.so.1"
echo "    at run time.  Install any NVIDIA driver to populate the NVIDIA columns;"
echo "    no CUDA toolkit is needed.  Without it the binary still runs normally."
echo "  * Jetson Orin: no NVML there by design, so the GPU is read from devfreq"
echo "    and the INA3221 rails.  Jetson Thor uses the NVML path like a desktop"
echo "    card.  Both build with the same command - aarch64 is supported."
