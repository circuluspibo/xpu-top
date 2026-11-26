#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# XPU-TOP installer (Linux, x86-64 and aarch64)
#
# Builds xpu-top from source on THIS machine and puts it on the PATH, so that
# `xpu-top` runs from any directory.  Building locally is deliberate: the
# binary then matches this machine's glibc and needs nothing else at run time.
#
#   ./install.sh                  install (system-wide if root, else per-user)
#   ./install.sh --user           install to ~/.local/bin
#   ./install.sh --system         install to /usr/local/bin (uses sudo)
#   ./install.sh --prefix DIR     install to DIR/bin
#   ./install.sh --no-perfmon     do NOT grant CAP_PERFMON (granted by default, see below)
#   ./install.sh --uninstall      remove what a previous install put in place
#
# One-line install without cloning (fetches the source from GitHub):
#   curl -fsSL https://raw.githubusercontent.com/circuluspibo/xpu-top/main/install.sh | bash
#   curl -fsSL .../install.sh | bash -s -- --system
#
# Copyright 2026 Circulus Inc
# ---------------------------------------------------------------------------
set -euo pipefail

REPO_RAW="${XPU_TOP_RAW:-https://raw.githubusercontent.com/circuluspibo/xpu-top/main}"
NAME="xpu-top"
MODE="auto"          # auto | user | system | prefix
PREFIX=""
PERFMON=1           # grant CAP_PERFMON by default: CPU watts without sudo
UNINSTALL=0
NO_DEPS=0
NO_PATH=0

say()  { printf '  %s\n' "$*"; }
step() { printf '\n==> %s\n' "$*"; }
die()  { printf '\nERROR: %s\n' "$*" >&2; exit 1; }

usage() { sed -n '2,22p' "$0" 2>/dev/null | sed 's/^# \{0,1\}//'; exit 0; }

while [ $# -gt 0 ]; do
    case "$1" in
        --user)      MODE="user" ;;
        --system)    MODE="system" ;;
        --prefix)    shift; [ $# -gt 0 ] || die "--prefix needs a directory"; MODE="prefix"; PREFIX="$1" ;;
        --prefix=*)  MODE="prefix"; PREFIX="${1#*=}" ;;
        --perfmon)   PERFMON=1 ;;          # kept for compatibility; now the default
        --no-perfmon) PERFMON=0 ;;
        --no-deps)   NO_DEPS=1 ;;
        --no-path)   NO_PATH=1 ;;
        --uninstall) UNINSTALL=1 ;;
        -h|--help)   usage ;;
        *)           die "unknown option '$1'  (try --help)" ;;
    esac
    shift
done

[ "$(uname -s)" = "Linux" ] || die "install.sh is for Linux.  On Windows run install.ps1 (or install.bat)."

# ---- privilege helper ------------------------------------------------------
SUDO=""
if [ "$(id -u)" -ne 0 ]; then
    if command -v sudo >/dev/null 2>&1; then SUDO="sudo"
    elif command -v doas >/dev/null 2>&1; then SUDO="doas"; fi
fi
as_root() {
    if [ "$(id -u)" -eq 0 ]; then "$@"
    elif [ -n "$SUDO" ]; then $SUDO "$@"
    else die "this step needs root and neither sudo nor doas is available: $*"; fi
}

# ---- where to install ------------------------------------------------------
if [ "$MODE" = "auto" ]; then
    if [ "$(id -u)" -eq 0 ]; then MODE="system"; else MODE="user"; fi
fi
case "$MODE" in
    user)   BINDIR="${XDG_BIN_HOME:-$HOME/.local/bin}"; NEED_ROOT=0 ;;
    system) BINDIR="/usr/local/bin"; NEED_ROOT=1 ;;
    prefix) BINDIR="${PREFIX%/}/bin"
            if [ -d "$BINDIR" ] && [ -w "$BINDIR" ] || { [ ! -e "$BINDIR" ] && [ -w "$(dirname "$BINDIR")" ]; }
            then NEED_ROOT=0; else NEED_ROOT=1; fi ;;
esac
TARGET="$BINDIR/$NAME"
run_inst() { if [ "$NEED_ROOT" -eq 1 ]; then as_root "$@"; else "$@"; fi; }

PATH_MARK="# added by xpu-top install.sh"

# ---- uninstall -------------------------------------------------------------
if [ "$UNINSTALL" -eq 1 ]; then
    step "Removing $NAME"
    removed=0
    for t in "$TARGET" "/usr/local/bin/$NAME" "$HOME/.local/bin/$NAME"; do
        if [ -e "$t" ]; then
            if [ -w "$(dirname "$t")" ]; then rm -f "$t"; else as_root rm -f "$t"; fi
            say "removed $t"; removed=1
        fi
    done
    for rc in "$HOME/.profile" "$HOME/.bashrc" "$HOME/.zshrc" "$HOME/.config/fish/conf.d/xpu-top.fish"; do
        [ -f "$rc" ] || continue
        if grep -q "$PATH_MARK" "$rc" 2>/dev/null; then
            sed -i "/$PATH_MARK/d" "$rc"; say "cleaned PATH entry in $rc"
        fi
    done
    [ "$removed" -eq 1 ] || say "nothing to remove"
    exit 0
fi

echo "XPU-TOP installer - Copyright 2026 Circulus Inc"
say "target: $TARGET"

# ---- compiler --------------------------------------------------------------
pick_cxx() {
    for c in "${CXX:-}" g++ clang++ c++; do
        [ -n "$c" ] && command -v "$c" >/dev/null 2>&1 && { echo "$c"; return 0; }
    done
    return 1
}

install_compiler() {
    step "Installing a C++ compiler"
    if   command -v apt-get >/dev/null 2>&1; then as_root apt-get update -q && as_root apt-get install -y -q g++
    elif command -v dnf     >/dev/null 2>&1; then as_root dnf install -y gcc-c++
    elif command -v yum     >/dev/null 2>&1; then as_root yum install -y gcc-c++
    elif command -v zypper  >/dev/null 2>&1; then as_root zypper --non-interactive install gcc-c++
    elif command -v pacman  >/dev/null 2>&1; then as_root pacman -Sy --noconfirm --needed gcc
    elif command -v apk     >/dev/null 2>&1; then as_root apk add --no-cache g++ linux-headers
    elif command -v xbps-install >/dev/null 2>&1; then as_root xbps-install -Sy gcc
    elif command -v emerge  >/dev/null 2>&1; then die "install sys-devel/gcc with emerge, then re-run"
    else die "no supported package manager found - install g++ (C++17) and re-run"; fi
}

CXX_BIN="$(pick_cxx || true)"
if [ -z "$CXX_BIN" ]; then
    [ "$NO_DEPS" -eq 0 ] || die "no C++ compiler found (and --no-deps was given)"
    install_compiler
    CXX_BIN="$(pick_cxx || true)"
    [ -n "$CXX_BIN" ] || die "a compiler was installed but none is on PATH"
fi
say "compiler: $CXX_BIN ($("$CXX_BIN" --version 2>/dev/null | head -1))"

# ---- source: next to this script, or fetched -------------------------------
WORK="$(mktemp -d "${TMPDIR:-/tmp}/xpu-top-install.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

SRC=""
SELF_DIR=""
if [ -n "${BASH_SOURCE[0]:-}" ] && [ -f "${BASH_SOURCE[0]}" ]; then
    SELF_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
fi
if [ -n "$SELF_DIR" ] && [ -f "$SELF_DIR/xpu_top.cpp" ]; then
    SRC="$SELF_DIR/xpu_top.cpp"
    say "source: $SRC"
else
    step "Fetching the source"
    url="$REPO_RAW/xpu_top.cpp"
    if   command -v curl >/dev/null 2>&1; then curl -fsSL "$url" -o "$WORK/xpu_top.cpp"
    elif command -v wget >/dev/null 2>&1; then wget -qO "$WORK/xpu_top.cpp" "$url"
    else die "neither curl nor wget is available to fetch $url"; fi
    grep -q 'XPU_TOP_VERSION' "$WORK/xpu_top.cpp" || die "download from $url did not look like xpu_top.cpp"
    SRC="$WORK/xpu_top.cpp"
    say "source: $url"
fi

# ---- build -----------------------------------------------------------------
step "Building"
OUT="$WORK/$NAME"
FLAGS=(-O2 -std=c++17 -Wall -Wextra -pthread)
# glibc < 2.34 keeps dlopen in libdl; newer glibc has it in libc.  Try without
# first, then with -ldl, so both old and new distributions link.
if ! "$CXX_BIN" "${FLAGS[@]}" -o "$OUT" "$SRC" 2>"$WORK/build.log"; then
    if ! "$CXX_BIN" "${FLAGS[@]}" -o "$OUT" "$SRC" -ldl 2>>"$WORK/build.log"; then
        cat "$WORK/build.log" >&2
        die "build failed (a C++17 compiler is required: g++ 8+ or clang 7+)"
    fi
fi
"$OUT" -V >/dev/null 2>&1 || die "the built binary does not run"
say "built: $("$OUT" -V | head -1)"

# ---- install ---------------------------------------------------------------
step "Installing to $BINDIR"
run_inst mkdir -p "$BINDIR"
run_inst install -m 0755 "$OUT" "$TARGET"
say "installed $TARGET"

if [ "$PERFMON" -eq 1 ]; then
    # CAP_PERFMON lets xpu-top open the perf counters it uses for watts without
    # root (RAPL perf events), Intel per-engine GPU busy (i915 / xe --engines)
    # and xe/i915 VRAM "used" on older kernels.  It does NOT open the RAPL
    # sysfs energy counter (0400 since CVE-2020-8694) and grants nothing else.
    # Note: file capabilities are ignored on filesystems mounted nosuid.
    # Granted by default so that watts and the Intel engine view work for a
    # normal user; --no-perfmon skips it.  Every failure here is a warning,
    # never an abort: the binary is already installed and works without it.
    step "Granting CAP_PERFMON (watts without sudo; skip with --no-perfmon)"
    PERFMON_OK=0
    can_root=0
    if [ "$(id -u)" -eq 0 ] || [ -n "$SUDO" ]; then can_root=1; fi
    if ! command -v setcap >/dev/null 2>&1 && [ "$NO_DEPS" -eq 0 ] && [ "$can_root" -eq 1 ]; then
        say "installing setcap"
        if   command -v apt-get >/dev/null 2>&1; then as_root apt-get install -y -q libcap2-bin >/dev/null 2>&1 || true
        elif command -v dnf     >/dev/null 2>&1; then as_root dnf install -y -q libcap >/dev/null 2>&1 || true
        elif command -v yum     >/dev/null 2>&1; then as_root yum install -y -q libcap >/dev/null 2>&1 || true
        elif command -v zypper  >/dev/null 2>&1; then as_root zypper --non-interactive install libcap-progs >/dev/null 2>&1 || true
        elif command -v pacman  >/dev/null 2>&1; then as_root pacman -S --noconfirm --needed libcap >/dev/null 2>&1 || true
        elif command -v apk     >/dev/null 2>&1; then as_root apk add --no-cache libcap >/dev/null 2>&1 || true
        fi
    fi
    SETCAP="$(command -v setcap || true)"
    [ -z "$SETCAP" ] && [ -x /usr/sbin/setcap ] && SETCAP=/usr/sbin/setcap
    [ -z "$SETCAP" ] && [ -x /sbin/setcap ] && SETCAP=/sbin/setcap
    if [ -z "$SETCAP" ]; then
        say "setcap not available (package libcap2-bin / libcap) - skipped"
    elif [ "$can_root" -eq 0 ]; then
        say "needs sudo, which is not available - skipped"
    elif as_root "$SETCAP" cap_perfmon+ep "$TARGET" 2>/dev/null; then
        PERFMON_OK=1
        say "cap_perfmon set on $TARGET"
        if command -v findmnt >/dev/null 2>&1 &&
           findmnt -no OPTIONS --target "$BINDIR" 2>/dev/null | tr ',' '\n' | grep -qx nosuid; then
            say "warning: $BINDIR is on a nosuid mount, where file capabilities are ignored"
            say "         reinstall with --system to put the binary in /usr/local/bin"
            PERFMON_OK=0
        fi
    else
        say "setcap failed (sudo was refused, or the kernel is older than 5.8); 'sudo xpu-top' still gives watts"
    fi
fi

# ---- PATH ------------------------------------------------------------------
on_path() { case ":$PATH:" in *":$1:"*) return 0 ;; *) return 1 ;; esac; }
if ! on_path "$BINDIR"; then
    if [ "$NO_PATH" -eq 1 ] || [ "$MODE" = "system" ]; then
        say "note: $BINDIR is not on PATH in this shell"
    else
        step "Adding $BINDIR to PATH"
        line="export PATH=\"$BINDIR:\$PATH\" $PATH_MARK"
        [ -d "$HOME" ] && [ -w "$HOME" ] || die "cannot update PATH: \$HOME ($HOME) is not writable; re-run with --no-path"
        for rc in "$HOME/.profile" "$HOME/.bashrc" "$HOME/.zshrc"; do
            [ -f "$rc" ] || [ "$rc" = "$HOME/.profile" ] || continue
            grep -q "$PATH_MARK" "$rc" 2>/dev/null || { printf '\n%s\n' "$line" >> "$rc"; say "updated $rc"; }
        done
        if [ -d "$HOME/.config/fish" ]; then
            mkdir -p "$HOME/.config/fish/conf.d"
            echo "fish_add_path $BINDIR $PATH_MARK" > "$HOME/.config/fish/conf.d/xpu-top.fish"
            say "updated fish conf.d"
        fi
        say "open a new terminal (or run: export PATH=\"$BINDIR:\$PATH\")"
    fi
fi

# ---- done ------------------------------------------------------------------
step "Done"
say "run it from anywhere:"
say "  $NAME              one snapshot"
say "  $NAME -l           live view"
if [ "$PERFMON" -eq 1 ] && [ "${PERFMON_OK:-0}" -eq 1 ]; then
    say "  CPU watts without sudo: enabled (CAP_PERFMON)"
else
    say "  CPU watts without sudo: not enabled - use 'sudo $NAME', or re-run install.sh with sudo available"
fi
say "  $NAME --help       everything else"
say "uninstall: install.sh --uninstall"
# Group membership that commonly hides devices: NPUs and render nodes.
if [ -e /dev/accel ] || ls /dev/dri/renderD* >/dev/null 2>&1; then
    if ! id -nG 2>/dev/null | tr ' ' '\n' | grep -qx render; then
        say "tip: 'sudo usermod -aG render $USER' (then log in again) to read NPUs / GPUs without sudo"
    fi
fi
