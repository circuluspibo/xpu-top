#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# XPU-TOP build script  (any Linux distribution, kernel 6.2+)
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
echo "  * Level Zero versions are read from the installed sonames; install"
echo "    libze1 / libze-intel-gpu1 / intel-level-zero-npu to populate them."
echo "  * Optional: install 'hwdata' for full PCI marketing names:"
echo "      sudo apt install -y hwdata"
echo "  * NVIDIA is optional and never linked: xpu-top dlopen's libnvidia-ml.so.1"
echo "    at run time.  Install any NVIDIA driver to populate the NVIDIA columns;"
echo "    no CUDA toolkit is needed.  Without it the binary still runs normally."
echo "  * Jetson Orin: no NVML there by design, so the GPU is read from devfreq"
echo "    and the INA3221 rails.  Jetson Thor uses the NVML path like a desktop"
echo "    card.  Both build with the same command - aarch64 is supported."
