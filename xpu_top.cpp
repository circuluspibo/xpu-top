// ============================================================================
//  xpu-top  -  Unified CPU / GPU / NPU monitor for Intel, AMD and NVIDIA
//
//  Copyright 2026 Circulus Inc
//  Licensed under the Apache License, Version 2.0.  See LICENSE for details.
//  https://github.com/circuluspibo/xpu-top
//
//  A single-binary, dependency-free "nvidia-smi for XPUs".  It reads the
//  standard kernel / OS interfaces directly - no intel_gpu_top, no xpu-smi,
//  no vendor runtime required.
//
//  ---------------------------------------------------------------------
//  DATA SOURCES
//  ---------------------------------------------------------------------
//  Linux (checked against Ubuntu 24.04 - GA 6.8, HWE 6.17 and 7.0 - and
//  Ubuntu 26.04 - kernel 7.0, g++ 15, clang 21, glibc 2.43; a binary needs
//  glibc 2.38+, so it runs on 24.04 and 26.04 but not 22.04):
//    CPU util      /proc/stat
//    CPU clock     cpufreq cpuinfo_avg_freq | scaling_cur_freq (N/A on idle cores)
//                  /sys/devices/system/cpu/cpu*/cpufreq/cpuinfo_max_freq
//    CPU temp      /sys/class/hwmon/hwmon*/  (coretemp / k10temp) or
//                  /sys/class/thermal/thermal_zone*/  (x86_pkg_temp)
//    CPU power     /sys/class/powercap/intel-rapl*/energy_uj      (RAPL)
//    CPU pwr cap   /sys/class/powercap/intel-rapl*/constraint_0_power_limit_uw
//    RAM           /proc/meminfo
//    GPU util      xe   : /sys/class/drm/card*/device/tile*/gt*/gtidle/idle_residency_ms
//                  i915 : /sys/class/drm/card*/power/rc6_residency_ms
//                         (util = 100 - d(idle_ms)/d(wall_ms)*100, same math as turbostat)
//    GPU clock     xe   : .../gt*/freq0/act_freq  and  .../freq0/rp0_freq   (max)
//                  i915 : .../gt_act_freq_mhz     and  .../gt_RP0_freq_mhz  (max)
//    GPU memory    xe   : .../tile*/physical_vram_size_bytes, mem_info_vram_used
//                  i915 : .../device/mem_info_vram_total, mem_info_vram_used
//                  iGPU has no dedicated VRAM -> reported as N/A (shares system RAM)
//    GPU power     .../device/hwmon/hwmon*/power1_average | energy1/2_input (dGPU)
//                  RAPL "uncore" domain                                     (iGPU)
//    GPU temp      .../device/hwmon/hwmon*/temp*_input
//    NPU           /sys/class/accel/accel*/  (ivpu driver; busy counter kernel 6.11+)
//                  util from npu_busy_time_us delta; clock/power via hwmon when present
//    Device names  /usr/share/hwdata/pci.ids  or  /usr/share/misc/pci.ids (optional),
//                  with a compiled-in table as the fallback
//
//  NVIDIA (Linux and Windows):
//    Everything     NVML, dlopen'd at run time - GeForce, RTX PRO, datacenter,
//                   DGX Spark (GB10) and Jetson Thor.  Never linked.
//
//  Jetson Orin (aarch64, no NVML):
//    GPU util       /sys/class/devfreq/<gpu>/device/load        (PER-MILLE)
//    GPU clock      /sys/class/devfreq/<gpu>/{cur,max}_freq     (Hz)
//    Power rails    INA3221 mV x mA, or INA238 power1_input     (microwatts)
//
//  Grace (aarch64 server):
//    CPU power      hwmon power1_average from the ACPI power meter (microwatts)
//
//  Windows (validated design for Windows 10 22H2 / Windows 11):
//    CPU util      PDH  \Processor Information(*)\% Processor Utility
//                       (falls back to \Processor(*)\% Processor Time)
//    CPU clock     CallNtPowerInformation(ProcessorInformation) -> MaxMhz
//                  x PDH \Processor Information(_Total)\% Processor Performance
//    CPU temp      PDH  \Thermal Zone Information(*)\Temperature   (Kelvin)
//    CPU power     PDH  \Power Meter(*)\Power  (mW, only on systems with an EMI
//                  power meter; otherwise N/A - Windows exposes no CPU RAPL API)
//    RAM           GlobalMemoryStatusEx
//    GPU list      DXGI IDXGIFactory1::EnumAdapters1 (name, dedicated/shared memory)
//    GPU util      PDH  \GPU Engine(*)\Utilization Percentage, grouped by LUID,
//                  summed per physical engine, max per engine type, device util = max
//    GPU memory    PDH  \GPU Adapter Memory(*)\Dedicated Usage / Shared Usage
//    GPU clock     D3DKMT NODEPERFDATA; NVML on NVIDIA
//    GPU power     N/A on Intel and AMD - no public counter.  NVML supplies real
//                  watts and the enforced cap on NVIDIA.
//    NPU           LUIDs seen in \GPU Engine that do not belong to any DXGI
//                  adapter are MCDM compute-only devices (= the NPU).  The
//                  friendly name comes from the Compute Accelerator device class
//                  {f01a9d53-3ff6-48d2-9f97-c8a7004be10c} in the registry.
//                  Engine types named *Neural* are also treated as NPU work.
//
//  Every field that a platform cannot supply is reported as N/A so that the
//  table / CSV / JSON schema is identical on Linux and Windows.
//
//  Build: ./build.sh   (Linux)   |   build.bat   (Windows)
// ============================================================================

#define XPU_TOP_VERSION   "0.6.5"
#define XPU_TOP_NAME      "XPU-TOP"
#define XPU_TOP_COPYRIGHT "Copyright 2026 Circulus Inc"

// Architecture switch.  CPUID is x86-only; DGX Spark (GB10) and Jetson Thor
// are aarch64, so every CPUID-derived path has to compile out cleanly there.
#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)
  #define XPU_X86 1
#else
  #define XPU_X86 0
#endif
#if defined(__aarch64__) || defined(_M_ARM64) || defined(__arm__)
  #define XPU_ARM 1
#else
  #define XPU_ARM 0
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <cstdarg>
#include <cerrno>
#include <cmath>
#include <ctime>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <algorithm>
#include <thread>
#include <chrono>
#include <fstream>
#include <sstream>
#include <iterator>
#include <iostream>

#ifdef _WIN32
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
  #include <pdh.h>
  #include <pdhmsg.h>
  #include <dxgi.h>
  #include <initguid.h>
  #include <io.h>
  #if XPU_X86
    #ifdef _MSC_VER
      #include <intrin.h>
    #else
      #include <cpuid.h>
    #endif
  #endif
  #ifdef _MSC_VER
    #pragma comment(lib, "pdh.lib")
    #pragma comment(lib, "dxgi.lib")
    #pragma comment(lib, "dxguid.lib")
    #pragma comment(lib, "powrprof.lib")
    #pragma comment(lib, "advapi32.lib")
  #endif
  #define IS_WINDOWS 1
  #ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
    #define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
  #endif
#else
  #include <dirent.h>
  #include <sys/utsname.h>
  #include <unistd.h>
  #include <time.h>
  #include <fcntl.h>
  #include <sys/ioctl.h>
  #include <sys/syscall.h>
  #include <linux/perf_event.h>
  #include <sched.h>
  #include <dlfcn.h>
  #if XPU_X86
    #include <cpuid.h>
  #endif
  #define IS_WINDOWS 0
#endif

using namespace std;

// ============================================================================
//  Optional numeric value  (absent  ->  printed as N/A / null)
// ============================================================================
struct Opt {
    bool   has = false;
    double v   = 0.0;
    Opt() {}
    explicit Opt(double x) : has(true), v(x) {}
    void set(double x) { has = true; v = x; }
    void clear()       { has = false; v = 0.0; }
    double or_(double d) const { return has ? v : d; }
};

// ============================================================================
//  Unified device model  -  identical on every platform
// ============================================================================
struct SubUnit {
    string owner;      // "CPU", "GPU0", "NPU0" ...
    string name;       // "core0", "package-0", "tile0/gt0", "engtype_3D" ...
    string core_type;  // "P" | "E" | "LP-E"  (CPU cores on hybrid parts, else "")
    Opt    util_pct;
    Opt    clock_mhz;
    Opt    clock_max_mhz;
    Opt    power_w;
};

// Aggregate of one hybrid core class (Performance / Efficient / Low-Power Efficient).
struct CoreClass {
    string label;      // "P-core" | "E-core" | "LP-E-core"
    string key;        // "P" | "E" | "LP-E"
    int    count = 0;
    Opt    util_pct;       // mean utilization across the class
    Opt    clock_cur_mhz;  // mean current clock
    Opt    clock_max_mhz;  // highest rated clock in the class
};

struct Device {
    int    index = 0;
    string type;          // CPU | GPU | NPU
    string name;          // marketing / driver-reported name
    string driver;        // xe, i915, intel_vpu, intel_pstate, wddm ...
    string driver_ver;    // kernel/UMD driver version string
    string firmware_ver;  // GuC/HuC or NPU firmware version
    string bus_id;        // PCI address / LUID, or N/A
    string mem_kind;      // "System" | "Dedicated" | "Shared" | "N/A"

    Opt util_pct;         // 0..100
    Opt clock_cur_mhz;
    Opt clock_max_mhz;
    Opt mem_used_mib;
    Opt mem_total_mib;
    Opt power_w;
    Opt power_limit_w;
    Opt temp_c;

    vector<SubUnit>   subs;
    vector<CoreClass> core_classes;   // non-empty only on hybrid CPUs

    const CoreClass* core_class(const char* key) const {
        for (const auto& c : core_classes) if (c.key == key) return &c;
        return nullptr;
    }

    Opt mem_util_pct() const {
        if (mem_used_mib.has && mem_total_mib.has && mem_total_mib.v > 0)
            return Opt(100.0 * mem_used_mib.v / mem_total_mib.v);
        return Opt();
    }
};

// Rolls the per-core sub-units up into one aggregate per hybrid class.
// Does nothing when the platform reported no core types (non-hybrid CPU).
static void build_core_classes(Device& d) {
    static const char* KEYS[]   = { "P",      "E",      "LP-E"      };
    static const char* LABELS[] = { "P-core", "E-core", "LP-E-core" };
    d.core_classes.clear();
    for (int k = 0; k < 3; k++) {
        CoreClass cc;
        cc.key   = KEYS[k];
        cc.label = LABELS[k];
        double usum = 0, csum = 0, mx = 0;
        int ucnt = 0, ccnt = 0;
        bool haveMax = false;
        for (const auto& su : d.subs) {
            if (su.core_type != cc.key) continue;
            cc.count++;
            if (su.util_pct.has)  { usum += su.util_pct.v;  ucnt++; }
            if (su.clock_mhz.has) { csum += su.clock_mhz.v; ccnt++; }
            if (su.clock_max_mhz.has && su.clock_max_mhz.v > mx) { mx = su.clock_max_mhz.v; haveMax = true; }
        }
        if (cc.count == 0) continue;
        if (ucnt)   cc.util_pct.set(usum / ucnt);
        if (ccnt)   cc.clock_cur_mhz.set(csum / ccnt);
        if (haveMax) cc.clock_max_mhz.set(mx);
        d.core_classes.push_back(cc);
    }
    if (d.core_classes.size() < 2) d.core_classes.clear();   // not actually hybrid
}

// Software stack inventory - the equivalent of nvidia-smi's
// "Driver Version: ...   CUDA Version: ..." header.  Everything defaults to N/A.
struct StackVersions {
    string os;                // "Ubuntu 24.04.2 LTS" / "Windows 11 Pro"
    string kernel;            // "6.11.0-29-generic" / "build 26100"
    string cpu_microcode;
    string gpu_driver;        // "xe 1.1.0" / "32.0.101.5768"
    string gpu_driver_desc;   // "Intel Xe2 Graphics"
    string gpu_driver_date;   // Windows only
    string gpu_firmware;      // "GuC 70.29.2  HuC 8.5.4"
    string npu_driver;        // "intel_vpu 1.33.0" / "32.0.100.4023"
    string npu_driver_date;   // Windows only
    string npu_firmware;
    string level_zero;        // loader version
    string level_zero_gpu;    // compute-runtime backend
    string level_zero_npu;    // NPU backend
    string wddm;              // Windows display driver model, e.g. "3.2"
    string cuda;              // CUDA driver version reported by NVML, e.g. "13.0"
    string nvml;              // NVML library version
    string rocm;              // ROCm release, e.g. "6.4.1" - the AMD counterpart
    string gpu_vendor;        // "intel" | "amd" | "nvidia" - picks the runtime label

    bool any_gpu() const { return !gpu_driver.empty() || !gpu_firmware.empty(); }
    bool any_npu() const { return !npu_driver.empty() || !npu_firmware.empty(); }
    bool any_ze()  const { return !level_zero.empty() || !level_zero_gpu.empty()
                              || !level_zero_npu.empty(); }
};

enum class VersionsMode { Off, Compact, Full };

struct Sample {
    string          power_hint;    // set when power is unavailable for a fixable reason
    string          timestamp;     // ISO-8601 local time
    string          platform;      // "Linux" / "Windows"
    string          host_note;     // free-form (kernel version / build)
    Opt             system_power_w;
    StackVersions   versions;
    vector<Device>  devices;
};

// --engines: opt in to the Linux xe per-engine PMU (it holds the GT awake).
static bool g_xe_engines = false;

// ============================================================================
//  Small string helpers
// ============================================================================
static string sfmt(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return string(buf);
}

static string trim(const string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// ---------------------------------------------------------- CPUID ----------
#if XPU_X86
static bool cpuid_at(uint32_t leaf, uint32_t sub, uint32_t r[4]) {
#if defined(_MSC_VER)
    int regs[4];
    __cpuidex(regs, (int)leaf, (int)sub);
    r[0]=(uint32_t)regs[0]; r[1]=(uint32_t)regs[1]; r[2]=(uint32_t)regs[2]; r[3]=(uint32_t)regs[3];
    return true;
#else
    return __get_cpuid_count(leaf, sub, &r[0], &r[1], &r[2], &r[3]) != 0;
#endif
}

static bool cpu_is_amd() {
    uint32_t r[4];
    if (!cpuid_at(0, 0, r)) return false;
    char v[13] = {0};
    memcpy(v + 0, &r[1], 4); memcpy(v + 4, &r[3], 4); memcpy(v + 8, &r[2], 4);
    return strcmp(v, "AuthenticAMD") == 0 || strcmp(v, "HygonGenuine") == 0;
}
#endif  // XPU_X86

// Runs fn pinned to one logical CPU, then restores the previous affinity.
template <typename F>
static bool with_cpu_pinned(int cpu, F fn) {
#if IS_WINDOWS
    HANDLE th = GetCurrentThread();
    if (cpu < 0 || cpu >= (int)(sizeof(DWORD_PTR) * 8)) return false;   // group 0 only; 32 on x86
    DWORD_PTR prev = SetThreadAffinityMask(th, (DWORD_PTR)1 << cpu);
    if (!prev) return false;
    fn();
    SetThreadAffinityMask(th, prev);
    return true;
#else
    cpu_set_t oldset, one;
    if (sched_getaffinity(0, sizeof(oldset), &oldset) != 0) return false;
    CPU_ZERO(&one);
    CPU_SET(cpu, &one);
    if (sched_setaffinity(0, sizeof(one), &one) != 0) return false;   // cpuset/container
    fn();
    sched_setaffinity(0, sizeof(oldset), &oldset);
    return true;
#endif
}

// AMD heterogeneous topology, CPUID leaf 0x80000026 (Zen 5 / Ryzen AI 300).
// This is exactly what arch/x86/kernel/cpu/topology_amd.c reads:
//   EAX bit 30      -> heterogeneous cores present
//   EBX[31:28]      -> 0 performance, 1 efficiency (Zen*c dense), 2 low power
// Linux exposes it only through root-only debugfs, so CPUID is the real
// interface.  Returns an empty vector on homogeneous parts.
#if !XPU_X86
static vector<string> detect_core_types_amd(int) { return {}; }   // no CPUID off x86
#else
static vector<string> detect_core_types_amd(int ncpu) {
    if (!cpu_is_amd() || ncpu <= 0) return {};
    uint32_t r[4];
    if (!cpuid_at(0x80000000, 0, r) || r[0] < 0x80000026) return {};
    if (!cpuid_at(0x80000026, 0, r)) return {};
    if (!(r[0] & (1u << 30))) return {};        // homogeneous: nothing to split

    vector<string> types((size_t)ncpu);
    set<int> seen;
    for (int i = 0; i < ncpu; i++) {
        uint32_t t = 0xFFFFFFFFu;
        bool pinned = with_cpu_pinned(i, [&]() {
            uint32_t q[4];
            if (cpuid_at(0x80000026, 0, q)) t = q[1] >> 28;
        });
        if (!pinned) return {};      // all or nothing, as on the Intel path
        if (t == 0)      { types[(size_t)i] = "P";    seen.insert(0); }
        else if (t == 1) { types[(size_t)i] = "E";    seen.insert(1); }
        else if (t == 2) { types[(size_t)i] = "LP-E"; seen.insert(2); }
        else return {};
    }
    if (seen.size() < 2) return {};             // every core the same class
    return types;
}
#endif  // XPU_X86

// Strips vendor decorations so long product names fit the device column.
static string tidy_name(string s) {
    static const char* drop[] = { "(R)", "(TM)", "(r)", "(tm)", " CPU", " Processor",
                                  " Corporation", " Family" };
    for (const char* d : drop) {
        size_t p;
        while ((p = s.find(d)) != string::npos) s.erase(p, strlen(d));
    }
    size_t at = s.find(" @ ");
    if (at != string::npos) s.erase(at);
    string o;
    bool sp = false;
    for (char c : s) {
        if (c == ' ') { if (!sp && !o.empty()) o += ' '; sp = true; }
        else { o += c; sp = false; }
    }
    return trim(o);
}

// CPU model strings carry two suffixes that AMD uses and Intel does not, and
// both push the name past the 34-column name field - which then forces the
// Name column, where the surplus would have to be elided.
// Neither suffix carries information the table is not already showing:
//   " w/ Radeon 890M"   - the integrated GPU, which has its own GPU row
//   " with Radeon Graphics" - the same thing, as older APUs spell it
//   " 16-Core"          - the core count, which the core grid states exactly
// Dropping them makes AMD names read like Intel ones and fit on one line.
static string tidy_cpu_name(string s) {
    s = tidy_name(s);
    for (const char* suf : { " w/ ", " with Radeon" }) {
        size_t w = s.find(suf);
        if (w != string::npos) { s.erase(w); break; }
    }
    // Trailing "<n>-Core" / "<n>-Cores", case-insensitive, digits before it.
    string low = s;
    for (auto& c : low) c = (char)tolower((unsigned char)c);
    for (const char* suf : { "-cores", "-core" }) {
        size_t p = low.rfind(suf);
        if (p == string::npos || p + strlen(suf) != low.size()) continue;
        size_t d = p;
        while (d > 0 && isdigit((unsigned char)low[d - 1])) d--;
        if (d == p || d == 0 || low[d - 1] != ' ') continue;   // needs " <digits>-Core"
        s.erase(d - 1);
        break;
    }
    return trim(s);
}

// Pad right / truncate to exactly w characters.
static string padTo(const string& s, size_t w) {
    if (s.size() >= w) return s.substr(0, w);
    return s + string(w - s.size(), ' ');
}

// Pad left / truncate to exactly w characters.
static string padL(const string& s, size_t w) {
    if (s.size() >= w) return s.substr(s.size() - w);
    return string(w - s.size(), ' ') + s;
}

static const char* NA = "N/A";

static string fnum(const Opt& o, const char* fmt) {
    if (!o.has) return NA;
    char b[64];
    snprintf(b, sizeof(b), fmt, o.v);
    return string(b);
}

static string jnum(const Opt& o, int decimals) {
    if (!o.has) return "null";
    char b[64];
    snprintf(b, sizeof(b), "%.*f", decimals, o.v);
    return string(b);
}

static string jstr(const string& s) {
    string o = "\"";
    for (char c : s) {
        switch (c) {
            case '"':  o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n";  break;
            case '\r': o += "\\r";  break;
            case '\t': o += "\\t";  break;
            default:
                if ((unsigned char)c < 0x20) o += sfmt("\\u%04x", c);
                else o += c;
        }
    }
    return o + "\"";
}

static string csvField(const string& s) {
    if (s.find_first_of(",\"\n") == string::npos) return s;
    string o = "\"";
    for (char c : s) { if (c == '"') o += "\"\""; else o += c; }
    return o + "\"";
}

static string iso_timestamp() {
    time_t now = time(nullptr);
    struct tm tmv;
#if IS_WINDOWS
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    char b[64];
    strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%S", &tmv);
    return string(b);
}

[[maybe_unused]] static int64_t now_ns_mono() {
#if IS_WINDOWS
    static LARGE_INTEGER freq = {};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return (int64_t)((long double)c.QuadPart * 1e9L / (long double)freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
#endif
}

// ============================================================================
//  POSIX filesystem helpers
// ============================================================================
#if !IS_WINDOWS
// Every sysfs read in the Linux backend funnels through the five helpers below,
// so re-rooting them is enough to replay a captured /sys tree from another
// machine.  Compiled in only under -DXPU_TEST_ROOT, which the shipped build
// never sets: the release binary reads absolute paths and nothing else.
#ifdef XPU_TEST_ROOT
static string xr(const string& p) {
    const char* r = getenv("XPU_SYSFS_ROOT");
    return (r && *r && p.size() && p[0] == '/') ? string(r) + p : p;
}
#else
static inline const string& xr(const string& p) { return p; }
#endif

// Running kernel >= maj.min, from uname.  Only used where an interface's
// MEANING changed between versions, never to guess whether a file exists.
static bool kernel_at_least(int maj, int min) {
    struct utsname u;
    if (uname(&u) != 0) return false;
    int a = 0, b = 0;
    if (sscanf(u.release, "%d.%d", &a, &b) != 2) return false;
    return a > maj || (a == maj && b >= min);
}

static bool dir_exists(const string& p_) {
    const string p = xr(p_);
    DIR* d = opendir(p.c_str());
    if (d) { closedir(d); return true; }
    return false;
}
static bool file_exists(const string& p) {
    ifstream f(xr(p));
    return (bool)f;
}
static bool rd_str(const string& path, string& out) {
    ifstream f(xr(path));
    if (!f) return false;
    if (!getline(f, out)) return false;
    out = trim(out);
    return true;
}
static bool rd_ll(const string& path, long long& out) {
    ifstream f(xr(path));
    if (!f) return false;
    f >> out;
    return !f.fail();
}
static bool rd_opt_ll(const string& path, Opt& o, double scale = 1.0) {
    long long v;
    if (!rd_ll(path, v)) return false;
    o.set((double)v * scale);
    return true;
}
static vector<string> list_dir(const string& path_) {
    const string path = xr(path_);
    vector<string> out;
    DIR* d = opendir(path.c_str());
    if (!d) return out;
    dirent* ent;
    while ((ent = readdir(d)) != nullptr) {
        string n = ent->d_name;
        if (n == "." || n == "..") continue;
        out.push_back(n);
    }
    closedir(d);
    sort(out.begin(), out.end());
    return out;
}
static string read_link_base(const string& path_) {
    const string path = xr(path_);
    char buf[512];
    ssize_t n = readlink(path.c_str(), buf, sizeof(buf) - 1);
    if (n <= 0) return "";
    buf[n] = 0;
    string s(buf);
    size_t p = s.find_last_of('/');
    return (p == string::npos) ? s : s.substr(p + 1);
}

// ---- optional PCI ID -> marketing name lookup -------------------------------
static string pci_name_lookup(const string& vendor4, const string& device4) {
    static bool loaded = false;
    static map<string, string> table;   // "8086:7d55" -> "Meteor Lake-P [Intel Arc Graphics]"
    if (!loaded) {
        loaded = true;
        const char* cands[] = { "/usr/share/hwdata/pci.ids",
                                "/usr/share/misc/pci.ids",
                                "/usr/share/pci.ids" };
        for (const char* path : cands) {
            ifstream f(path);
            if (!f) continue;
            string line, curVendor;
            while (getline(f, line)) {
                if (line.empty() || line[0] == '#') continue;
                if (line[0] != '\t') {
                    size_t sp = line.find("  ");
                    if (sp == string::npos || sp != 4) continue;
                    curVendor = line.substr(0, 4);
                } else if (line.size() > 1 && line[1] != '\t' && !curVendor.empty()) {
                    string rest = line.substr(1);
                    size_t sp = rest.find("  ");
                    if (sp != 4) continue;
                    table[curVendor + ":" + rest.substr(0, 4)] = trim(rest.substr(sp));
                }
            }
            break;
        }
    }
    string key = vendor4 + ":" + device4;
    for (auto& c : key) c = (char)tolower((unsigned char)c);
    auto it = table.find(key);
    return (it == table.end()) ? "" : it->second;
}

// Reads .../device/vendor and .../device/device (values look like "0x8086")
static void pci_ids_of(const string& devPath, string& vendor4, string& device4) {
    vendor4.clear(); device4.clear();
    string v, d;
    if (rd_str(devPath + "/vendor", v) && v.size() >= 6) vendor4 = v.substr(2, 4);
    if (rd_str(devPath + "/device", d) && d.size() >= 6) device4 = d.substr(2, 4);
    for (auto& c : vendor4) c = (char)tolower((unsigned char)c);
    for (auto& c : device4) c = (char)tolower((unsigned char)c);
}


// pci.ids device strings look like "Meteor Lake-P [Intel Arc Graphics]".
// The bracketed part is the marketing name, which is both shorter and the one
// users recognise, so it wins when present.
// pci.ids writes a marketing alias in brackets after the codename:
//   "Panther Lake [Arc B390]"        -> "Arc B390"          the alias names the part
//   "Panther Lake [Intel Graphics]"  -> "Panther Lake Graphics"
// An alias with no digit in it names no model - "Intel Graphics" is shared by nine
// generations of silicon - so the codename in front of it is the more useful half and is
// kept.  Same rule the compiled-in tables are generated with, so both paths agree.
static string prefer_bracketed(const string& s) {
    size_t a = s.find('[');
    size_t b = s.rfind(']');
    if (a == string::npos || b == string::npos || b <= a + 1) return s;
    string inner = trim(s.substr(a + 1, b - a - 1));
    if (inner.empty()) return s;

    string bare = inner;                       // drop a leading vendor word
    for (const char* v : { "Intel ", "AMD ", "NVIDIA ", "ATI " })
        if (bare.rfind(v, 0) == 0) { bare = bare.substr(strlen(v)); break; }

    bool hasModel = false;
    for (char c : bare) if (isdigit((unsigned char)c)) { hasModel = true; break; }
    if (hasModel) return inner;

    string prefix = trim(s.substr(0, a));
    if (prefix.empty() || bare.empty()) return inner;
    return prefix + " " + bare;
}

static string vendor_pretty(const string& vendor4) {
    if (vendor4 == "8086") return "Intel";
    if (vendor4 == "10de") return "NVIDIA";
    if (vendor4 == "1002") return "AMD";
    if (vendor4 == "1022") return "AMD";      // AMD host functions, incl. the XDNA NPU
    return "PCI " + vendor4;
}

// Finds the first hwmon directory under <base>/hwmon/ (used for GPU/NPU sensors)
// The hwmon index is global, so it is never predictably hwmon0.  Prefer the
// entry whose "name" matches the driver; fall back to the first one.
static string hwmon_under(const string& base, const string& wantName = "") {
    string h = base + "/hwmon";
    if (!dir_exists(h)) return "";
    string first;
    for (auto& n : list_dir(h)) {
        if (n.rfind("hwmon", 0) != 0) continue;
        string p = h + "/" + n;
        if (first.empty()) first = p;
        if (wantName.empty()) return p;
        string nm;
        if (rd_str(p + "/name", nm) && nm == wantName) return p;
    }
    return first;
}

// Every hwmon with this exact name - one per socket for amd_hsmp_hwmon.
static vector<string> hwmons_named(const string& want) {
    vector<string> out;
    const string base = "/sys/class/hwmon";
    if (!dir_exists(base)) return out;
    for (auto& n : list_dir(base)) {
        string nm;
        if (rd_str(base + "/" + n + "/name", nm) && nm == want) out.push_back(base + "/" + n);
    }
    return out;
}

// Finds /sys/class/hwmon/hwmonN whose "name" matches one of the given names.
static string hwmon_by_name(const vector<string>& names) {
    const string base = "/sys/class/hwmon";
    if (!dir_exists(base)) return "";
    for (auto& n : list_dir(base)) {
        string p = base + "/" + n;
        string nm;
        if (!rd_str(p + "/name", nm)) continue;
        for (auto& want : names) if (nm == want) return p;
    }
    return "";
}
#endif // !IS_WINDOWS

// ============================================================================
// ============================================================================
//                      NVIDIA BACKEND  (NVML, Linux + Windows)
// ============================================================================
// ============================================================================
//
// NVML is resolved at run time with dlopen/LoadLibrary and never linked, so the
// binary keeps building and running on a machine with no NVIDIA driver at all -
// exactly how ze_loader is treated for Intel.  The ABI below is transcribed
// from nvml.h; nothing here needs the CUDA toolkit.
//
// Covers: GeForce, RTX/Quadro, datacenter (A/H/B-series), DGX Spark (GB10) and
// Jetson Thor, which ships the open-RM driver and is an ordinary NVML device.
// Jetson Orin has no NVML at all and is handled by the sysfs backend further
// down.

// The system RAM pool.  One implementation, used for the CPU row and for the
// unified-memory GPUs (GB10, Jetson Thor, Jetson Orin) whose "VRAM" is this same
// pool - so both rows are guaranteed to report the same number the same way.
static void system_mem_mib(Opt& total, Opt& used) {
    total.clear();
    used.clear();
#if IS_WINDOWS
    MEMORYSTATUSEX m;
    m.dwLength = sizeof(m);
    if (!GlobalMemoryStatusEx(&m) || m.ullTotalPhys == 0) return;
    double t = (double)m.ullTotalPhys / (1024.0 * 1024.0);
    total.set(t);
    used.set(t - (double)m.ullAvailPhys / (1024.0 * 1024.0));
#else
    ifstream f("/proc/meminfo");
    string k, unit;
    double v, t = -1, avail = -1;
    while (f >> k >> v) {
        getline(f, unit);
        // MemAvailable, not MemFree: page cache and reclaimable slab are not
        // "in use" by anything, and MemFree alone would overstate usage badly.
        if      (k == "MemTotal:")     t = v / 1024.0;
        else if (k == "MemAvailable:") avail = v / 1024.0;
    }
    if (t <= 0) return;
    total.set(t);
    if (avail >= 0) used.set(t - avail);
#endif
}

typedef void* NvmlDevice;                      // opaque nvmlDevice_t
#define NVML_OK                 0
#define NVML_NOT_SUPPORTED      3
#define NVML_NO_PERMISSION      4
#define NVML_NAME_BUF           96             // NVML_DEVICE_NAME_V2_BUFFER_SIZE
#define NVML_VER_BUF            80

// NVML_STRUCT_VERSION(data, ver) == sizeof(struct) | (ver << 24)
#define NVML_MEMORY_V2          0x02000028u    // sizeof(nvmlMemory_v2_t)      == 40
#define NVML_TEMPERATURE_V1     0x0100000Cu    // sizeof(nvmlTemperature_v1_t) == 12

struct NvmlMemoryV1 { unsigned long long total, free, used; };
struct NvmlMemoryV2 {
    unsigned int       version;
    /* 4 bytes of implicit padding - do NOT pack this struct */
    unsigned long long total, reserved, free, used;
};
struct NvmlTemperatureV1 { unsigned int version; int sensorType; int temperature; };
struct NvmlUtilization   { unsigned int gpu, memory; };
struct NvmlPciInfo {
    char         busIdLegacy[16];
    unsigned int domain, bus, device, pciDeviceId, pciSubSystemId;
    char         busId[32];
};
enum { NVML_CLOCK_GRAPHICS = 0, NVML_CLOCK_SM = 1, NVML_CLOCK_MEM = 2 };

// nvml.h nvmlFieldValue_t: 40 bytes on every ABI (the union is 8 bytes),
// value at offset 32.  Checked against nvml.h 13.5 / pynvml 13.615.
union NvmlValue { double d; int si; unsigned int ui; unsigned long ul;
                  unsigned long long ull; long long sll; unsigned short us; };
struct NvmlFieldValue {
    unsigned int fieldId, scopeId;
    long long    timestamp, latencyUsec;
    int          valueType, nvmlReturn;
    NvmlValue    value;
};
static_assert(sizeof(NvmlFieldValue) == 40, "nvmlFieldValue_t layout");

struct NvmlLib {
    bool ok = false;
#if IS_WINDOWS
    HMODULE h = nullptr;
#else
    void*   h = nullptr;
#endif
    int (*Init)(void) = nullptr;
    int (*Shutdown)(void) = nullptr;
    int (*DeviceGetCount)(unsigned int*) = nullptr;
    int (*DeviceGetHandleByIndex)(unsigned int, NvmlDevice*) = nullptr;
    int (*DeviceGetName)(NvmlDevice, char*, unsigned int) = nullptr;
    int (*DeviceGetUtilizationRates)(NvmlDevice, NvmlUtilization*) = nullptr;
    int (*DeviceGetMemoryInfo)(NvmlDevice, NvmlMemoryV1*) = nullptr;
    int (*DeviceGetMemoryInfoV2)(NvmlDevice, NvmlMemoryV2*) = nullptr;
    int (*DeviceGetTemperature)(NvmlDevice, int, unsigned int*) = nullptr;
    int (*DeviceGetTemperatureV)(NvmlDevice, NvmlTemperatureV1*) = nullptr;
    int (*DeviceGetPowerUsage)(NvmlDevice, unsigned int*) = nullptr;
    int (*DeviceGetEnforcedPowerLimit)(NvmlDevice, unsigned int*) = nullptr;
    int (*DeviceGetPowerManagementLimit)(NvmlDevice, unsigned int*) = nullptr;
    int (*DeviceGetClockInfo)(NvmlDevice, int, unsigned int*) = nullptr;
    int (*DeviceGetMaxClockInfo)(NvmlDevice, int, unsigned int*) = nullptr;
    int (*DeviceGetFanSpeed)(NvmlDevice, unsigned int*) = nullptr;
    int (*DeviceGetMigMode)(NvmlDevice, unsigned int*, unsigned int*) = nullptr;
    // ---- detail calls (all unprivileged reads; any may be absent -> N/A) ----
    int (*DeviceGetVbiosVersion)(NvmlDevice, char*, unsigned int) = nullptr;
    int (*DeviceGetPerformanceState)(NvmlDevice, int*) = nullptr;
    int (*DeviceGetClocksEventReasons)(NvmlDevice, unsigned long long*) = nullptr;
    int (*DeviceGetSupportedClocksEventReasons)(NvmlDevice, unsigned long long*) = nullptr;
    int (*DeviceGetCurrPcieLinkGeneration)(NvmlDevice, unsigned int*) = nullptr;
    int (*DeviceGetCurrPcieLinkWidth)(NvmlDevice, unsigned int*) = nullptr;
    int (*DeviceGetMaxPcieLinkGeneration)(NvmlDevice, unsigned int*) = nullptr;
    int (*DeviceGetMaxPcieLinkWidth)(NvmlDevice, unsigned int*) = nullptr;
    int (*DeviceGetEncoderUtilization)(NvmlDevice, unsigned int*, unsigned int*) = nullptr;
    int (*DeviceGetDecoderUtilization)(NvmlDevice, unsigned int*, unsigned int*) = nullptr;
    int (*DeviceGetJpgUtilization)(NvmlDevice, unsigned int*, unsigned int*) = nullptr;
    int (*DeviceGetOfaUtilization)(NvmlDevice, unsigned int*, unsigned int*) = nullptr;
    int (*DeviceGetTotalEnergyConsumption)(NvmlDevice, unsigned long long*) = nullptr;
    int (*DeviceGetPowerManagementLimitConstraints)(NvmlDevice, unsigned int*, unsigned int*) = nullptr;
    int (*DeviceGetPowerManagementDefaultLimit)(NvmlDevice, unsigned int*) = nullptr;
    int (*DeviceGetTemperatureThreshold)(NvmlDevice, int, unsigned int*) = nullptr;
    int (*DeviceGetNumFans)(NvmlDevice, unsigned int*) = nullptr;
    int (*DeviceGetFanSpeedV2)(NvmlDevice, unsigned int, unsigned int*) = nullptr;
    int (*DeviceGetFieldValues)(NvmlDevice, int, NvmlFieldValue*) = nullptr;
    int (*DeviceGetArchitecture)(NvmlDevice, unsigned int*) = nullptr;
    int (*DeviceGetNumGpuCores)(NvmlDevice, unsigned int*) = nullptr;
    int (*DeviceGetMemoryBusWidth)(NvmlDevice, unsigned int*) = nullptr;
    int (*DeviceGetEccMode)(NvmlDevice, int*, int*) = nullptr;
    int (*DeviceGetTotalEccErrors)(NvmlDevice, int, int, unsigned long long*) = nullptr;
    int (*DeviceGetRemappedRows)(NvmlDevice, unsigned int*, unsigned int*, unsigned int*, unsigned int*) = nullptr;
    int (*DeviceGetPciInfo)(NvmlDevice, NvmlPciInfo*) = nullptr;
    int (*SystemGetDriverVersion)(char*, unsigned int) = nullptr;
    int (*SystemGetNVMLVersion)(char*, unsigned int) = nullptr;
    int (*SystemGetCudaDriverVersion)(int*) = nullptr;

    void* raw(const char* n) {
#if IS_WINDOWS
        return h ? (void*)GetProcAddress(h, n) : nullptr;
#else
        return h ? dlsym(h, n) : nullptr;
#endif
    }
    // Highest version first, walking down.  Symbols CAN go away:
    // nvmlDeviceGetTemperature is slated for removal in CUDA 14, so every
    // pointer may be null and every caller checks.
    void* sym(const char* a, const char* b = nullptr, const char* c = nullptr) {
        void* p = raw(a);
        if (!p && b) p = raw(b);
        if (!p && c) p = raw(c);
        return p;
    }

    bool load() {
#if IS_WINDOWS
        // System32 first; the LOAD_LIBRARY_SEARCH_SYSTEM32 flag keeps a stray
        // nvml.dll in the working directory from being picked up.
        h = LoadLibraryExA("nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!h) {
            char pf[MAX_PATH] = {0};
            if (GetEnvironmentVariableA("ProgramFiles", pf, MAX_PATH)) {
                string p = string(pf) + "\\NVIDIA Corporation\\NVSMI\\nvml.dll";
                h = LoadLibraryExA(p.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
            }
        }
#else
        // The SONAME only.  Never the unsuffixed "libnvidia-ml.so": on a machine
        // with the CUDA toolkit that name resolves to the stub in
        // targets/<arch>/lib/stubs, which links but returns DRIVER_NOT_LOADED.
        static const char* cands[] = {
            "libnvidia-ml.so.1",
            "/usr/lib/x86_64-linux-gnu/libnvidia-ml.so.1",
            "/usr/lib/aarch64-linux-gnu/libnvidia-ml.so.1",   // DGX Spark, Jetson Thor
            "/usr/lib/aarch64-linux-gnu/nvidia/libnvidia-ml.so.1",   // JetPack layout
            "/usr/lib64/libnvidia-ml.so.1",
            "/usr/lib/nvidia/libnvidia-ml.so.1",
        };
        for (const char* c : cands) {
            h = dlopen(c, RTLD_NOW | RTLD_LOCAL);
            if (h) break;
        }
#endif
        if (!h) return false;

        *(void**)&Init                   = sym("nvmlInit_v2", "nvmlInit");
        *(void**)&Shutdown               = sym("nvmlShutdown");
        *(void**)&DeviceGetCount         = sym("nvmlDeviceGetCount_v2", "nvmlDeviceGetCount");
        *(void**)&DeviceGetHandleByIndex = sym("nvmlDeviceGetHandleByIndex_v2",
                                               "nvmlDeviceGetHandleByIndex");
        if (!Init || !Shutdown || !DeviceGetCount || !DeviceGetHandleByIndex) {
            unload();
            return false;
        }
        *(void**)&DeviceGetName              = sym("nvmlDeviceGetName");
        *(void**)&DeviceGetUtilizationRates  = sym("nvmlDeviceGetUtilizationRates");
        *(void**)&DeviceGetMemoryInfo        = sym("nvmlDeviceGetMemoryInfo");
        *(void**)&DeviceGetMemoryInfoV2      = sym("nvmlDeviceGetMemoryInfo_v2");
        *(void**)&DeviceGetTemperature       = sym("nvmlDeviceGetTemperature");
        *(void**)&DeviceGetTemperatureV      = sym("nvmlDeviceGetTemperatureV");
        *(void**)&DeviceGetPowerUsage        = sym("nvmlDeviceGetPowerUsage");
        *(void**)&DeviceGetEnforcedPowerLimit= sym("nvmlDeviceGetEnforcedPowerLimit");
        *(void**)&DeviceGetPowerManagementLimit = sym("nvmlDeviceGetPowerManagementLimit");
        *(void**)&DeviceGetClockInfo         = sym("nvmlDeviceGetClockInfo");
        *(void**)&DeviceGetMaxClockInfo      = sym("nvmlDeviceGetMaxClockInfo");
        *(void**)&DeviceGetFanSpeed          = sym("nvmlDeviceGetFanSpeed");
        *(void**)&DeviceGetMigMode           = sym("nvmlDeviceGetMigMode");
        *(void**)&DeviceGetVbiosVersion      = sym("nvmlDeviceGetVbiosVersion");
        *(void**)&DeviceGetPerformanceState  = sym("nvmlDeviceGetPerformanceState");
        // Renamed in NVML 13; the old name is still exported but deprecated.
        *(void**)&DeviceGetClocksEventReasons = sym("nvmlDeviceGetCurrentClocksEventReasons",
                                                    "nvmlDeviceGetCurrentClocksThrottleReasons");
        *(void**)&DeviceGetSupportedClocksEventReasons = sym("nvmlDeviceGetSupportedClocksEventReasons",
                                                             "nvmlDeviceGetSupportedClocksThrottleReasons");
        *(void**)&DeviceGetCurrPcieLinkGeneration = sym("nvmlDeviceGetCurrPcieLinkGeneration");
        *(void**)&DeviceGetCurrPcieLinkWidth      = sym("nvmlDeviceGetCurrPcieLinkWidth");
        *(void**)&DeviceGetMaxPcieLinkGeneration  = sym("nvmlDeviceGetMaxPcieLinkGeneration");
        *(void**)&DeviceGetMaxPcieLinkWidth       = sym("nvmlDeviceGetMaxPcieLinkWidth");
        *(void**)&DeviceGetEncoderUtilization     = sym("nvmlDeviceGetEncoderUtilization");
        *(void**)&DeviceGetDecoderUtilization     = sym("nvmlDeviceGetDecoderUtilization");
        *(void**)&DeviceGetJpgUtilization         = sym("nvmlDeviceGetJpgUtilization");
        *(void**)&DeviceGetOfaUtilization         = sym("nvmlDeviceGetOfaUtilization");
        *(void**)&DeviceGetTotalEnergyConsumption = sym("nvmlDeviceGetTotalEnergyConsumption");
        *(void**)&DeviceGetPowerManagementLimitConstraints = sym("nvmlDeviceGetPowerManagementLimitConstraints");
        *(void**)&DeviceGetPowerManagementDefaultLimit     = sym("nvmlDeviceGetPowerManagementDefaultLimit");
        *(void**)&DeviceGetTemperatureThreshold   = sym("nvmlDeviceGetTemperatureThreshold");
        *(void**)&DeviceGetNumFans                = sym("nvmlDeviceGetNumFans");
        *(void**)&DeviceGetFanSpeedV2             = sym("nvmlDeviceGetFanSpeed_v2");
        *(void**)&DeviceGetFieldValues            = sym("nvmlDeviceGetFieldValues");
        *(void**)&DeviceGetArchitecture           = sym("nvmlDeviceGetArchitecture");
        *(void**)&DeviceGetNumGpuCores            = sym("nvmlDeviceGetNumGpuCores");
        *(void**)&DeviceGetMemoryBusWidth         = sym("nvmlDeviceGetMemoryBusWidth");
        *(void**)&DeviceGetEccMode                = sym("nvmlDeviceGetEccMode");
        *(void**)&DeviceGetTotalEccErrors         = sym("nvmlDeviceGetTotalEccErrors");
        *(void**)&DeviceGetRemappedRows           = sym("nvmlDeviceGetRemappedRows");
        *(void**)&DeviceGetPciInfo           = sym("nvmlDeviceGetPciInfo_v3", "nvmlDeviceGetPciInfo_v2");
        *(void**)&SystemGetDriverVersion     = sym("nvmlSystemGetDriverVersion");
        *(void**)&SystemGetNVMLVersion       = sym("nvmlSystemGetNVMLVersion");
        // The unversioned CUDA call never needs libcuda; _v2 can fail with
        // LIBRARY_NOT_FOUND on a driver-only machine, so it is not used.
        *(void**)&SystemGetCudaDriverVersion = sym("nvmlSystemGetCudaDriverVersion");

        int rc = Init();
        if (rc != NVML_OK) {
            // Routine, not an error worth a message: the library can be present
            // while the driver is not loaded, or the GPU is claimed by vfio.
            unload();
            return false;
        }
        ok = true;
        return true;
    }

    NvmlLib() {}
    NvmlLib(const NvmlLib&)            = delete;
    NvmlLib& operator=(const NvmlLib&) = delete;

    void unload() {
        if (ok && Shutdown) Shutdown();
        ok = false;
#if IS_WINDOWS
        if (h) FreeLibrary(h);
#else
        if (h) dlclose(h);
#endif
        h = nullptr;
    }
    ~NvmlLib() { unload(); }
};

// One NVML GPU.  On an SOC part (GB10 / Thor) the memory query answers
// NOT_SUPPORTED by design, because there is no framebuffer to report.
struct NvGpu {
    NvmlDevice   dev = nullptr;
    string       name, bus_id;
    unsigned int pci_dev_id = 0;    // (device << 16) | vendor, as NVML packs it
    bool         claimed    = false; // already matched to a DXGI adapter
    bool         shared_bus = false; // another handle reports the same PCI address
    // static details, read once
    bool         statics_read = false;
    string       vbios, static_line, limits_line, thresh_line;
    // energy counter, for the interval-average power
    unsigned long long prev_mj = 0;
    int64_t      prev_mj_ns = 0;
    bool         have_prev_mj = false;
    // PCIe byte counters (field values 197 / 198)
    unsigned long long prev_tx = 0, prev_rx = 0;
    int64_t      prev_pcie_ns = 0;
    bool         have_prev_pcie = false;
};

struct NvmlState {
    NvmlLib        lib;
    vector<NvGpu>  gpus;
    string         driver_ver, nvml_ver, cuda_ver;
};

static void nvml_init(NvmlState& st) {
    // NVML 13.5 (CUDA 13.5): with NVML_MPS_DEVICE_ENUMERATION=1 in the
    // environment, NVML enumerates MPS locality DOMAINS instead of GPUs.  Each
    // reports its own slice of memory under the parent card's PCI address, so
    // a slice would print as the card's VRAM.  A monitor wants physical GPUs.
#if IS_WINDOWS
    _putenv("NVML_MPS_DEVICE_ENUMERATION=");
#else
    unsetenv("NVML_MPS_DEVICE_ENUMERATION");
#endif
    if (!st.lib.load()) return;
    NvmlLib& L = st.lib;

    char buf[NVML_VER_BUF];
    if (L.SystemGetDriverVersion && L.SystemGetDriverVersion(buf, sizeof(buf)) == NVML_OK)
        st.driver_ver = buf;
    if (L.SystemGetNVMLVersion && L.SystemGetNVMLVersion(buf, sizeof(buf)) == NVML_OK)
        st.nvml_ver = buf;
    if (L.SystemGetCudaDriverVersion) {
        int cv = 0;
        if (L.SystemGetCudaDriverVersion(&cv) == NVML_OK && cv > 0)
            st.cuda_ver = sfmt("%d.%d", cv / 1000, (cv % 1000) / 10);
    }

    unsigned int count = 0;
    if (L.DeviceGetCount(&count) != NVML_OK) return;
    for (unsigned int i = 0; i < count; i++) {
        NvmlDevice d = nullptr;
        // The count includes devices this user may not open; skip, never abort.
        if (L.DeviceGetHandleByIndex(i, &d) != NVML_OK || !d) continue;
        NvGpu g;
        g.dev = d;
        char nm[NVML_NAME_BUF] = {0};
        if (L.DeviceGetName && L.DeviceGetName(d, nm, sizeof(nm)) == NVML_OK) g.name = tidy_name(nm);
        if (g.name.empty()) g.name = "NVIDIA GPU";
        NvmlPciInfo pci;
        memset(&pci, 0, sizeof(pci));
        if (L.DeviceGetPciInfo && L.DeviceGetPciInfo(d, &pci) == NVML_OK) {
            pci.busId[sizeof(pci.busId) - 1]             = 0;
            pci.busIdLegacy[sizeof(pci.busIdLegacy) - 1] = 0;
            // The _v3 entry point fills busId; the _v2 fallback fills only the
            // 4-digit-domain busIdLegacy and can leave busId empty.
            g.bus_id     = pci.busId[0] ? pci.busId : pci.busIdLegacy;
            g.pci_dev_id = pci.pciDeviceId;
            // NVML prints an 8-hex-digit domain; sysfs and lspci use 4.
            if (g.bus_id.size() > 4 && g.bus_id.compare(0, 4, "0000") == 0)
                g.bus_id = g.bus_id.substr(4);
            for (auto& ch : g.bus_id) ch = (char)tolower((unsigned char)ch);   // sysfs spelling
        }
        st.gpus.push_back(g);
    }
    // Backstop for the same case (or any future partitioned view): two
    // handles on one PCI address are not two GPUs, and neither one's memory
    // or utilization is the card's.
    for (auto& a : st.gpus)
        for (auto& b : st.gpus)
            if (&a != &b && !a.bus_id.empty() && a.bus_id == b.bus_id) a.shared_bus = true;
    // Prime the delta counters (energy, PCIe bytes): the default run is ONE
    // sample one interval after start, and a counter first read there would
    // never produce a value.
    for (auto& g : st.gpus) {
        unsigned long long mj = 0;
        if (L.DeviceGetTotalEnergyConsumption && L.DeviceGetTotalEnergyConsumption(g.dev, &mj) == NVML_OK) {
            g.prev_mj = mj; g.prev_mj_ns = now_ns_mono(); g.have_prev_mj = true;
        }
        if (L.DeviceGetFieldValues) {
            // One spare entry: drivers 580.178 / 595.91 can write one past
            // the count (go-nvml eb355e9).
            NvmlFieldValue fv[3];
            memset(fv, 0, sizeof(fv));
            fv[0].fieldId = 197; fv[1].fieldId = 198;
            if (L.DeviceGetFieldValues(g.dev, 2, fv) == NVML_OK &&
                fv[0].nvmlReturn == NVML_OK && fv[1].nvmlReturn == NVML_OK &&
                fv[0].valueType == 3 && fv[1].valueType == 3) {
                g.prev_tx = fv[0].value.ull; g.prev_rx = fv[1].value.ull;
                g.prev_pcie_ns = now_ns_mono(); g.have_prev_pcie = true;
            }
        }
    }
}

// NVML documents NOT_SUPPORTED for the memory query only on integrated
// (SoC) GPUs.  The error code alone is not enough to hand a GPU the host's
// RAM: MIG, vGPU and future drivers can return it too.  So the unified-memory
// substitution is limited to the GPUs known to share the CPU's pool -
// GB10 / GB20B (DGX Spark and partner boxes, N1X) and GB10B (Jetson Thor).
static bool nvml_is_integrated(unsigned device_id) {
    static const unsigned IDS[] = { 0x2e02, 0x2e12, 0x2e03, 0x2e06, 0x2e13, 0x2e2a, // GB10 / GB20B
                                    0x2b00, 0x3400 };                         // GB10B (Thor)
    for (unsigned id : IDS) if (id == device_id) return true;
    // Deliberately NOT "any GPU on a Tegra device tree": IGX Orin / IGX Thor
    // pair the SoC with a PCIe RTX card, and that card must never be handed
    // the host's RAM.
    return false;
}

// Fills one Device from an NVML handle.  Anything NVML declines to answer stays
// N/A: NOT_SUPPORTED and NO_PERMISSION are both normal outcomes here, not errors.
// In `overlay` mode the caller has already established the device's identity
// (on Windows that comes from DXGI, which is authoritative for adapter naming
// and LUID), so only the sensor fields are written.
static void nvml_fill_details(NvmlLib& L, NvGpu& g, Device& out, int idx);

static void nvml_fill_device(NvmlState& st, NvGpu& g, Device& out, int idx,
                             bool overlay = false) {
    NvmlLib& L = st.lib;
    if (!overlay) {
        out.index      = idx;
        out.type       = "GPU";
        out.name       = g.name;
        out.driver     = "nvidia";
        out.driver_ver = st.driver_ver.empty() ? string() : ("nvidia " + st.driver_ver);
        out.bus_id     = g.bus_id.empty() ? string(NA) : g.bus_id;

        if (!g.bus_id.empty()) {
            SubUnit su;
            su.owner = "GPU" + to_string(idx);
            su.name  = "pci " + g.bus_id;
            out.subs.push_back(su);
        }
    }

    // MIG: NVML reports no whole-GPU utilization while instances exist, and
    // the whole-GPU memory query needs privileges.  The N/As are correct;
    // this line says why.
    if (L.DeviceGetMigMode) {
        unsigned int cur = 0, pend = 0;
        if (L.DeviceGetMigMode(g.dev, &cur, &pend) == NVML_OK && cur == 1) {
            SubUnit su;
            su.owner = "GPU" + to_string(idx);
            su.name  = "MIG enabled: no whole-GPU utilization in NVML";
            out.subs.push_back(su);
        }
    }

    if (g.shared_bus) {
        SubUnit su;
        su.owner = "GPU" + to_string(idx);
        su.name  = "partitioned view: whole-card memory and util not reported";
        out.subs.push_back(su);
    }
    if (L.DeviceGetUtilizationRates && !g.shared_bus) {
        NvmlUtilization u;
        if (L.DeviceGetUtilizationRates(g.dev, &u) == NVML_OK) {
            out.util_pct.set((double)u.gpu);
            SubUnit su;
            su.owner = "GPU" + to_string(idx);
            su.name  = "memory bus duty cycle";     // NOT memory occupancy
            su.util_pct.set((double)u.memory);
            out.subs.push_back(su);
        }
    }

    // ---- memory ----
    // The return code, not the mere fact of failure, is what distinguishes the
    // two cases: NOT_SUPPORTED means "this GPU has no framebuffer", while
    // NO_PERMISSION or a lost GPU means "the answer is unknown".  Substituting
    // system RAM for the second case would hand a discrete card the host's RAM
    // as its VRAM.
    bool haveMem = g.shared_bus;     // shared bus: skip the queries, leave N/A
    int  memRc   = NVML_NOT_SUPPORTED;
    if (L.DeviceGetMemoryInfoV2 && !g.shared_bus) {
        NvmlMemoryV2 m;
        memset(&m, 0, sizeof(m));
        m.version = NVML_MEMORY_V2;
        memRc = L.DeviceGetMemoryInfoV2(g.dev, &m);
        if (memRc == NVML_OK && m.total > 0) {
            out.mem_total_mib.set((double)m.total / (1024.0 * 1024.0));
            // total - free is the figure comparable with the v1 struct and with
            // nvidia-smi; v2's `used` excludes the driver reservation.
            out.mem_used_mib.set((double)(m.total - m.free) / (1024.0 * 1024.0));
            haveMem = true;
            if (m.reserved > 0) {
                SubUnit su;
                su.owner = "GPU" + to_string(idx);
                su.name  = sfmt("reserved by driver/firmware: %.0f MiB",
                                (double)m.reserved / (1024.0 * 1024.0));
                out.subs.push_back(su);
            }
        }
    }
    if (!haveMem && L.DeviceGetMemoryInfo) {
        NvmlMemoryV1 m;
        memset(&m, 0, sizeof(m));
        memRc = L.DeviceGetMemoryInfo(g.dev, &m);
        if (memRc == NVML_OK && m.total > 0) {
            out.mem_total_mib.set((double)m.total / (1024.0 * 1024.0));
            out.mem_used_mib.set((double)m.used / (1024.0 * 1024.0));
            haveMem = true;
        }
    }
    SubUnit msu;
    msu.owner = "GPU" + to_string(idx);
    if (haveMem) {
        out.mem_kind = "Dedicated";
    } else if (memRc == NVML_NOT_SUPPORTED && nvml_is_integrated(g.pci_dev_id >> 16)) {
        // GB10 (DGX Spark), Jetson Thor: the GPU is integrated, has no
        // framebuffer, and shares one pool with the CPU, so NVML declines the
        // query by design.  That pool IS the GPU's memory, so the row shows
        // exactly what the CPU row shows, from the same read.
        out.mem_kind = "Shared";
        Opt total, used;
        system_mem_mib(total, used);
        if (total.has) out.mem_total_mib = total;
        if (used.has)  out.mem_used_mib  = used;
        msu.name = "unified memory: shared with the CPU";
        out.subs.push_back(msu);
    } else {
        // The query was refused, not declined.  Leave whatever the caller
        // already had (DXGI and PDH on Windows) rather than substituting the
        // host's RAM for a discrete card's VRAM.
        msu.name = memRc == NVML_NO_PERMISSION ? "memory: NVML query needs permission"
                 : memRc == NVML_NOT_SUPPORTED ? "memory: not reported by NVML"
                                               : "memory: NVML query failed";
        out.subs.push_back(msu);
    }

    // ---- temperature ----
    if (L.DeviceGetTemperatureV) {          // nvmlDeviceGetTemperature is deprecated in NVML 13
        NvmlTemperatureV1 t;
        memset(&t, 0, sizeof(t));
        t.version    = NVML_TEMPERATURE_V1;
        t.sensorType = 0;                   // NVML_TEMPERATURE_GPU
        if (L.DeviceGetTemperatureV(g.dev, &t) == NVML_OK) out.temp_c.set((double)t.temperature);
    }
    if (!out.temp_c.has && L.DeviceGetTemperature) {
        unsigned int c = 0;
        if (L.DeviceGetTemperature(g.dev, 0, &c) == NVML_OK) out.temp_c.set((double)c);
    }

    // ---- power (milliwatts throughout) ----
    if (L.DeviceGetPowerUsage) {
        unsigned int mw = 0;
        if (L.DeviceGetPowerUsage(g.dev, &mw) == NVML_OK) out.power_w.set(mw / 1000.0);
    }
    // The enforced limit is what nvidia-smi shows after the cap in Pwr:Usage/Cap:
    // it folds in every limiter, including out-of-band ones.
    if (L.DeviceGetEnforcedPowerLimit) {
        unsigned int mw = 0;
        if (L.DeviceGetEnforcedPowerLimit(g.dev, &mw) == NVML_OK && mw > 0)
            out.power_limit_w.set(mw / 1000.0);
    }
    if (!out.power_limit_w.has && L.DeviceGetPowerManagementLimit) {
        unsigned int mw = 0;
        if (L.DeviceGetPowerManagementLimit(g.dev, &mw) == NVML_OK && mw > 0)
            out.power_limit_w.set(mw / 1000.0);
    }

    // ---- clocks ----
    if (L.DeviceGetClockInfo) {
        unsigned int mhz = 0;
        if (L.DeviceGetClockInfo(g.dev, NVML_CLOCK_SM, &mhz) == NVML_OK) out.clock_cur_mhz.set(mhz);
        else if (L.DeviceGetClockInfo(g.dev, NVML_CLOCK_GRAPHICS, &mhz) == NVML_OK)
            out.clock_cur_mhz.set(mhz);
    }
    if (L.DeviceGetMaxClockInfo) {
        unsigned int mhz = 0;
        if (L.DeviceGetMaxClockInfo(g.dev, NVML_CLOCK_SM, &mhz) == NVML_OK) out.clock_max_mhz.set(mhz);
        else if (L.DeviceGetMaxClockInfo(g.dev, NVML_CLOCK_GRAPHICS, &mhz) == NVML_OK)
            out.clock_max_mhz.set(mhz);
    }
    if (L.DeviceGetClockInfo) {             // memory clock as a sub-unit
        unsigned int cur = 0, mx = 0;
        bool haveCur = L.DeviceGetClockInfo(g.dev, NVML_CLOCK_MEM, &cur) == NVML_OK;
        bool haveMax = L.DeviceGetMaxClockInfo &&
                       L.DeviceGetMaxClockInfo(g.dev, NVML_CLOCK_MEM, &mx) == NVML_OK;
        if (haveCur || haveMax) {
            SubUnit su;
            su.owner = "GPU" + to_string(idx);
            su.name  = "memory clock (nvml)";
            if (haveCur) su.clock_mhz.set(cur);
            if (haveMax) su.clock_max_mhz.set(mx);
            out.subs.push_back(su);
        }
    }

    // ---- fan ----
    if (L.DeviceGetFanSpeed) {
        unsigned int pct = 0;
        if (L.DeviceGetFanSpeed(g.dev, &pct) == NVML_OK) {
            SubUnit su;
            su.owner = "GPU" + to_string(idx);
            // A percentage of maximum noise tolerance; it can legitimately exceed 100.
            su.name  = sfmt("fan: %u%% of max", pct);
            out.subs.push_back(su);
        }
    }
    nvml_fill_details(L, g, out, idx);
}

// Unprivileged NVML details - what `nvidia-smi -q` shows without root.  Every
// call is optional: a missing symbol (older driver) or NOT_SUPPORTED (GeForce,
// MIG, GB10 / Thor) simply leaves that line out.  Nothing here is estimated.
static void nvml_fill_details(NvmlLib& L, NvGpu& g, Device& out, int idx) {
    const string owner = "GPU" + to_string(idx);
    auto add = [&](const string& name, Opt util = Opt(), Opt clk = Opt(), Opt pw = Opt()) {
        SubUnit su; su.owner = owner; su.name = name;
        su.util_pct = util; su.clock_mhz = clk; su.power_w = pw;
        out.subs.push_back(su);
    };

    // ---- static facts, read once ----
    if (!g.statics_read) {
        g.statics_read = true;
        char vb[64] = {0};
        if (L.DeviceGetVbiosVersion && L.DeviceGetVbiosVersion(g.dev, vb, sizeof(vb) - 1) == NVML_OK && vb[0])
            g.vbios = vb;
        static const char* ARCH[] = { "", "", "Kepler", "Maxwell", "Pascal", "Volta", "Turing",
                                      "Ampere", "Ada", "Hopper", "Blackwell", "", "", "Rubin" };
        string parts;
        unsigned int v = 0;
        if (L.DeviceGetArchitecture && L.DeviceGetArchitecture(g.dev, &v) == NVML_OK &&
            v < sizeof(ARCH) / sizeof(*ARCH) && ARCH[v][0])
            parts = ARCH[v];
        if (L.DeviceGetNumGpuCores && L.DeviceGetNumGpuCores(g.dev, &v) == NVML_OK && v > 0)
            parts += (parts.empty() ? "" : ", ") + sfmt("%u CUDA cores", v);
        if (L.DeviceGetMemoryBusWidth && L.DeviceGetMemoryBusWidth(g.dev, &v) == NVML_OK && v > 0)
            parts += (parts.empty() ? "" : ", ") + sfmt("%u-bit memory bus", v);
        g.static_line = parts;
        unsigned int mn = 0, mx = 0, df = 0;
        bool haveC = L.DeviceGetPowerManagementLimitConstraints &&
                     L.DeviceGetPowerManagementLimitConstraints(g.dev, &mn, &mx) == NVML_OK && mx > 0;
        bool haveD = L.DeviceGetPowerManagementDefaultLimit &&
                     L.DeviceGetPowerManagementDefaultLimit(g.dev, &df) == NVML_OK && df > 0;
        if (haveC || haveD) {
            g.limits_line = "power limit";
            if (haveD) g.limits_line += sfmt(" default %.0f W", df / 1000.0);
            if (haveC) g.limits_line += sfmt(", range %.0f-%.0f W", mn / 1000.0, mx / 1000.0);
        }
        // Absolute thresholds (types SLOWDOWN=1, SHUTDOWN=0).  The T.Limit
        // field values are OFFSETS and are deliberately not used here.
        unsigned int slow = 0, shut = 0;
        bool hs = L.DeviceGetTemperatureThreshold && L.DeviceGetTemperatureThreshold(g.dev, 1, &slow) == NVML_OK && slow > 0;
        bool hd = L.DeviceGetTemperatureThreshold && L.DeviceGetTemperatureThreshold(g.dev, 0, &shut) == NVML_OK && shut > 0;
        if (hs || hd)
            g.thresh_line = string("temp limits:") + (hs ? sfmt(" slowdown %uC", slow) : "")
                          + (hd ? sfmt(" shutdown %uC", shut) : "");
    }
    if (!g.vbios.empty() && out.firmware_ver.empty()) out.firmware_ver = "VBIOS " + g.vbios;
    if (!g.static_line.empty()) add(g.static_line);
    if (!g.limits_line.empty()) add(g.limits_line);
    if (!g.thresh_line.empty()) add(g.thresh_line);

    // ---- performance state and why the clocks are where they are ----
    {
        int ps = -1;
        string line;
        if (L.DeviceGetPerformanceState && L.DeviceGetPerformanceState(g.dev, &ps) == NVML_OK &&
            ps >= 0 && ps <= 15)
            line = sfmt("P%d", ps);
        unsigned long long r = 0, sup = ~0ULL;
        if (L.DeviceGetClocksEventReasons && L.DeviceGetClocksEventReasons(g.dev, &r) == NVML_OK) {
            if (L.DeviceGetSupportedClocksEventReasons) {
                unsigned long long m = 0;
                if (L.DeviceGetSupportedClocksEventReasons(g.dev, &m) == NVML_OK) sup = m;
            }
            r &= sup;
            static const struct { unsigned long long bit; const char* tag; } RS[] = {
                {0x1, "idle"}, {0x2, "app-clocks"}, {0x4, "sw-power-cap"}, {0x8, "hw-slowdown"},
                {0x10, "sync-boost"}, {0x20, "sw-thermal"}, {0x40, "hw-thermal"},
                {0x80, "hw-power-brake"}, {0x100, "display-clock"} };
            string tags;
            for (const auto& e : RS) if (r & e.bit) tags += string(tags.empty() ? "" : " ") + e.tag;
            line += string(line.empty() ? "" : "  ") + "clocks limited by: " + (tags.empty() ? "nothing" : tags);
        }
        if (!line.empty()) add("perf state " + line);
    }

    // ---- average power over the interval, from the energy counter ----
    // GetPowerUsage is a short-window reading; the mJ counter (Volta+) gives
    // the true mean between two samples.  A counter that went backwards
    // (driver reload) or a too-short interval gives N/A, not a number.
    if (L.DeviceGetTotalEnergyConsumption) {
        unsigned long long mj = 0;
        if (L.DeviceGetTotalEnergyConsumption(g.dev, &mj) == NVML_OK) {
            int64_t t = now_ns_mono();
            if (g.have_prev_mj && mj >= g.prev_mj && t - g.prev_mj_ns > 50000000LL) {
                double w = (double)(mj - g.prev_mj) / ((t - g.prev_mj_ns) / 1e6);   // mJ/ms = W
                if (w >= 0 && w < 5000) add("power, interval average (energy counter)", Opt(), Opt(), Opt(w));
            }
            g.prev_mj = mj; g.prev_mj_ns = t; g.have_prev_mj = true;
        }
    }

    // ---- field values: memory temperature, Grace module power, PCIe bytes ----
    if (L.DeviceGetFieldValues) {
        NvmlFieldValue fv[5];                   // one spare entry, see nvml_init
        memset(fv, 0, sizeof(fv));
        fv[0].fieldId = 82;                     // NVML_FI_DEV_MEMORY_TEMP (C)
        fv[1].fieldId = 186; fv[1].scopeId = 1; // POWER_INSTANT, MODULE scope (Grace: CPU+GPU)
        fv[2].fieldId = 197;                    // PCIE_COUNT_TX_BYTES
        fv[3].fieldId = 198;                    // PCIE_COUNT_RX_BYTES
        if (L.DeviceGetFieldValues(g.dev, 4, fv) == NVML_OK) {
            auto asU64 = [](const NvmlFieldValue& f, unsigned long long& o) {
                switch (f.valueType) {
                    case 1: o = f.value.ui;  return true;
                    case 2: o = f.value.ul;  return true;
                    case 3: o = f.value.ull; return true;
                    case 6: o = f.value.us;  return true;
                    case 5: if (f.value.si < 0) return false; o = (unsigned long long)f.value.si; return true;
                    case 4: if (f.value.sll < 0) return false; o = (unsigned long long)f.value.sll; return true;
                    default: return false;
                }
            };
            unsigned long long v = 0;
            if (fv[0].nvmlReturn == NVML_OK && asU64(fv[0], v) && v > 0 && v < 150)
                add(sfmt("memory temperature %lluC", v));
            if (fv[1].nvmlReturn == NVML_OK && asU64(fv[1], v) && v > 0)
                add("module power (CPU+GPU+memory)", Opt(), Opt(), Opt(v / 1000.0));
            unsigned long long tx = 0, rx = 0;
            if (fv[2].nvmlReturn == NVML_OK && fv[3].nvmlReturn == NVML_OK &&
                asU64(fv[2], tx) && asU64(fv[3], rx)) {
                int64_t t = now_ns_mono();
                if (g.have_prev_pcie && tx >= g.prev_tx && rx >= g.prev_rx && t > g.prev_pcie_ns) {
                    double dt = (t - g.prev_pcie_ns) / 1e9;
                    add(sfmt("pcie traffic tx %.0f / rx %.0f MiB/s",
                             (tx - g.prev_tx) / dt / 1048576.0, (rx - g.prev_rx) / dt / 1048576.0));
                }
                g.prev_tx = tx; g.prev_rx = rx; g.prev_pcie_ns = t; g.have_prev_pcie = true;
            }
        }
    }

    // ---- PCIe link: idle downtraining (Gen1) is normal, not a fault ----
    {
        unsigned int cg = 0, cw = 0, mg = 0, mw = 0;
        bool c = L.DeviceGetCurrPcieLinkGeneration && L.DeviceGetCurrPcieLinkWidth &&
                 L.DeviceGetCurrPcieLinkGeneration(g.dev, &cg) == NVML_OK &&
                 L.DeviceGetCurrPcieLinkWidth(g.dev, &cw) == NVML_OK && cg && cw;
        bool m = L.DeviceGetMaxPcieLinkGeneration && L.DeviceGetMaxPcieLinkWidth &&
                 L.DeviceGetMaxPcieLinkGeneration(g.dev, &mg) == NVML_OK &&
                 L.DeviceGetMaxPcieLinkWidth(g.dev, &mw) == NVML_OK && mg && mw;
        if (c) add(sfmt("pcie link Gen%u x%u", cg, cw) + (m ? sfmt(" (max Gen%u x%u)", mg, mw) : string()));
    }

    // ---- media engines ----
    {
        struct { int (*fn)(NvmlDevice, unsigned int*, unsigned int*); const char* tag; } E[] = {
            { L.DeviceGetEncoderUtilization, "enc" }, { L.DeviceGetDecoderUtilization, "dec" },
            { L.DeviceGetJpgUtilization, "jpg" },     { L.DeviceGetOfaUtilization, "ofa" } };
        for (const auto& e : E) {
            unsigned int pct = 0, per = 0;
            if (e.fn && e.fn(g.dev, &pct, &per) == NVML_OK && pct <= 100)
                add(string("engine ") + e.tag, Opt((double)pct));
        }
    }

    // ---- additional fans (the first is already shown) ----
    if (L.DeviceGetNumFans && L.DeviceGetFanSpeedV2) {
        unsigned int n = 0;
        if (L.DeviceGetNumFans(g.dev, &n) == NVML_OK && n > 1 && n <= 16)
            for (unsigned int i = 1; i < n; i++) {
                unsigned int pct = 0;
                if (L.DeviceGetFanSpeedV2(g.dev, i, &pct) == NVML_OK)
                    add(sfmt("fan%u: %u%% of max", i + 1, pct));
            }
    }

    // ---- memory health (datacenter / workstation parts) ----
    {
        int cur = 0, pend = 0;
        if (L.DeviceGetEccMode && L.DeviceGetEccMode(g.dev, &cur, &pend) == NVML_OK && cur == 1) {
            unsigned long long unc = 0;
            if (L.DeviceGetTotalEccErrors && L.DeviceGetTotalEccErrors(g.dev, 1, 0, &unc) == NVML_OK)
                add(sfmt("ECC on: %llu uncorrected (volatile)", unc));
            else
                add("ECC on");
        }
        unsigned int rc = 0, ru = 0, rp = 0, rf = 0;
        if (L.DeviceGetRemappedRows && L.DeviceGetRemappedRows(g.dev, &rc, &ru, &rp, &rf) == NVML_OK)
            add(sfmt("remapped rows: %u correctable, %u uncorrectable%s%s", rc, ru,
                     rp ? ", RESET PENDING" : "", rf ? ", REMAP FAILED" : ""));
    }
}

// ============================================================================
// ============================================================================
//                              LINUX BACKEND
// ============================================================================
// ============================================================================
#if !IS_WINDOWS

// ---------------------------------------------------------------- CPU -------
struct CpuTimes { long long user=0, nice=0, sys=0, idle=0, iowait=0, irq=0, softirq=0, steal=0; };

static map<string, CpuTimes> read_proc_stat() {
    map<string, CpuTimes> r;
    ifstream f("/proc/stat");
    string line;
    while (getline(f, line)) {
        if (line.rfind("cpu", 0) != 0) break;
        istringstream iss(line);
        string label; iss >> label;
        CpuTimes t;
        iss >> t.user >> t.nice >> t.sys >> t.idle >> t.iowait >> t.irq >> t.softirq >> t.steal;
        r[label] = t;
    }
    return r;
}

static double cpu_delta_pct(const CpuTimes& a, const CpuTimes& b) {
    long long idleA = a.idle + a.iowait, idleB = b.idle + b.iowait;
    long long totA = a.user+a.nice+a.sys+a.idle+a.iowait+a.irq+a.softirq+a.steal;
    long long totB = b.user+b.nice+b.sys+b.idle+b.iowait+b.irq+b.softirq+b.steal;
    long long dt = totB - totA, di = idleB - idleA;
    if (dt <= 0) return 0.0;
    double p = 100.0 * (dt - di) / (double)dt;
    return p < 0 ? 0 : (p > 100 ? 100 : p);
}

// ============================================================
// Driver / firmware / runtime versions (Linux)
// ============================================================
//
// DRM_IOCTL_VERSION works on any DRM or accel node and needs no root, so it is
// the authoritative source for the bound driver's identity.  struct drm_version
// is restated here to avoid a libdrm dependency.
//   include/uapi/drm/drm.h:  #define DRM_IOCTL_VERSION DRM_IOWR(0x00, struct drm_version)
struct XpuDrmVersion {
    int    version_major, version_minor, version_patchlevel;
    size_t name_len; char* name;
    size_t date_len; char* date;
    size_t desc_len; char* desc;
};
#define XPU_DRM_IOCTL_VERSION _IOWR('d', 0x00, struct XpuDrmVersion)

// include/uapi/drm/ivpu_accel.h
struct XpuIvpuParam { uint32_t param; uint32_t index; uint64_t value; };
#define XPU_DRM_COMMAND_BASE            0x40
#define XPU_DRM_IOCTL_IVPU_GET_PARAM    _IOWR('d', XPU_DRM_COMMAND_BASE + 0x00, struct XpuIvpuParam)
#define XPU_IVPU_PARAM_DEVICE_REVISION  1
#define XPU_IVPU_PARAM_CORE_CLOCK_RATE  3
#define XPU_IVPU_PARAM_FW_API_VERSION   8

struct DrmIdent { string name, desc; int major = 0, minor = 0, patch = 0; bool ok = false; };

static DrmIdent drm_ident(const string& devnode) {
    DrmIdent id;
    int fd = open(devnode.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return id;
    auto retry_ioctl = [](int f, unsigned long req, void* arg) {
        int r;
        do { r = ioctl(f, req, arg); } while (r < 0 && errno == EINTR);
        return r;
    };
    XpuDrmVersion v;
    memset(&v, 0, sizeof(v));
    // Pass 1: the kernel fills in the three *_len fields (excluding the NUL).
    if (retry_ioctl(fd, XPU_DRM_IOCTL_VERSION, &v) == 0) {
        const size_t n0 = v.name_len, d0 = v.date_len, e0 = v.desc_len;
        vector<char> nbuf(n0 + 1, 0), dbuf(d0 + 1, 0), ebuf(e0 + 1, 0);
        v.name = nbuf.data(); v.date = dbuf.data(); v.desc = ebuf.data();
        if (retry_ioctl(fd, XPU_DRM_IOCTL_VERSION, &v) == 0) {
            // The kernel rewrites *_len on every call and never NUL-terminates,
            // so clamp back to the buffers actually allocated in pass 1.
            nbuf[min(v.name_len, n0)] = 0;
            dbuf[min(v.date_len, d0)] = 0;
            ebuf[min(v.desc_len, e0)] = 0;
            id.name  = nbuf.data();
            id.desc  = ebuf.data();
            id.major = v.version_major;
            id.minor = v.version_minor;
            id.patch = v.version_patchlevel;
            id.ok    = !id.name.empty();
        }
    }
    close(fd);
    return id;
}

// ------------------------------------------------------------ VRAM ---------
// There is NO sysfs path for Intel VRAM in mainline: xe's tile sysfs exposes
// only frequency, and i915 has never had mem_info_vram_*.  The only supported
// interface is a query ioctl on the render node, which needs no root for the
// total.  "used" is gated on CAP_PERFMON in both drivers:
//   xe   - zeroes the field for unprivileged callers   (xe_query.c, 6.12-6.17;
//          filled for everyone from 6.18, so a non-zero value is always real)
//   i915 - returns unallocated_size == probed_size     (i915_query.c)
// so an unprivileged process cannot distinguish "empty" from "not allowed".

// --- xe: include/uapi/drm/xe_drm.h ---
struct XpuXeDeviceQuery {                    // 40 bytes
    uint64_t extensions; uint32_t query; uint32_t size; uint64_t data; uint64_t reserved[2];
};
struct XpuXeMemRegion {                      // 88 bytes
    uint16_t mem_class; uint16_t instance; uint32_t min_page_size;
    uint64_t total_size, used, cpu_visible_size, cpu_visible_used;
    uint64_t reserved[6];
};
struct XpuXeQueryMemRegionsHdr { uint32_t num_mem_regions; uint32_t pad; };   // 8 bytes
#define XPU_DRM_IOCTL_XE_DEVICE_QUERY   _IOWR('d', XPU_DRM_COMMAND_BASE + 0x00, struct XpuXeDeviceQuery)
#define XPU_XE_QUERY_MEM_REGIONS        1
#define XPU_XE_MEM_REGION_CLASS_VRAM    1

// --- i915: include/uapi/drm/i915_drm.h ---
struct XpuI915Query      { uint32_t num_items; uint32_t flags; uint64_t items_ptr; };        // 16
struct XpuI915QueryItem  { uint64_t query_id; int32_t length; uint32_t flags; uint64_t data_ptr; }; // 24
struct XpuI915MemRegionInfo {                // 88 bytes
    uint16_t memory_class; uint16_t memory_instance; uint32_t rsvd0;
    uint64_t probed_size, unallocated_size;
    uint64_t probed_cpu_visible_size, unallocated_cpu_visible_size;
    uint64_t rsvd1[6];
};
struct XpuI915QueryMemRegionsHdr { uint32_t num_regions; uint32_t rsvd[3]; };                // 16
#define XPU_DRM_IOCTL_I915_QUERY        _IOWR('d', XPU_DRM_COMMAND_BASE + 0x39, struct XpuI915Query)
#define XPU_I915_QUERY_MEMORY_REGIONS   4
#define XPU_I915_MEMORY_CLASS_DEVICE    1

struct VramInfo {
    Opt  total_mib;
    Opt  used_mib;
    bool used_privileged = false;   // false => the value could not be trusted
};

static VramInfo query_vram_xe(int fd) {
    VramInfo vi;
    XpuXeDeviceQuery q;
    memset(&q, 0, sizeof(q));
    q.query = XPU_XE_QUERY_MEM_REGIONS;
    if (ioctl(fd, XPU_DRM_IOCTL_XE_DEVICE_QUERY, &q) != 0 || q.size < sizeof(XpuXeQueryMemRegionsHdr))
        return vi;
    vector<uint8_t> buf(q.size, 0);
    q.data = (uint64_t)(uintptr_t)buf.data();
    // xe demands the exact size it reported; over-allocating is rejected.
    if (ioctl(fd, XPU_DRM_IOCTL_XE_DEVICE_QUERY, &q) != 0) return vi;

    auto* hdr = (XpuXeQueryMemRegionsHdr*)buf.data();
    uint64_t total = 0, used = 0;
    bool anyVram = false, anyUsed = false;
    for (uint32_t i = 0; i < hdr->num_mem_regions; i++) {
        size_t off = sizeof(XpuXeQueryMemRegionsHdr) + (size_t)i * sizeof(XpuXeMemRegion);
        if (off + sizeof(XpuXeMemRegion) > buf.size()) break;
        auto* r = (XpuXeMemRegion*)(buf.data() + off);
        if (r->mem_class != XPU_XE_MEM_REGION_CLASS_VRAM) continue;   // match class, not index
        total += r->total_size;
        used  += r->used;
        anyVram = true;
        if (r->used > 0) anyUsed = true;
    }
    if (anyVram && total > 0) vi.total_mib.set((double)total / (1024.0 * 1024.0));
    // 6.18+ fills "used" for every caller, so a zero there is a real zero.
    if (anyUsed || (anyVram && (geteuid() == 0 || kernel_at_least(6, 18)))) {
        vi.used_mib.set((double)used / (1024.0 * 1024.0));
        vi.used_privileged = true;
    }
    return vi;
}

static VramInfo query_vram_i915(int fd) {
    VramInfo vi;
    XpuI915QueryItem item;
    memset(&item, 0, sizeof(item));
    item.query_id = XPU_I915_QUERY_MEMORY_REGIONS;
    XpuI915Query q;
    memset(&q, 0, sizeof(q));
    q.num_items = 1;
    q.items_ptr = (uint64_t)(uintptr_t)&item;
    // The ioctl returns 0 even when the item fails; the error lands in length.
    if (ioctl(fd, XPU_DRM_IOCTL_I915_QUERY, &q) != 0 || item.length <= 0) return vi;

    vector<uint8_t> buf((size_t)item.length, 0);   // must be zeroed: kernel validates rsvd[]
    item.data_ptr = (uint64_t)(uintptr_t)buf.data();
    if (ioctl(fd, XPU_DRM_IOCTL_I915_QUERY, &q) != 0 || item.length <= 0) return vi;

    auto* hdr = (XpuI915QueryMemRegionsHdr*)buf.data();
    uint64_t total = 0, used = 0;
    bool anyVram = false, anyUsed = false;
    for (uint32_t i = 0; i < hdr->num_regions; i++) {
        size_t off = sizeof(XpuI915QueryMemRegionsHdr) + (size_t)i * sizeof(XpuI915MemRegionInfo);
        if (off + sizeof(XpuI915MemRegionInfo) > buf.size()) break;
        auto* r = (XpuI915MemRegionInfo*)(buf.data() + off);
        if (r->memory_class != XPU_I915_MEMORY_CLASS_DEVICE) continue;
        total += r->probed_size;
        anyVram = true;
        // unallocated_size == probed_size means either "idle" or "not allowed".
        if (r->unallocated_size <= r->probed_size) {
            uint64_t u = r->probed_size - r->unallocated_size;
            used += u;
            if (u > 0) anyUsed = true;
        }
    }
    if (anyVram && total > 0) vi.total_mib.set((double)total / (1024.0 * 1024.0));
    if (anyUsed || (anyVram && geteuid() == 0)) {
        vi.used_mib.set((double)used / (1024.0 * 1024.0));
        vi.used_privileged = true;
    }
    return vi;
}

static VramInfo query_vram(const string& devnode, const string& driver) {
    VramInfo vi;
    if (devnode.empty()) return vi;
    int fd = open(devnode.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return vi;
    if      (driver == "xe")   vi = query_vram_xe(fd);
    else if (driver == "i915") vi = query_vram_i915(fd);
    else {
        vi = query_vram_xe(fd);                       // try both; harmless if unsupported
        if (!vi.total_mib.has) vi = query_vram_i915(fd);
    }
    close(fd);
    return vi;
}

// ------------------------------------------------- GPU name resolution -----
// Three sources, consulted until one returns an actual model name:
//   1. The vendor runtime, where there is one - NVML on NVIDIA, DXGI on Windows.
//      Always authoritative; the tables below never override it.
//   2. GENERATED - the graphics rows of upstream pci.ids, compiled in, so that
//      a machine whose installed /usr/share/hwdata/pci.ids is a year out of
//      date still names an Arc Pro B70, a Radeon AI PRO R9700 or an RTX 5090.
//   3. CURATED - hand-checked entries for the rows upstream still records as a
//      bare "Intel Graphics", plus friendlier names for GB10 and Jetson Thor.
// The installed pci.ids is consulted separately, before these tables, and is
// discarded when it answers with something generic.
struct PciName { uint16_t id; const char* name; };

static const char* pci_table_lookup(const PciName* t, size_t n, uint16_t id) {
    for (size_t i = 0; i < n; i++) if (t[i].id == id) return t[i].name;
    return nullptr;
}

// ---- curated: ONLY where upstream pci.ids is missing an ID or names it worse ----------
//
// Invariant: every entry here has been checked against the generated table above.  A guess
// that upstream contradicts is worse than useless - upstream named the Panther Lake b08x
// block Arc B370/B390 while a hand-written "Arc Graphics (Panther Lake)" sat in front of it
// and hid that.  If upstream gains a better name for one of these, delete the row.
static const PciName INTEL_GPU_NEW[] = {
    // Not in upstream pci.ids; named by Intel's compute-runtime (2bb965329d).
    {0xe209,"Arc B580"},
    // Panther Lake-H: kernel 7.4 (aee2d33da882) and compute-runtime; not in pci.ids yet.
    {0xb0a1,"Panther Lake Graphics"},
    // NPUs upstream lacks or names only by series (kernel drivers/accel/ivpu/ivpu_drv.h).
    {0xfd3e,"Wildcat Lake NPU"},                // PCI_DEVICE_ID_WCL, kernel 6.17
    {0xd71d,"Nova Lake NPU"},                   // PCI_DEVICE_ID_NVL, kernel 6.19; upstream: "Series 4"
    // Nova Lake iGPU.  NVL-S is in xe since 6.19 (force_probe until 7.3),
    // NVL-P since 7.1 and still force_probe; d754-d757 are pci.ids-only so
    // far.  Upstream carries bare segment tags ("NVL-S") that the generator
    // skips; no marketing names exist yet.
    {0xd740,"Nova Lake-S Graphics"}, {0xd741,"Nova Lake-U Graphics"},
    {0xd742,"Nova Lake-H Graphics"}, {0xd743,"Nova Lake-HX Graphics"},
    {0xd745,"Nova Lake-HX Graphics"},{0xd74a,"Nova Lake-S Graphics"},
    {0xd74b,"Nova Lake-S Graphics"},
    {0xd750,"Nova Lake-P Graphics"}, {0xd751,"Nova Lake-P Graphics"},
    {0xd752,"Nova Lake-P Graphics"}, {0xd753,"Nova Lake-P Graphics"},
    {0xd754,"Nova Lake-P Graphics"}, {0xd755,"Nova Lake-P Graphics"},
    {0xd756,"Nova Lake-P Graphics"}, {0xd757,"Nova Lake-P Graphics"},
    {0xd75f,"Nova Lake-P Graphics"},
    // Crescent Island, the Xe3P data-centre inference card.  Upstream: "CRI".
    {0x674c,"Crescent Island"}, {0x674d,"Crescent Island"}, {0x674e,"Crescent Island"},
    {0x674f,"Crescent Island"}, {0x6750,"Crescent Island"},
    // Further CRI IDs from compute-runtime (3563fb54a4, fbaf38fbdb); kernel has
    // only 674c-6750 so far.  Sold as "Intel GPU D Series"; no per-ID SKU map.
    {0x6751,"Crescent Island"}, {0x6754,"Crescent Island"}, {0x6755,"Crescent Island"},
    {0x6756,"Crescent Island"},
};

static const PciName AMD_GPU_NEW[] = {
    // pci.ids 2026.11.14 rows newer than the generated table below.
    {0x1681,"Radeon 660M / 680M"},              // was "Radeon 680M", wrong on 660M parts
    {0x15bf,"Radeon 740M / 760M / 780M"},       // Phoenix
    {0x15c8,"Radeon 740M"},                     // Phoenix 2
    {0x1900,"Radeon 760M / 780M"},              // Hawk Point
    {0x1901,"Radeon 740M"},                     // Hawk Point 2
    {0x1902,"Radeon 820M / 840M"},              // Krackan 2 (was a guess, now upstream)
    {0x1586,"Radeon 8050S / 8060S"},              // Strix Halo; upstream lists three names in one
};

// AMD XDNA NPU.  The NPU is a function of the AMD *host* device, vendor 0x1022
// - not 0x1002 like the GPU.  The die is NOT derivable from the PCI ID: 17f0
// covers Strix, Strix Halo, Krackan 1/2 and Gorgon Point 1/2/3, and the kernel
// tells them apart by the AIE2 revision the FIRMWARE reports (npu4_rev_vbnv_tbl),
// publishing the result in the device's sysfs "vbnv" ("NPU Strix Halo").  So
// vbnv is read first; this table is only the family fallback, by device ID
// alone (drivers/accel/amdxdna/amdxdna_pci_drv.c):
//   1502          npu1   Phoenix / Hawk Point (XDNA)
//   17f0          npu4-6 XDNA 2 (Ryzen AI 300 and later)
//   17f2 / 1b0b   npu3   AIE4 physical function (kernel 7.2+)
//   17f3 / 1b0c   npu3   AIE4 virtual function
//   17f1 / 1b0a   npu9-11 AIE4 "classic" function (out-of-tree amd/xdna-driver)
// vbnv die names so far: Strix, Strix Halo, Krackan 1/2, Gorgon Point 1/2/3 and
// (7.4, AIE2 revision 9) Gorgon Halo.
static const PciName AMD_NPU_IDS[] = {
    {0x17f1,"Ryzen AI NPU (AIE4)"},   {0x1b0a,"Ryzen AI NPU (AIE4)"},
    {0x1502,"Phoenix/Hawk Point NPU (XDNA)"},
    {0x17f0,"Ryzen AI NPU (XDNA 2)"},
    {0x17f2,"Ryzen AI NPU (AIE4)"},   {0x1b0b,"Ryzen AI NPU (AIE4)"},
    {0x17f3,"Ryzen AI NPU (AIE4 VF)"},{0x1b0c,"Ryzen AI NPU (AIE4 VF)"},
};

// "NPU Strix Halo" -> "Strix Halo NPU".  The driver's default strings
// ("RyzenAI-npu4") name no die and are left to the family table.
static string amd_npu_name(const string& vbnv, const string& d4) {
    string v = trim(vbnv);
    if (v.rfind("NPU ", 0) == 0 && v.size() > 4) return v.substr(4) + " NPU";
    uint16_t id = (uint16_t)strtoul(d4.c_str(), nullptr, 16);
    const char* f = pci_table_lookup(AMD_NPU_IDS, sizeof(AMD_NPU_IDS)/sizeof(*AMD_NPU_IDS), id);
    return f ? string(f) : string();
}

// Generated from upstream pci.ids 2026.08.22 (graphics rows changed in 2026.09.25 applied): the graphics rows for this vendor.
// Consulted when the vendor runtime is absent; a name here beats a stale
// installed /usr/share/hwdata/pci.ids, which can lag new silicon by a year.
// A bracket alias that names no model ("[Intel Graphics]") is replaced by the
// codename in front of it, so a Panther Lake iGPU reads "Panther Lake Graphics"
// rather than a bare "Intel Graphics" shared by nine generations of silicon.
static const PciName INTEL_GPU_IDS[] = {
    {0x0042,"Core Processor Graphics"},
    {0x0046,"Core Processor Graphics"},
    {0x004a,"Core Processor Graphics"},
    {0x0102,"2nd Generation Core Processor Family Graphics"},
    {0x0106,"2nd Generation Core Processor Family Graphics"},
    {0x010a,"Xeon E3-1200 Processor Family Graphics"},
    {0x010b,"Xeon E3-1200/2nd Generation Core Processor Family Graphics"},
    {0x010e,"Xeon E3-1200/2nd Generation Core Processor Family Graphics"},
    {0x0112,"2nd Generation Core Processor Family Graphics"},
    {0x0116,"2nd Generation Core Processor Family Graphics"},
    {0x0122,"2nd Generation Core Processor Family Graphics"},
    {0x0126,"2nd Generation Core Processor Family Graphics"},
    {0x0152,"Xeon E3-1200 v2/3rd Gen Core processor Graphics"},
    {0x015e,"Xeon E3-1200 v2/3rd Gen Core processor Graphics"},
    {0x016a,"Xeon E3-1200 v2/3rd Gen Core processor Graphics"},
    {0x0172,"Xeon E3-1200 v2/3rd Gen Core processor Graphics"},
    {0x0176,"3rd Gen Core processor Graphics"},
    {0x0402,"Xeon E3-1200 v3/4th Gen Core Processor Graphics"},
    {0x0406,"Haswell Graphics"},
    {0x040a,"Xeon E3-1200 v3 Processor Graphics"},
    {0x0412,"Xeon E3-1200 v3/4th Gen Core Processor Graphics"},
    {0x0416,"4th Gen Core Processor Graphics"},
    {0x041a,"Xeon E3-1200 v3 Processor Graphics"},
    {0x041e,"4th Generation Core Processor Family Graphics"},
    {0x080d,"Moorestown External Displays"},
    {0x08cf,"Atom Processor Z2760 Graphics"},
    {0x0a06,"Haswell-ULT Graphics"},
    {0x0a16,"Haswell-ULT Graphics"},
    {0x0a22,"Haswell-ULT Graphics"},
    {0x0a26,"Haswell-ULT Graphics"},
    {0x0a2a,"Haswell-ULT Graphics"},
    {0x0a2e,"Haswell-ULT Graphics"},
    {0x0b25,"Data Streaming Accelerator (DSA)"},
    {0x0b69,"Data Center GPU Max 1450"},
    {0x0b6e,"Data Center GPU Max 1100C"},
    {0x0bd4,"Data Center GPU Max 1550VG"},
    {0x0bd5,"Data Center GPU Max 1550"},
    {0x0bd6,"Data Center GPU Max 1550"},
    {0x0bd7,"Data Center GPU Max 1350"},
    {0x0bd8,"Data Center GPU Max 1350"},
    {0x0bd9,"Data Center GPU Max 1100"},
    {0x0bda,"Data Center GPU Max 1100"},
    {0x0bdb,"Data Center GPU Max 1100"},
    {0x0be0,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0be1,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0be2,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0be3,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0be4,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0be5,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0be6,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0be7,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0be8,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0be9,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0bea,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0beb,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0bec,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0bed,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0bee,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0bef,"Atom Processor D2xxx/N2xxx Graphics"},
    {0x0cfe,"In-Memory Analytics Accelerator (IAA)"},
    {0x0d12,"Crystal Well Graphics"},
    {0x0d16,"Crystal Well Graphics"},
    {0x0d22,"Crystal Well Integrated Iris Pro Graphics 5200"},
    {0x0d26,"Crystal Well Graphics"},
    {0x0d36,"Crystal Well Graphics"},
    {0x0f31,"Atom Processor Z36xxx/Z37xxx Series Graphics & Display"},
    {0x1240,"82752 (752) AGP Graphics Accelerator"},
    {0x1602,"Broadwell-U Graphics"},
    {0x1606,"Broadwell-U GT1 HD Graphics"},
    {0x160a,"Broadwell-U Graphics"},
    {0x160b,"Broadwell-U Graphics"},
    {0x160d,"Broadwell-U Graphics"},
    {0x160e,"Broadwell-U Graphics"},
    {0x1612,"HD Graphics 5600"},
    {0x1616,"HD Graphics 5500"},
    {0x161a,"Broadwell-U Graphics"},
    {0x161b,"Broadwell-U Graphics"},
    {0x161d,"Broadwell-U Graphics"},
    {0x161e,"HD Graphics 5300"},
    {0x1622,"Iris Pro Graphics 6200"},
    {0x1626,"HD Graphics 6000"},
    {0x162a,"Iris Pro Graphics P6300"},
    {0x162b,"Iris Graphics 6100"},
    {0x162d,"Broadwell-U Graphics"},
    {0x162e,"Broadwell-U Graphics"},
    {0x1632,"Broadwell-U Graphics"},
    {0x1636,"Broadwell-U Graphics"},
    {0x163a,"Broadwell-U Graphics"},
    {0x163b,"Broadwell-U Graphics"},
    {0x163d,"Broadwell-U Graphics"},
    {0x163e,"Broadwell-U Graphics"},
    {0x1902,"HD Graphics 510"},
    {0x1906,"HD Graphics 510"},
    {0x190b,"HD Graphics 510"},
    {0x1912,"HD Graphics 530"},
    {0x1916,"HD Graphics 520"},
    {0x191b,"HD Graphics 530"},
    {0x191d,"HD Graphics P530"},
    {0x191e,"HD Graphics 515"},
    {0x1921,"HD Graphics 520"},
    {0x1923,"HD Graphics 535"},
    {0x1926,"Iris Graphics 540"},
    {0x1927,"Iris Graphics 550"},
    {0x192b,"Iris Graphics 555"},
    {0x192d,"Iris Graphics P555"},
    {0x1932,"Iris Pro Graphics 580"},
    {0x193a,"Iris Pro Graphics P580"},
    {0x193b,"Iris Pro Graphics 580"},
    {0x193d,"Iris Pro Graphics P580"},
    {0x1a12,"Timna CPU Graphics"},
    {0x22b0,"Atom/Celeron/Pentium Processor x5-E8000/J3xxx/N3xxx Graphics"},
    {0x22b1,"Atom/Celeron/Pentium Processor x5-E8000/J3xxx/N3xxx Graphics"},
    {0x2572,"82865G Graphics"},
    {0x2582,"82915G/GV/910GL Graphics"},
    {0x258a,"E7221 Graphics"},
    {0x2592,"Mobile 915GM/GMS/910GML Express Graphics"},
    {0x2772,"82945G/GZ Graphics"},
    {0x2776,"82945G/GZ Graphics"},
    {0x2780,"82915G/GV/GL/910GL [Grantsdale] Graphics"},
    {0x2782,"82915G Graphics"},
    {0x2792,"Mobile 915GM/GMS/910GML Express Graphics"},
    {0x27a2,"Mobile 945GM/GMS, 943/940GML Express Graphics"},
    {0x27a6,"Mobile 945GM/GMS/GME, 943/940GML Express Graphics"},
    {0x27ae,"Mobile 945GSE Express Graphics"},
    {0x2972,"82946GZ/GL Graphics"},
    {0x2973,"82946GZ/GL Graphics"},
    {0x2982,"82G35 Express Graphics"},
    {0x2983,"82G35 Express Graphics"},
    {0x2992,"82Q963/Q965 Graphics"},
    {0x2993,"82Q963/Q965 Graphics"},
    {0x29a2,"82G965 Graphics"},
    {0x29a3,"82G965 Graphics"},
    {0x29b2,"82Q35 Express Graphics"},
    {0x29b3,"82Q35 Express Graphics"},
    {0x29c2,"82G33/G31 Express Graphics"},
    {0x29c3,"82G33/G31 Express Graphics"},
    {0x29d2,"82Q33 Express Graphics"},
    {0x29d3,"82Q33 Express Graphics"},
    {0x2a02,"Mobile GM965/GL960 Graphics (primary)"},
    {0x2a03,"Mobile GM965/GL960 Graphics (secondary)"},
    {0x2a12,"Mobile GME965/GLE960 Graphics"},
    {0x2a13,"Mobile GME965/GLE960 Graphics"},
    {0x2e5b,"Graphics Media Accelerator 500 Graphics"},
    {0x2e61,"CE Media Processor Video Display"},
    {0x3184,"UHD Graphics 605"},
    {0x3185,"UHD Graphics 600"},
    {0x3577,"82830M/MG Graphics"},
    {0x3582,"82852/855GM Graphics"},
    {0x358e,"82854 GMCH Graphics"},
    {0x3e90,"UHD Graphics 610"},
    {0x3e91,"UHD Graphics 630"},
    {0x3e92,"UHD Graphics 630"},
    {0x3e93,"UHD Graphics 610"},
    {0x3e94,"UHD Graphics P630"},
    {0x3e96,"UHD Graphics P630"},
    {0x3e98,"UHD Graphics 630"},
    {0x3e9a,"UHD Graphics P630"},
    {0x3e9b,"UHD Graphics 630"},
    {0x3e9c,"UHD Graphics 610"},
    {0x3ea0,"UHD Graphics 620"},
    {0x3ea1,"UHD Graphics 610"},
    {0x3ea5,"Iris Plus Graphics 655"},
    {0x3ea6,"Iris Plus Graphics 645"},
    {0x3ea8,"Iris Plus Graphics 655"},
    {0x3ea9,"UHD Graphics 620"},
    {0x4100,"Moorestown Graphics and Video"},
    {0x4108,"Atom Processor E6xx Graphics"},
    {0x4109,"Atom Processor E6xx Graphics"},
    {0x410a,"Atom Processor E6xx Graphics"},
    {0x410b,"Atom Processor E6xx Graphics"},
    {0x410c,"Atom Processor E6xx Graphics"},
    {0x410d,"Atom Processor E6xx Graphics"},
    {0x410e,"Atom Processor E6xx Graphics"},
    {0x410f,"Atom Processor E6xx Graphics"},
    {0x4511,"Elkhart Lake Gaussian and Neural Accelerator"},
    {0x4555,"UHD Graphics Gen11 16EU"},
    {0x4571,"UHD Graphics Gen11 32EU"},
    {0x4626,"Alder Lake-P Graphics"},
    {0x4628,"Alder Lake-UP3 GT2 UHD Graphics"},
    {0x462a,"AlderLake-P UHD Graphics"},
    {0x4636,"AlderLake-P UHD Graphics"},
    {0x4638,"AlderLake-P UHD Graphics"},
    {0x463a,"AlderLake-P UHD Graphics"},
    {0x464f,"12th Gen Core Processor Gaussian & Neural Accelerator"},
    {0x467e,"GNA Scoring Accelerator"},
    {0x4680,"UHD Graphics 770"},
    {0x4682,"UHD Graphics 730"},
    {0x4688,"UHD Graphics 770"},
    {0x468a,"Alder Lake-S UHD Graphics"},
    {0x468b,"Alder Lake-S UHD Graphics"},
    {0x4690,"UHD Graphics 770"},
    {0x4692,"UHD Graphics 730"},
    {0x4693,"UHD Graphics 710"},
    {0x46a1,"UHD Graphics"},
    {0x46a3,"Alder Lake-P GT1 UHD Graphics"},
    {0x46a6,"Alder Lake-P GT2 Iris Xe Graphics"},
    {0x46a8,"Alder Lake-UP3 GT2 Iris Xe Graphics"},
    {0x46aa,"Alder Lake-UP4 GT2 Iris Xe Graphics"},
    {0x46b0,"AlderLake-P Iris Xe Graphics"},
    {0x46b1,"AlderLake-P Iris Xe Graphics"},
    {0x46b3,"Alder Lake-UP3 GT1 UHD Graphics"},
    {0x46b6,"AlderLake-P Iris Xe Graphics"},
    {0x46b8,"AlderLake-P Iris Xe Graphics"},
    {0x46ba,"AlderLake-P Iris Xe Graphics"},
    {0x46c1,"AlderLake-M Iris Xe Graphics"},
    {0x46c3,"Alder Lake-UP4 GT1 UHD Graphics"},
    {0x46d0,"Alder Lake-N UHD Graphics"},
    {0x46d1,"Alder Lake-N UHD Graphics"},
    {0x46d2,"Alder Lake-N UHD Graphics"},
    {0x46d3,"Alder Lake-N Graphics"},
    {0x46d4,"Alder Lake-N Graphics"},
    {0x4905,"DG1 Iris Xe MAX Graphics"},
    {0x4906,"DG1 Iris Xe Pod"},
    {0x4907,"Server GPU SG-18M"},
    {0x4908,"DG1 Iris Xe Graphics"},
    {0x4909,"Iris Xe MAX 100"},
    {0x4c8a,"UHD Graphics 750"},
    {0x4c8b,"UHD Graphics 730"},
    {0x4c90,"UHD Graphics P750"},
    {0x4c9a,"RocketLake-S UHD Graphics"},
    {0x4e55,"JasperLake UHD Graphics"},
    {0x4e61,"JasperLake UHD Graphics"},
    {0x4e71,"JasperLake UHD Graphics"},
    {0x4f80,"DG2 Xe Graphics"},
    {0x4f81,"DG2 Xe Graphics"},
    {0x4f82,"DG2 Xe Graphics"},
    {0x4f83,"DG2 Xe Graphics"},
    {0x4f84,"DG2 Xe Graphics"},
    {0x4f85,"DG2 Xe Graphics"},
    {0x4f86,"DG2 Xe Graphics"},
    {0x4f87,"DG2 Xe Graphics"},
    {0x4f88,"DG2 Xe Graphics"},
    {0x4f89,"ACMP Xe Graphics"},
    {0x4f8c,"ACMP Xe Graphics"},
    {0x5002,"LE80578 Graphics Processor Unit"},
    {0x5009,"LE80578 Video Display"},
    {0x5690,"Arc A770M"},
    {0x5691,"Arc A730M"},
    {0x5692,"Arc A550M"},
    {0x5693,"Arc A370M"},
    {0x5694,"Arc A350M"},
    {0x5695,"Iris Xe MAX A200M"},
    {0x5696,"Arc A570M"},
    {0x5697,"Arc A530M"},
    {0x5698,"DG2 Arc Xe Graphics"},
    {0x56a0,"Arc A770"},
    {0x56a1,"Arc A750"},
    {0x56a2,"Arc A580"},
    {0x56a3,"DG2 Arc Xe Graphics"},
    {0x56a4,"DG2 Arc Xe Graphics"},
    {0x56a5,"Arc A380"},
    {0x56a6,"Arc A310"},
    {0x56a7,"DG2 Arc Xe Graphics"},
    {0x56a8,"DG2 Arc Xe Graphics"},
    {0x56a9,"DG2 Arc Xe Graphics"},
    {0x56b0,"Arc Pro A30M"},
    {0x56b1,"Arc Pro A40/A50"},
    {0x56b2,"Arc Pro A60M"},
    {0x56b3,"Arc Pro A60"},
    {0x56ba,"Arc A380E"},
    {0x56bb,"Arc A310E"},
    {0x56bc,"Arc A370E"},
    {0x56bd,"Arc A350E"},
    {0x56be,"Arc A750E"},
    {0x56bf,"Arc A580E"},
    {0x56c0,"Data Center GPU Flex 170"},
    {0x56c1,"Data Center GPU Flex 140"},
    {0x56c2,"Data Center GPU Flex 170V"},
    {0x5902,"HD Graphics 610"},
    {0x5906,"HD Graphics 610"},
    {0x590b,"HD Graphics 610"},
    {0x5912,"HD Graphics 630"},
    {0x5916,"HD Graphics 620"},
    {0x5917,"UHD Graphics 620"},
    {0x591b,"HD Graphics 630"},
    {0x591c,"UHD Graphics 615"},
    {0x591d,"HD Graphics P630"},
    {0x591e,"HD Graphics 615"},
    {0x5921,"HD Graphics 620"},
    {0x5923,"HD Graphics 635"},
    {0x5926,"Iris Plus Graphics 640"},
    {0x5927,"Iris Plus Graphics 650"},
    {0x5a84,"HD Graphics 505"},
    {0x5a85,"HD Graphics 500"},
    {0x6420,"Lunar Lake Graphics"},
    {0x643e,"Lunar Lake NPU"},
    {0x64a0,"Arc Graphics 130V/140V"},
    {0x64b0,"Lunar Lake Graphics"},
    {0x7126,"82810 DC-133 System and Graphics"},
    {0x7128,"82810-M DC-100 System and Graphics"},
    {0x712a,"82810-M DC-133 System and Graphics"},
    {0x7800,"82740 (i740) AGP Graphics Accelerator"},
    {0x7d1d,"Core Ultra 200H/200V NPU"},
    {0x7d40,"Meteor Lake-M Graphics"},
    {0x7d41,"Arrow Lake-U Graphics"},
    {0x7d45,"Meteor Lake-P Graphics"},
    {0x7d51,"Arc Pro 130T/140T"},
    {0x7d55,"Meteor Lake-P Arc Graphics"},
    {0x7d60,"Meteor Lake-M Graphics"},
    {0x7d67,"Arrow Lake-S Graphics"},
    {0x7dd1,"Arrow Lake-P Graphics"},
    {0x7dd5,"Meteor Lake-P Graphics"},
    {0x8108,"US15W/US15X SCH [Poulsbo] Graphics"},
    {0x8109,"US15L/UL11L SCH [Poulsbo] Graphics"},
    {0x8182,"Atom Processor E6xx Graphics"},
    {0x87c0,"UHD Graphics 617"},
    {0x87ca,"UHD Graphics 617"},
    {0x8a11,"GNA Scoring Accelerator Module"},
    {0x8a51,"Iris Plus Graphics G7 (Ice Lake)"},
    {0x8a52,"Iris Plus Graphics G7"},
    {0x8a53,"Iris Plus Graphics G7"},
    {0x8a56,"Iris Plus Graphics G1 (Ice Lake)"},
    {0x8a58,"UHD Graphics G1"},
    {0x8a5a,"Iris Plus Graphics G4 (Ice Lake)"},
    {0x8a5c,"Iris Plus Graphics G4 (Ice Lake)"},
    {0x9840,"Lakefield GT2 UHD Graphics"},
    {0x9841,"Lakefield GT1.5 UHD Graphics"},
    {0x9a11,"GNA Scoring Accelerator module"},
    {0x9a40,"Tiger Lake-UP4 GT2 Iris Xe Graphics"},
    {0x9a49,"TigerLake-LP GT2 Iris Xe Graphics"},
    {0x9a60,"TigerLake-H GT1 UHD Graphics"},
    {0x9a68,"TigerLake-H GT1 UHD Graphics"},
    {0x9a70,"Tiger Lake-H GT1 UHD Graphics"},
    {0x9a78,"UHD Graphics G4"},
    {0x9b21,"UHD Graphics 620"},
    {0x9b41,"CometLake-U GT2 UHD Graphics"},
    {0x9ba4,"UHD Graphics 610"},
    {0x9ba8,"UHD Graphics 610"},
    {0x9baa,"Comet Lake UHD Graphics"},
    {0x9bac,"Comet Lake UHD Graphics"},
    {0x9bc4,"CometLake-H GT2 UHD Graphics"},
    {0x9bc5,"UHD Graphics 630"},
    {0x9bc6,"UHD Graphics P630"},
    {0x9bc8,"UHD Graphics 630"},
    {0x9bca,"Comet Lake UHD Graphics"},
    {0x9bcc,"Comet Lake UHD Graphics"},
    {0x9be6,"UHD Graphics P630"},
    {0x9bf6,"UHD Graphics P630"},
    {0xa001,"Atom Processor D4xx/D5xx/N4xx/N5xx Graphics"},
    {0xa002,"Atom Processor D4xx/D5xx/N4xx/N5xx Graphics"},
    {0xa011,"Atom Processor D4xx/D5xx/N4xx/N5xx Graphics"},
    {0xa012,"Atom Processor D4xx/D5xx/N4xx/N5xx Graphics"},
    {0xa720,"Raptor Lake-P UHD Graphics"},
    {0xa721,"Raptor Lake-P UHD Graphics"},
    {0xa74f,"GNA Scoring Accelerator module"},
    {0xa780,"UHD Graphics 770"},
    {0xa781,"Raptor Lake-S UHD Graphics"},
    {0xa782,"Raptor Lake-S UHD Graphics"},
    {0xa783,"Raptor Lake-S UHD Graphics"},
    {0xa788,"Raptor Lake-S UHD Graphics"},
    {0xa789,"Raptor Lake-S UHD Graphics"},
    {0xa78a,"Raptor Lake-S UHD Graphics"},
    {0xa78b,"Raptor Lake-S UHD Graphics"},
    {0xa7a0,"Raptor Lake-P Iris Xe Graphics"},
    {0xa7a1,"Raptor Lake-P Iris Xe Graphics"},
    {0xa7a8,"Raptor Lake-P UHD Graphics"},
    {0xa7a9,"Raptor Lake-P UHD Graphics"},
    {0xa7aa,"Raptor Lake-P Graphics"},
    {0xa7ab,"Raptor Lake-P Graphics"},
    {0xa7ac,"Raptor Lake-U Graphics"},
    {0xa7ad,"Raptor Lake-U Graphics"},
    {0xad1d,"Core Ultra 200 NPU"},
    {0xb03e,"Panther Lake NPU"},
    {0xb080,"Arc B390"},
    {0xb081,"Arc B370"},
    {0xb082,"Arc B390"},
    {0xb083,"Arc B370"},
    {0xb084,"Arc Pro B390"},
    {0xb085,"Arc Pro B370"},
    {0xb086,"Arc Pro B390"},
    {0xb087,"Arc Pro B370"},
    {0xb08f,"Panther Lake Graphics"},
    {0xb090,"Panther Lake Graphics"},
    {0xb0a0,"Panther Lake Graphics"},
    {0xb0b0,"Panther Lake Graphics"},
    {0xb0ff,"Panther Lake Graphics"},
    {0xb640,"Arrow Lake-H Graphics"},
    {0xe202,"Battlemage G21 Graphics"},
    {0xe20b,"Arc B580"},
    {0xe20c,"Arc B570"},
    {0xe20d,"Battlemage G21 Graphics"},
    {0xe210,"Battlemage G21 Graphics"},
    {0xe211,"Arc Pro B60"},
    {0xe212,"Arc Pro B50"},
    {0xe215,"Battlemage G21 Graphics"},
    {0xe216,"Battlemage G21 Graphics"},
    {0xe220,"Battlemage G31 Graphics"},
    {0xe221,"Battlemage G31 Graphics"},
    {0xe222,"Arc Pro B65"},
    {0xe223,"Arc Pro B70"},
    {0xfd80,"Wildcat Lake Graphics"},
    {0xfd81,"Wildcat Lake Graphics"},
};

// Generated from upstream pci.ids 2026.08.22 (graphics rows changed in 2026.09.25 applied): the graphics rows for this vendor.
// Consulted when the vendor runtime is absent; a name here beats a stale
// installed /usr/share/hwdata/pci.ids, which can lag new silicon by a year.
// A bracket alias that names no model ("[Intel Graphics]") is replaced by the
// codename in front of it, so a Panther Lake iGPU reads "Panther Lake Graphics"
// rather than a bare "Intel Graphics" shared by nine generations of silicon.
static const PciName AMD_GPU_IDS[] = {
    {0x1114,"Radeon 840M / 860M Graphics"},
    {0x1309,"Radeon R6/R7 Graphics"},
    {0x130a,"Radeon R6 Graphics"},
    {0x130b,"Radeon R4 Graphics"},
    {0x130c,"Radeon R7 Graphics"},
    {0x130d,"Radeon R6 Graphics"},
    {0x130e,"Radeon R5 Graphics"},
    {0x130f,"Radeon R7 Graphics"},
    {0x1313,"Radeon R7 Graphics"},
    {0x1315,"Radeon R5 Graphics"},
    {0x1316,"Radeon R5 Graphics"},
    {0x1318,"Radeon R5 Graphics"},
    {0x131b,"Radeon R4 Graphics"},
    {0x131c,"Radeon R7 Graphics"},
    {0x131d,"Radeon R6 Graphics"},
    {0x13c0,"Radeon 610M"},                    // pci.ids 2026.09.25
    {0x164e,"Radeon 610M"},                    // Raphael, pci.ids 2026.09.25
    {0x13e9,"Ariel/Navi10Lite"},
    {0x13f9,"Oberon/Navi12Lite"},
    {0x1435,"AMD Custom GPU 0405"},
    {0x145a,"Dummy Function (absent graphics controller)"},
    {0x1506,"Radeon 610M"},
    {0x150e,"Radeon 880M / 890M"},
    {0x154c,"Radeon RX 350"},
    {0x1586,"Radeon Graphics / Radeon 8050S Graphics / Radeon 8060S Graphics"},
    {0x15d8,"Picasso/Raven 2 Radeon Vega Series / Radeon Vega Mobile Series"},
    {0x15dd,"Raven Ridge Radeon Vega Series / Radeon Vega Mobile Series"},
    {0x1636,"Renoir Radeon Vega Series / Radeon Vega Mobile Series"},
    {0x1638,"Cezanne Radeon Vega Series / Radeon Vega Mobile Series"},
    {0x163f,"AMD Custom GPU 0405"},
    {0x1681,"Radeon 680M"},
    {0x3150,"Mobility Radeon X600"},
    {0x3152,"Mobility Radeon X300"},
    {0x3e50,"Radeon X550/X600"},
    {0x3e70,"RV380 [Radeon X550/X600] (Secondary)"},
    {0x4137,"Radeon IGP 340"},
    {0x4144,"Radeon 9500"},
    {0x4146,"Radeon 9700 PRO"},
    {0x4148,"Radeon 9800/9800 SE"},
    {0x4150,"Radeon 9550/9600/X1050 Series"},
    {0x4151,"Radeon 9600 Series"},
    {0x4152,"Radeon 9600/X1050 Series"},
    {0x4153,"Radeon 9550"},
    {0x4155,"Radeon 9600"},
    {0x4158,"68800AX Graphics Ultra Pro PCI"},
    {0x4164,"R300 [Radeon 9500 PRO] (Secondary)"},
    {0x4165,"R300 [Radeon 9700 PRO] (Secondary)"},
    {0x4166,"R300 [Radeon 9700 PRO] (Secondary)"},
    {0x4168,"RV350 [Radeon 9800 SE] (Secondary)"},
    {0x4170,"RV350 [Radeon 9550/9600/X1050 Series] (Secondary)"},
    {0x4171,"RV350 [Radeon 9600] (Secondary)"},
    {0x4172,"RV350 [Radeon 9600/X1050 Series] (Secondary)"},
    {0x4173,"RV350 [Radeon 9550] (Secondary)"},
    {0x4242,"All-In-Wonder Radeon 8500 DV"},
    {0x4336,"Radeon IGP 320M"},
    {0x4337,"Radeon IGP 330M/340M/345M/350M"},
    {0x4358,"Mach64 CX Graphics Xpression"},
    {0x4437,"Mobility Radeon 7000 IGP"},
    {0x4966,"Radeon 9000 Series"},
    {0x496e,"RV250 [Radeon 9000] (Secondary)"},
    {0x4a49,"Radeon X800 PRO/GTO AGP"},
    {0x4a4a,"Radeon X800 GT AGP"},
    {0x4a4b,"Radeon X800 AGP Series"},
    {0x4a4e,"Mobility Radeon 9800"},
    {0x4a4f,"Radeon X850 AGP"},
    {0x4a50,"Radeon X800 XT Platinum Edition AGP"},
    {0x4a54,"Radeon X800 VE AGP"},
    {0x4a69,"R420 [Radeon X800 PRO/GTO] (Secondary)"},
    {0x4a6a,"R420 [Radeon X800] (Secondary)"},
    {0x4a6b,"R420 [Radeon X800 XT AGP] (Secondary)"},
    {0x4a70,"R420 [Radeon X800 XT Platinum Edition AGP] (Secondary)"},
    {0x4a74,"R420 [Radeon X800 VE] (Secondary)"},
    {0x4b49,"Radeon X850 XT AGP"},
    {0x4b4b,"Radeon X850 PRO AGP"},
    {0x4b4c,"Radeon X850 XT Platinum Edition AGP"},
    {0x4b69,"R481 [Radeon X850 XT AGP] (Secondary)"},
    {0x4b6b,"R481 [Radeon X850 PRO AGP] (Secondary)"},
    {0x4b6c,"R481 [Radeon X850 XT Platinum Edition AGP] (Secondary)"},
    {0x4c47,"3D Rage IIC PCI / Mobility Radeon 7500/7500C"},
    {0x4c57,"Mobility Radeon 7500"},
    {0x4c59,"RV100/M6 Rage/Radeon Mobility Series"},
    {0x4c66,"Mobility FireGL 9000/Radeon 9000"},
    {0x4c6e,"RV250/M9 [Mobility Radeon 9000] (Secondary)"},
    {0x4e44,"Radeon 9700/9700 PRO"},
    {0x4e45,"Radeon 9500 PRO/9700"},
    {0x4e46,"Radeon 9600 TX"},
    {0x4e48,"Radeon 9800 Series"},
    {0x4e49,"Radeon 9800"},
    {0x4e4a,"Radeon 9800 XXL/XT"},
    {0x4e50,"Mobility Radeon 9600 (PRO) / 9700"},
    {0x4e51,"Radeon 9550/9600/X1050 Series"},
    {0x4e52,"Mobility Radeon 9500/9700 SE"},
    {0x4e56,"Mobility Radeon 9550"},
    {0x4e64,"R300 [Radeon 9700 PRO] (Secondary)"},
    {0x4e65,"R300 [Radeon 9500 PRO] (Secondary)"},
    {0x4e66,"RV350 [Radeon 9600] (Secondary)"},
    {0x4e68,"R350 [Radeon 9800 PRO] (Secondary)"},
    {0x4e69,"R350 [Radeon 9800] (Secondary)"},
    {0x4e6a,"RV350 [Radeon 9800 XT] (Secondary)"},
    {0x4e71,"RV350/M10 [Mobility Radeon 9600] (Secondary)"},
    {0x4f72,"Radeon 9000 Series"},
    {0x4f73,"RV250 [Radeon 9000 Series] (Secondary)"},
    {0x5144,"Radeon 7200 / All-In-Wonder Radeon"},
    {0x514c,"Radeon 8500/8500 LE"},
    {0x514d,"Radeon 9100"},
    {0x5157,"Radeon 7500/7500 LE"},
    {0x5159,"Radeon 7000 / Radeon VE"},
    {0x5460,"Mobility Radeon X300"},
    {0x5461,"Mobility Radeon X300"},
    {0x5462,"Mobility Radeon X600 SE"},
    {0x5549,"Radeon X800 GTO"},
    {0x554a,"Radeon X800 XT Platinum Edition"},
    {0x554b,"Radeon X800 GT/SE"},
    {0x554d,"Radeon X800 GTO2/XL"},
    {0x554f,"Radeon X800"},
    {0x5569,"R423 [Radeon X800 PRO] (Secondary)"},
    {0x556b,"R423 [Radeon X800 GT] (Secondary)"},
    {0x556d,"R480 [Radeon X800 GTO2/XL] (Secondary)"},
    {0x556f,"R430 [Radeon X800] (Secondary)"},
    {0x564f,"Mobility Radeon X700 XL"},
    {0x5652,"Mobility Radeon X700"},
    {0x5653,"Mobility Radeon X700"},
    {0x5657,"Radeon X550 XTX / X700"},
    {0x5834,"Radeon 9100 IGP"},
    {0x5835,"Mobility Radeon 9100 IGP"},
    {0x5854,"RS480 [Radeon Xpress 200 Series] (Secondary)"},
    {0x5874,"RS480 [Radeon Xpress 1150] (Secondary)"},
    {0x5940,"RV280 [Radeon 9200 PRO] (Secondary)"},
    {0x5941,"RV280 [Radeon 9200] (Secondary)"},
    {0x5944,"Radeon 9200 SE PCI"},
    {0x5954,"Radeon Xpress 200 Series"},
    {0x5955,"Mobility Radeon Xpress 200"},
    {0x5960,"Radeon 9200 PRO / 9250"},
    {0x5961,"Radeon 9200"},
    {0x5962,"Radeon 9200"},
    {0x5964,"Radeon 9200 SE"},
    {0x5974,"Radeon Xpress 1100/1150"},
    {0x5975,"Mobility Radeon Xpress 200"},
    {0x5a41,"Radeon Xpress 200"},
    {0x5a42,"Radeon Xpress 200M"},
    {0x5a61,"Radeon Xpress 200/1100"},
    {0x5a62,"Mobility Radeon Xpress 200M"},
    {0x5b60,"Radeon X300"},
    {0x5b62,"Radeon X600/X600 SE"},
    {0x5b63,"Radeon X300/X550/X1050 Series"},
    {0x5b70,"Radeon X300 SE"},
    {0x5b72,"RV380 [Radeon X300/X550/X1050 Series] (Secondary)"},
    {0x5b73,"RV370 [Radeon X300/X550/X1050 Series] (Secondary)"},
    {0x5c61,"Mobility Radeon 9200 AGP"},
    {0x5c63,"Mobility Radeon 9200 AGP"},
    {0x5d44,"RV280 [Radeon 9200 SE] (Secondary)"},
    {0x5d48,"Mobility Radeon X800 XT"},
    {0x5d4a,"Mobility Radeon X800"},
    {0x5d4d,"Radeon X850 XT Platinum Edition"},
    {0x5d4e,"Radeon X850 SE"},
    {0x5d4f,"Radeon X800 GTO"},
    {0x5d52,"Radeon X850 XT"},
    {0x5d57,"Radeon X800 XT"},
    {0x5d6d,"R480 [Radeon X850 XT Platinum Edition] (Secondary)"},
    {0x5d6f,"R480 [Radeon X800 GTO] (Secondary)"},
    {0x5d72,"R480 [Radeon X850 XT] (Secondary)"},
    {0x5d77,"R423 [Radeon X800 XT] (Secondary)"},
    {0x5e49,"Radeon X700 Series"},
    {0x5e4a,"Radeon X700 XT"},
    {0x5e4b,"Radeon X700 PRO"},
    {0x5e4c,"Radeon X700 SE"},
    {0x5e4d,"Radeon X700"},
    {0x5e4f,"Radeon X700"},
    {0x5e6b,"RV410 [Radeon X700 PRO] (Secondary)"},
    {0x5e6d,"RV410 [Radeon X700] (Secondary)"},
    {0x5f57,"Radeon X800 XT"},
    {0x6600,"Radeon HD 8670A/8670M/8750M / R7 M370"},
    {0x6601,"Radeon HD 8730M"},
    {0x6604,"Radeon R7 M265/M365X/M465"},
    {0x6605,"Radeon R7 M260X"},
    {0x6606,"Radeon HD 8790M"},
    {0x6607,"Radeon HD 8530M / R5 M240"},
    {0x6608,"FirePro W2100"},
    {0x6609,"FirePro W2100 / Barco MXRT 2600"},
    {0x6610,"Radeon HD 8670 / R5 340X OEM / R7 250/350/350X OEM"},
    {0x6611,"Radeon HD 8570 / R5 430 OEM / R7 240/340/430 / Radeon 520 OEM"},
    {0x6613,"Radeon R7 240/340 / Radeon 520"},
    {0x6617,"Radeon R7 240"},
    {0x6640,"FirePro M6100"},
    {0x6641,"Radeon HD 8930M"},
    {0x6646,"Radeon R9 M280X / FirePro W6150M"},
    {0x6647,"Radeon R9 M270X/M280X"},
    {0x6649,"FirePro W5100"},
    {0x664d,"FirePro W5100 / Barco MXRT-5600"},
    {0x6658,"Radeon R7 260X/360"},
    {0x665c,"Radeon HD 7790/8770 / R7 360 / R9 260/360 OEM"},
    {0x665d,"Radeon R7 200 Series"},
    {0x665f,"Radeon R7 360 / R9 360 OEM"},
    {0x6660,"Radeon HD 8670A/8670M/8690M / R5 M330 / M430 / Radeon 520 Mobile"},
    {0x6663,"Radeon HD 8570A/8570M"},
    {0x6664,"Radeon R5 M240"},
    {0x6665,"Radeon R5 M230 / R7 M260DX / Radeon 520/610 Mobile"},
    {0x6667,"Radeon R5 M230"},
    {0x666f,"Radeon HD 8550M / R5 M230"},
    {0x66a0,"Vega 20 Radeon Pro/Radeon Instinct"},
    {0x66a1,"Radeon Pro VII/Radeon Instinct MI50"},
    {0x66a2,"Vega 20"},
    {0x66a3,"Vega 20 Radeon Pro Vega II/Radeon Pro Vega II Duo"},
    {0x66a7,"Radeon Pro Vega 20"},
    {0x66af,"Vega 20 Radeon VII"},
    {0x6704,"FirePro V7900"},
    {0x6707,"FirePro V5900"},
    {0x6718,"Radeon HD 6970"},
    {0x6719,"Radeon HD 6950"},
    {0x671c,"Radeon HD 6990"},
    {0x671d,"Radeon HD 6990"},
    {0x671f,"Radeon HD 6930"},
    {0x6720,"Radeon HD 6970M/6990M"},
    {0x6738,"Radeon HD 6870"},
    {0x6739,"Radeon HD 6850"},
    {0x673e,"Radeon HD 6790"},
    {0x6740,"Radeon HD 6730M/6770M/7690M XT"},
    {0x6741,"Radeon HD 6630M/6650M/6750M/7670M/7690M"},
    {0x6742,"Radeon HD 6610M/7610M"},
    {0x6743,"Radeon E6760"},
    {0x6749,"FirePro V4900"},
    {0x674a,"FirePro V3900"},
    {0x6750,"Radeon HD 6650A/7650A"},
    {0x6751,"Radeon HD 7650A/7670A"},
    {0x6758,"Radeon HD 6670/7670"},
    {0x6759,"Radeon HD 6570/7570/8550 / R5 230"},
    {0x675b,"Radeon HD 7600 Series"},
    {0x675d,"Radeon HD 7570"},
    {0x675f,"Radeon HD 5570/6510/7510/8510"},
    {0x6760,"Radeon HD 6400M/7400M Series"},
    {0x6761,"Radeon HD 6430M"},
    {0x6763,"Radeon E6460"},
    {0x6764,"Radeon HD 6400M Series"},
    {0x6765,"Radeon HD 6400M Series"},
    {0x6770,"Radeon HD 6450A/7450A"},
    {0x6771,"Radeon HD 8490 / R5 235X OEM"},
    {0x6772,"Radeon HD 7450A"},
    {0x6778,"Radeon HD 7470/8470 / R5 235/310 OEM"},
    {0x6779,"Radeon HD 6450/7450/8450 / R5 230 OEM"},
    {0x677b,"Radeon HD 7450"},
    {0x6780,"FirePro W9000"},
    {0x6784,"Tahiti FirePro Series Graphics Adapter"},
    {0x6788,"Tahiti FirePro Series Graphics Adapter"},
    {0x678a,"Tahiti PRO GL FirePro Series"},
    {0x6798,"Radeon HD 7970/8970 OEM / R9 280X"},
    {0x679a,"Radeon HD 7950/8950 OEM / R9 280"},
    {0x679b,"Radeon HD 7990/8990 OEM"},
    {0x679e,"Radeon HD 7870 XT"},
    {0x67a0,"FirePro W9100"},
    {0x67a1,"FirePro W8100"},
    {0x67b0,"Radeon R9 290X/390X"},
    {0x67b1,"Radeon R9 290/390"},
    {0x67b8,"Radeon R9 290X Engineering Sample"},
    {0x67b9,"Radeon R9 295X2"},
    {0x67c0,"Radeon Pro WX 7100 Mobile"},
    {0x67c2,"Radeon Pro V7300X / V7350x2"},
    {0x67c4,"Radeon Pro WX 7100"},
    {0x67c7,"Radeon Pro WX 5100"},
    {0x67d0,"Radeon Pro V7300X / V7350x2"},
    {0x67d4,"Radeon Pro WX 7100 / Barco MXRT-8700"},
    {0x67d7,"Radeon Pro WX 5100 / Barco MXRT-6700"},
    {0x67df,"Radeon RX 470/480/570/570X/580/580X/590"},
    {0x67e0,"Radeon Pro WX 4170"},
    {0x67e3,"Radeon Pro WX 4100"},
    {0x67e8,"Radeon Pro WX 4130/4150"},
    {0x67eb,"Radeon Pro V5300X"},
    {0x67ef,"Radeon RX 460/560D / Pro 450/455/460/555/555X/560/560X"},
    {0x67ff,"Radeon RX 550 640SP / RX 560/560X"},
    {0x6800,"Radeon HD 7970M"},
    {0x6801,"Radeon HD 8970M"},
    {0x6808,"FirePro W7000"},
    {0x6809,"FirePro W5000"},
    {0x6810,"Radeon R7 370 / R9 270X/370X"},
    {0x6811,"Radeon R7 370 / R9 270/370 OEM"},
    {0x6818,"Radeon HD 7870 GHz Edition"},
    {0x6819,"Radeon HD 7850 / R7 265 / R9 270 1024SP"},
    {0x6820,"Radeon HD 8890M / R9 M275X/M375X"},
    {0x6821,"Radeon HD 8870M / R9 M270X/M370X"},
    {0x6822,"Radeon E8860"},
    {0x6823,"Radeon HD 8850M / R9 M265X"},
    {0x6825,"Radeon HD 7870M"},
    {0x6826,"Radeon HD 7700M Series"},
    {0x6827,"Radeon HD 7850M/8850M"},
    {0x6828,"FirePro W600"},
    {0x682b,"Radeon HD 8830M / R7 250 / R7 M465X"},
    {0x682c,"FirePro W4100"},
    {0x682d,"FirePro M4000"},
    {0x682f,"Radeon HD 7730M"},
    {0x6835,"Radeon R9 255 OEM"},
    {0x6837,"Radeon HD 7730/8730"},
    {0x683d,"Radeon HD 7770/8760 / R7 250X"},
    {0x683f,"Radeon HD 7750/8740 / R7 250E"},
    {0x6840,"Radeon HD 7500M/7600M Series"},
    {0x6841,"Radeon HD 7550M/7570M/7650M"},
    {0x6842,"Radeon HD 7000M Series"},
    {0x6843,"Radeon HD 7670M"},
    {0x6860,"Instinct MI25/MI25x2/V340/V320"},
    {0x6861,"Radeon PRO WX 9100"},
    {0x6862,"Vega 10 XT Radeon PRO SSG"},
    {0x6863,"Vega 10 XTX Radeon Vega Frontier Edition"},
    {0x6864,"Radeon Pro V340/Instinct MI25x2"},
    {0x6867,"Radeon Pro Vega 56"},
    {0x6868,"Radeon PRO WX 8100/8200"},
    {0x6869,"Radeon Pro Vega 48"},
    {0x686a,"Vega 10 LEA"},
    {0x686b,"Radeon Pro Vega 64X"},
    {0x686c,"Instinct MI25 MxGPU/MI25x2 MxGPU/V340 MxGPU/V340L MxGPU"},
    {0x686d,"Vega 10 GLXTA"},
    {0x686e,"Vega 10 GLXLA"},
    {0x687f,"Radeon RX Vega 56/64"},
    {0x6880,"Radeon HD 6550M"},
    {0x6888,"FirePro V8800"},
    {0x6889,"FirePro V7800"},
    {0x688a,"FirePro V9800"},
    {0x6898,"Radeon HD 5870"},
    {0x6899,"Radeon HD 5850"},
    {0x689b,"Radeon HD 6800 Series"},
    {0x689c,"Radeon HD 5970"},
    {0x689d,"Radeon HD 5970"},
    {0x689e,"Radeon HD 5830"},
    {0x68a0,"Mobility Radeon HD 5870"},
    {0x68a1,"Mobility Radeon HD 5850"},
    {0x68a8,"Radeon HD 6850M/6870M"},
    {0x68a9,"FirePro V5800"},
    {0x68b8,"Radeon HD 5770"},
    {0x68b9,"Radeon HD 5670 640SP Edition"},
    {0x68ba,"Radeon HD 6770"},
    {0x68be,"Radeon HD 5750"},
    {0x68bf,"Radeon HD 6750"},
    {0x68c0,"Mobility Radeon HD 5730 / 6570M"},
    {0x68c1,"Mobility Radeon HD 5650/5750 / 6530M/6550M"},
    {0x68c7,"Mobility Radeon HD 5570/6550A"},
    {0x68c8,"FirePro V4800"},
    {0x68c9,"FirePro V3800"},
    {0x68d8,"Radeon HD 5670/5690/5730"},
    {0x68d9,"Radeon HD 5550/5570/5630/6510/6610/7570"},
    {0x68da,"Radeon HD 5550/5570/5630/6390/6490/7570"},
    {0x68e0,"Mobility Radeon HD 5430/5450/5470"},
    {0x68e1,"Mobility Radeon HD 5430"},
    {0x68e4,"Radeon HD 6370M/7370M"},
    {0x68e5,"Radeon HD 6330M"},
    {0x68e9,"Cedar FirePro (FireGL) Graphics Adapter"},
    {0x68f1,"FirePro 2460"},
    {0x68f2,"FirePro 2270"},
    {0x68f8,"Radeon HD 7300 Series"},
    {0x68f9,"Radeon HD 5000/6000/7350/8350 Series"},
    {0x68fa,"Radeon HD 7350/8350 / R5 220"},
    {0x6900,"Radeon R7 M260/M265 / M340/M360 / M440/M445 / 530/535 / 620/625 Mobile"},
    {0x6901,"Radeon R5 M255"},
    {0x6907,"Radeon R5 M315"},
    {0x6920,"Radeon R9 M395/ M395X Mac Edition"},
    {0x6921,"Radeon R9 M295X / M390X"},
    {0x6929,"FirePro S7150"},
    {0x692b,"FirePro W7100"},
    {0x692f,"FirePro S7150V"},
    {0x6930,"Radeon R9 380 4GB"},
    {0x6938,"Radeon R9 380X / R9 M295X"},
    {0x6939,"Radeon R9 285/380"},
    {0x693b,"FirePro W7100 / Barco MXRT-7600"},
    {0x694c,"Polaris 22 XT Radeon RX Vega M GH"},
    {0x694e,"Polaris 22 XL Radeon RX Vega M GL"},
    {0x694f,"Polaris 22 MGL XL Radeon Pro WX Vega M GL"},
    {0x6981,"Radeon PRO WX 3200"},
    {0x6985,"Radeon PRO WX 3100"},
    {0x6987,"Radeon 540X/550X/630 / RX 640 / E9171 MCM"},
    {0x698f,"Radeon PRO WX 3100 / Barco MXRT 4700"},
    {0x6995,"Radeon PRO WX 2100"},
    {0x699f,"Radeon 540/540X/550/550X / RX 540X/550/550X"},
    {0x69a0,"Vega 12"},
    {0x69a1,"Vega 12"},
    {0x69a2,"Vega 12"},
    {0x69a3,"Vega 12"},
    {0x69af,"Radeon Pro Vega 20"},
    {0x6fdf,"Radeon RX 580 2048SP / RX 590 GME"},
    {0x7100,"Radeon X1800 XT"},
    {0x7101,"Mobility Radeon X1800 XT"},
    {0x7102,"Mobility Radeon X1800"},
    {0x7109,"Radeon X1800 XL"},
    {0x710a,"Radeon X1800 GTO"},
    {0x710b,"Radeon X1800 GTO"},
    {0x7120,"R520 [Radeon X1800] (Secondary)"},
    {0x7129,"R520 [Radeon X1800] (Secondary)"},
    {0x7140,"Radeon X1300/X1550/X1600 Series"},
    {0x7142,"Radeon X1300/X1550 Series"},
    {0x7143,"Radeon X1300/X1550 Series"},
    {0x7145,"Mobility Radeon X1400"},
    {0x7146,"Radeon X1300/X1550"},
    {0x7147,"Radeon X1550 64-bit"},
    {0x7149,"Mobility Radeon X1300"},
    {0x714a,"Mobility Radeon X1300"},
    {0x715f,"Radeon X1550 64-bit"},
    {0x7162,"RV515 PRO [Radeon X1300/X1550 Series] (Secondary)"},
    {0x7163,"RV505 [Radeon X1550 Series] (Secondary)"},
    {0x7166,"RV515 [Radeon X1300/X1550 Series] (Secondary)"},
    {0x7167,"RV515 [Radeon X1550 64-bit] (Secondary)"},
    {0x7181,"Radeon X1600/X1650 Series"},
    {0x7183,"Radeon X1300/X1550 Series"},
    {0x7186,"Mobility Radeon X1450"},
    {0x7187,"Radeon X1300/X1550 Series"},
    {0x7188,"Mobility Radeon X2300"},
    {0x718a,"Mobility Radeon X2300"},
    {0x718b,"Mobility Radeon X1350"},
    {0x718c,"Mobility Radeon X1350"},
    {0x718d,"Mobility Radeon X1450"},
    {0x7193,"Radeon X1550 Series"},
    {0x7196,"Mobility Radeon X1350"},
    {0x719f,"Radeon X1550 Series"},
    {0x71a0,"RV516 [Radeon X1300/X1550 Series] (Secondary)"},
    {0x71a1,"RV516 [Radeon X1600/X1650 Series] (Secondary)"},
    {0x71a3,"RV516 [Radeon X1300/X1550 Series] (Secondary)"},
    {0x71a7,"RV516 [Radeon X1300/X1550 Series] (Secondary)"},
    {0x71c0,"Radeon X1600 XT/X1650 GTO"},
    {0x71c1,"Radeon X1650 PRO"},
    {0x71c2,"Radeon X1600 PRO"},
    {0x71c3,"Radeon X1600 PRO"},
    {0x71c5,"Mobility Radeon X1600"},
    {0x71c6,"Radeon X1600/X1650 PRO"},
    {0x71c7,"Radeon X1650 PRO"},
    {0x71ce,"Radeon X1300 XT/X1600 PRO"},
    {0x71d5,"Mobility Radeon X1700"},
    {0x71d6,"Mobility Radeon X1700"},
    {0x71de,"Mobility Radeon X1700/X2500"},
    {0x71e0,"RV530 [Radeon X1600] (Secondary)"},
    {0x71e1,"RV535 [Radeon X1650 PRO] (Secondary)"},
    {0x71e2,"RV530 [Radeon X1600] (Secondary)"},
    {0x71e6,"RV530 [Radeon X1650] (Secondary)"},
    {0x71e7,"RV535 [Radeon X1650 PRO] (Secondary)"},
    {0x7210,"Mobility Radeon HD 2300"},
    {0x7211,"Mobility Radeon X2300 HD"},
    {0x7240,"Radeon X1950 XTX"},
    {0x7244,"Radeon X1950 XT"},
    {0x7248,"Radeon X1950"},
    {0x7249,"Radeon X1900 XT"},
    {0x724b,"Radeon X1900 GT"},
    {0x7269,"R580 [Radeon X1900 XT] (Secondary)"},
    {0x726b,"R580 [Radeon X1900 GT] (Secondary)"},
    {0x7280,"Radeon X1950 PRO"},
    {0x7288,"Radeon X1950 GT"},
    {0x7291,"Radeon X1650 XT"},
    {0x7293,"Radeon X1650 GT"},
    {0x72a0,"RV570 [Radeon X1950 PRO] (Secondary)"},
    {0x72a8,"RV570 [Radeon X1950 GT] (Secondary)"},
    {0x72b1,"RV560 [Radeon X1650 XT] (Secondary)"},
    {0x72b3,"RV560 [Radeon X1650 GT] (Secondary)"},
    {0x7300,"Radeon R9 FURY / NANO Series"},
    {0x7310,"Radeon Pro W5700X"},
    {0x7312,"Radeon Pro W5700"},
    {0x7314,"Navi 10 USB"},
    {0x7319,"Radeon Pro 5700 XT"},
    {0x731b,"Radeon Pro 5700"},
    {0x731f,"Radeon RX 5600 OEM/5600 XT / 5700/5700 XT"},
    {0x7340,"Radeon RX 5500/5500M / Pro 5300/5300M/5500M"},
    {0x7341,"Radeon Pro W5500"},
    {0x7347,"Radeon Pro W5500M"},
    {0x734f,"Radeon Pro W5300M"},
    {0x7360,"Radeon Pro 5600M/V520/BC-160"},
    {0x7362,"Radeon Pro V520/V540"},
    {0x738c,"Instinct MI100"},
    {0x738e,"Instinct MI100"},
    {0x73a1,"Radeon Pro V620"},
    {0x73a2,"Radeon Pro W6900X"},
    {0x73a3,"Radeon PRO W6800"},
    {0x73a4,"Navi 21 USB"},
    {0x73a5,"Radeon RX 6950 XT"},
    {0x73ab,"Radeon Pro W6800X/Radeon Pro W6800X Duo"},
    {0x73ae,"Radeon Pro V620 MxGPU"},
    {0x73af,"Radeon RX 6900 XT"},
    {0x73bf,"Radeon RX 6800/6800 XT / 6900 XT"},
    {0x73c3,"Navi 22"},
    {0x73c4,"Navi 22 USB"},
    {0x73ce,"Navi 22-XL SRIOV MxGPU"},
    {0x73df,"Radeon RX 6700/6700 XT/6750 XT / 6800M/6850M XT"},
    {0x73e0,"Navi 23"},
    {0x73e1,"Radeon PRO W6600M"},
    {0x73e3,"Radeon PRO W6600"},
    {0x73e4,"Navi 23 USB"},
    {0x73ef,"Radeon RX 6650 XT / 6700S / 6800S"},
    {0x73f0,"Radeon RX 7600M XT"},
    {0x73ff,"Radeon RX 6600/6600 XT/6600M"},
    {0x7408,"Instinct MI250X"},
    {0x740c,"Instinct MI250X/MI250"},
    {0x740f,"Instinct MI210"},
    {0x7421,"Radeon PRO W6500M"},
    {0x7422,"Radeon PRO W6400"},
    {0x7423,"Radeon PRO W6300/W6300M"},
    {0x7424,"Radeon RX 6300"},
    {0x743f,"Radeon RX 6400/6500 XT/6500M"},
    {0x7446,"Navi 31 USB"},
    {0x7448,"Radeon Pro W7900"},
    {0x7449,"Radeon Pro W7800 48GB"},
    {0x744a,"Radeon Pro W7900 Dual Slot"},
    {0x744b,"Radeon Pro W7900D"},
    {0x744c,"Radeon RX 7900 XT/7900 XTX/7900 GRE/7900M"},
    {0x745e,"Radeon Pro W7800"},
    {0x7460,"AMD Radeon PRO V710"},
    {0x7461,"AMD Radeon PRO V710"},
    {0x7470,"Radeon PRO W7700"},
    {0x747e,"Radeon RX 7700 XT / 7800 XT"},
    {0x7480,"Radeon RX 7600/7600 XT/7600M XT/7600S/7700S / PRO W7600"},
    {0x7481,"Navi 33 Steam Machine"},
    {0x7483,"Radeon RX 7600M/7600M XT"},
    {0x7487,"Navi 33 Radeon Graphics"},
    {0x7489,"Radeon Pro W7500"},
    {0x748b,"Navi 33 Radeon Graphics"},
    {0x7499,"Radeon RX 7400/7300/Pro W7400"},
    {0x749f,"Radeon RX 7500"},
    {0x74a0,"Instinct MI300A"},
    {0x74a1,"Instinct MI300X"},
    {0x74a2,"Instinct MI308X"},
    {0x74a5,"Instinct MI325X"},
    {0x74a9,"Instinct MI300X HF"},
    {0x74b5,"Instinct MI300X VF"},
    {0x74b9,"Instinct MI325X VF"},
    {0x74bd,"Instinct MI300X HF"},
    {0x7550,"Radeon RX 9070/9070 XT/9070 GRE"},
    {0x7551,"Radeon AI PRO R9700"},
    {0x7590,"Radeon RX 9050 / 9060 XT"},
    {0x75a0,"Instinct MI350X"},
    {0x75a3,"Instinct MI355X"},
    {0x75a8,"Instinct MI350P"},
    {0x7834,"Radeon 9100 PRO/XT IGP"},
    {0x7835,"Mobility Radeon 9000 IGP"},
    {0x791e,"Radeon X1200"},
    {0x791f,"Radeon Xpress 1200/1250/1270"},
    {0x793f,"RS690M [Radeon Xpress 1200/1250/1270] (Secondary)"},
    {0x7941,"Radeon Xpress 1250"},
    {0x7942,"Radeon Xpress 1250"},
    {0x796e,"Radeon 2100"},
    {0x9400,"Radeon HD 2900 PRO/XT"},
    {0x9401,"Radeon HD 2900 XT"},
    {0x9403,"Radeon HD 2900 PRO"},
    {0x9405,"Radeon HD 2900 GT"},
    {0x9440,"Radeon HD 4870"},
    {0x9441,"Radeon HD 4870 X2"},
    {0x9442,"Radeon HD 4850"},
    {0x9443,"Radeon HD 4850 X2"},
    {0x9444,"FirePro V8750"},
    {0x9446,"FirePro V7760"},
    {0x944a,"Mobility Radeon HD 4850"},
    {0x944b,"Mobility Radeon HD 4850 X2"},
    {0x944c,"Radeon HD 4830"},
    {0x944e,"Radeon HD 4710"},
    {0x9456,"FirePro V8700"},
    {0x945a,"Mobility Radeon HD 4870"},
    {0x9460,"Radeon HD 4890"},
    {0x9462,"Radeon HD 4860"},
    {0x946a,"FirePro M7750"},
    {0x9480,"Mobility Radeon HD 4650/5165"},
    {0x9488,"Mobility Radeon HD 4670"},
    {0x9490,"Radeon HD 4670"},
    {0x9491,"Radeon E4690"},
    {0x9495,"Radeon HD 4600 AGP Series"},
    {0x9498,"Radeon HD 4650"},
    {0x949c,"FirePro V7750"},
    {0x949e,"FirePro V5700"},
    {0x949f,"FirePro V3750"},
    {0x94a0,"Mobility Radeon HD 4830"},
    {0x94a1,"Mobility Radeon HD 4860"},
    {0x94a3,"FirePro M7740"},
    {0x94b3,"Radeon HD 4770"},
    {0x94b4,"Radeon HD 4750"},
    {0x94c1,"Radeon HD 2400 PRO/XT"},
    {0x94c3,"Radeon HD 2400 PRO"},
    {0x94c4,"Radeon HD 2400 PRO AGP"},
    {0x94c5,"Radeon HD 2400 LE"},
    {0x94c7,"Radeon HD 2350"},
    {0x94c8,"Mobility Radeon HD 2400 XT"},
    {0x94c9,"Mobility Radeon HD 2400"},
    {0x94cb,"Radeon E2400"},
    {0x94cc,"Radeon HD 2400 PRO PCI"},
    {0x9500,"Radeon HD 3850 X2"},
    {0x9501,"Radeon HD 3870"},
    {0x9504,"Mobility Radeon HD 3850"},
    {0x9505,"Radeon HD 3690/3850"},
    {0x9506,"Mobility Radeon HD 3850 X2"},
    {0x9507,"Radeon HD 3830"},
    {0x9508,"Mobility Radeon HD 3870"},
    {0x9509,"Mobility Radeon HD 3870 X2"},
    {0x950f,"Radeon HD 3870 X2"},
    {0x9513,"Radeon HD 3850 X2"},
    {0x9515,"Radeon HD 3850 AGP"},
    {0x9540,"Radeon HD 4550"},
    {0x954f,"Radeon HD 4350/4550"},
    {0x9552,"Mobility Radeon HD 4330/4350/4550"},
    {0x9553,"Mobility Radeon HD 4530/4570/5145/530v/540v/545v"},
    {0x9555,"Mobility Radeon HD 4350/4550/530v/540v/545v / FirePro RG220"},
    {0x9557,"FirePro RG220"},
    {0x955f,"Mobility Radeon HD 4330"},
    {0x9580,"Radeon HD 2600 PRO"},
    {0x9581,"Mobility Radeon HD 2600"},
    {0x9583,"Mobility Radeon HD 2600 XT/2700"},
    {0x9586,"Radeon HD 2600 XT AGP"},
    {0x9587,"Radeon HD 2600 PRO AGP"},
    {0x9588,"Radeon HD 2600 XT"},
    {0x9589,"Radeon HD 2600 PRO"},
    {0x958a,"Radeon HD 2600 X2"},
    {0x958b,"Mobility Radeon HD 2600 XT"},
    {0x9591,"Mobility Radeon HD 3650"},
    {0x9593,"Mobility Radeon HD 3670"},
    {0x9596,"Radeon HD 3650 AGP"},
    {0x9597,"Radeon HD 3650 AGP"},
    {0x9598,"Radeon HD 3650/3750/4570/4580"},
    {0x9599,"Radeon HD 3650 AGP"},
    {0x95c0,"Radeon HD 3470"},
    {0x95c2,"Mobility Radeon HD 3410/3430"},
    {0x95c4,"Mobility Radeon HD 3450/3470"},
    {0x95c5,"Radeon HD 3450"},
    {0x95c6,"Radeon HD 3450 AGP"},
    {0x95c9,"Radeon HD 3450 PCI"},
    {0x95cc,"FirePro V3700"},
    {0x95cd,"FirePro 2450"},
    {0x95cf,"FirePro 2260"},
    {0x9610,"Radeon HD 3200"},
    {0x9611,"Radeon 3100"},
    {0x9612,"Mobility Radeon HD 3200"},
    {0x9613,"Mobility Radeon HD 3100"},
    {0x9614,"Radeon HD 3300"},
    {0x9615,"Radeon HD 3200"},
    {0x9616,"Radeon 3000"},
    {0x9640,"Radeon HD 6550D"},
    {0x9641,"Radeon HD 6620G"},
    {0x9642,"Radeon HD 6370D"},
    {0x9643,"Radeon HD 6380G"},
    {0x9644,"Radeon HD 6410D"},
    {0x9645,"Radeon HD 6410D"},
    {0x9647,"Radeon HD 6520G"},
    {0x9648,"Radeon HD 6480G"},
    {0x9649,"Radeon HD 6480G"},
    {0x964a,"Radeon HD 6530D"},
    {0x9710,"Radeon HD 4200"},
    {0x9712,"Mobility Radeon HD 4225/4250"},
    {0x9713,"Mobility Radeon HD 4100"},
    {0x9714,"Radeon HD 4290"},
    {0x9715,"Radeon HD 4250"},
    {0x9802,"Radeon HD 6310"},
    {0x9803,"Radeon HD 6310"},
    {0x9804,"Radeon HD 6250"},
    {0x9805,"Radeon HD 6250"},
    {0x9806,"Radeon HD 6320"},
    {0x9807,"Radeon HD 6290"},
    {0x9808,"Radeon HD 7340"},
    {0x9809,"Radeon HD 7310"},
    {0x980a,"Radeon HD 7290"},
    {0x9830,"Radeon HD 8400 / R3 Series"},
    {0x9831,"Radeon HD 8400E"},
    {0x9832,"Radeon HD 8330"},
    {0x9833,"Radeon HD 8330E"},
    {0x9834,"Radeon HD 8210"},
    {0x9835,"Radeon HD 8310E"},
    {0x9836,"Radeon HD 8280 / R3 Series"},
    {0x9837,"Radeon HD 8280E"},
    {0x9838,"Radeon HD 8240 / R3 Series"},
    {0x9839,"Radeon HD 8180"},
    {0x983d,"Radeon HD 8250/8280G"},
    {0x9850,"Radeon R2/R3 Graphics"},
    {0x9851,"Radeon R4/R5 Graphics"},
    {0x9852,"Radeon R2 Graphics"},
    {0x9853,"Radeon R2 Graphics"},
    {0x9854,"Radeon R3E Graphics"},
    {0x9855,"Radeon R6 Graphics"},
    {0x9856,"Radeon R1E/R2E Graphics"},
    {0x9857,"Radeon APU XX-2200M with R2 Graphics"},
    {0x9874,"Radeon R5/R6/R7 Graphics"},
    {0x98e4,"Radeon R2/R3/R4/R5 Graphics"},
    {0x9900,"Radeon HD 7660G"},
    {0x9901,"Radeon HD 7660D"},
    {0x9903,"Radeon HD 7640G"},
    {0x9904,"Radeon HD 7560D"},
    {0x9905,"FirePro A300"},
    {0x9906,"FirePro A320"},
    {0x9907,"Radeon HD 7620G"},
    {0x9908,"Radeon HD 7600G"},
    {0x9909,"Radeon HD 7500G"},
    {0x990a,"Radeon HD 7500G"},
    {0x990b,"Radeon HD 8650G"},
    {0x990c,"Radeon HD 8670D"},
    {0x990d,"Radeon HD 8550G"},
    {0x990e,"Radeon HD 8570D"},
    {0x990f,"Radeon HD 8610G"},
    {0x9910,"Radeon HD 7660G"},
    {0x9913,"Radeon HD 7640G"},
    {0x9917,"Radeon HD 7620G"},
    {0x9918,"Radeon HD 7600G"},
    {0x9919,"Radeon HD 7500G"},
    {0x9990,"Radeon HD 7520G"},
    {0x9991,"Radeon HD 7540D"},
    {0x9992,"Radeon HD 7420G"},
    {0x9993,"Radeon HD 7480D"},
    {0x9994,"Radeon HD 7400G"},
    {0x9995,"Radeon HD 8450G"},
    {0x9996,"Radeon HD 8470D"},
    {0x9997,"Radeon HD 8350G"},
    {0x9998,"Radeon HD 8370D"},
    {0x9999,"Radeon HD 8510G"},
    {0x999a,"Radeon HD 8410G"},
    {0x999b,"Radeon HD 8310G"},
    {0x999c,"Radeon HD 8650D"},
    {0x999d,"Radeon HD 8550D"},
    {0x99a0,"Radeon HD 7520G"},
    {0x99a2,"Radeon HD 7420G"},
    {0x99a4,"Radeon HD 7400G"},
};


// ---- curated NVIDIA: clearer names than pci.ids gives ----------------------
static const PciName NVIDIA_GPU_NEW[] = {
    // Grace-Blackwell superchip, the GPU inside DGX Spark
    {0x2e12,"GB10 Grace Blackwell"},            // DGX Spark and the partner GB10 boxes
    // Jetson AGX Thor: on JetPack 7 the GPU is a PCI device on the open-RM stack
    {0x2b00,"Jetson AGX Thor (GB10B)"},
};

// Generated from upstream pci.ids 2026.08.22 (graphics rows changed in 2026.09.25 applied): Fermi (2010) and newer - the generation floor NVML itself supports.
// Consulted when the vendor runtime is absent; a name here beats a stale
// installed /usr/share/hwdata/pci.ids, which can lag new silicon by a year.
// A bracket alias that names no model ("[Intel Graphics]") is replaced by the
// codename in front of it, so a Panther Lake iGPU reads "Panther Lake Graphics"
// rather than a bare "Intel Graphics" shared by nine generations of silicon.
static const PciName NVIDIA_GPU_IDS[] = {
    {0x06c0,"GeForce GTX 480"},
    {0x06c4,"GeForce GTX 465"},
    {0x06ca,"GeForce GTX 480M"},
    {0x06cb,"GeForce GTX 480"},
    {0x06cd,"GeForce GTX 470"},
    {0x06d0,"GF100GL"},
    {0x06d1,"Tesla C2050 / C2070"},
    {0x06d2,"Tesla M2070"},
    {0x06d8,"Quadro 6000"},
    {0x06d9,"Quadro 5000"},
    {0x06da,"Quadro 5000M"},
    {0x06dc,"Quadro 6000"},
    {0x06dd,"Quadro 4000"},
    {0x06de,"Tesla T20 Processor"},
    {0x06df,"Tesla M2070-Q"},
    {0x06e0,"GeForce 9300 GE"},
    {0x06e1,"GeForce 9300 GS"},
    {0x06e2,"GeForce 8400"},
    {0x06e3,"GeForce 8300 GS"},
    {0x06e4,"GeForce 8400 GS Rev. 2"},
    {0x06e5,"GeForce 9300M GS"},
    {0x06e6,"GeForce G 100"},
    {0x06e7,"GeForce 9300 SE"},
    {0x06e8,"GeForce 9200M GS"},
    {0x06e9,"GeForce 9300M GS"},
    {0x06ea,"Quadro NVS 150M"},
    {0x06eb,"Quadro NVS 160M"},
    {0x06ec,"GeForce G 105M"},
    {0x06ed,"GeForce 9600 GT / 9800 GT"},
    {0x06ee,"GeForce 9600 GT / 9800 GT / GT 240"},
    {0x06ef,"GeForce G 103M"},
    {0x06f1,"GeForce G 105M"},
    {0x06f8,"Quadro NVS 420"},
    {0x06f9,"Quadro FX 370 LP"},
    {0x06fa,"Quadro NVS 450"},
    {0x06fb,"Quadro FX 370M"},
    {0x06fd,"Quadro NVS 295"},
    {0x06ff,"HICx16 + Graphics"},
    {0x0759,"MCP78S [GeForce 8200] IDE"},
    {0x0840,"GeForce 8200M"},
    {0x0844,"GeForce 9100M G"},
    {0x0845,"GeForce 8200M G"},
    {0x0846,"GeForce 9200"},
    {0x0847,"GeForce 9100"},
    {0x0848,"GeForce 8300"},
    {0x0849,"GeForce 8200"},
    {0x084b,"GeForce 8200"},
    {0x0860,"GeForce 9300"},
    {0x0861,"GeForce 9400"},
    {0x0862,"GeForce 9400M G"},
    {0x0863,"GeForce 9400M"},
    {0x0864,"GeForce 9300"},
    {0x0865,"GeForce 9300 / ION"},
    {0x0866,"GeForce 9400M G"},
    {0x0867,"GeForce 9400"},
    {0x0869,"GeForce 9400"},
    {0x086a,"GeForce 9400"},
    {0x086d,"GeForce 9200"},
    {0x086e,"GeForce 9100M G"},
    {0x086f,"GeForce 8200M G"},
    {0x0870,"GeForce 9400M"},
    {0x0871,"GeForce 9200"},
    {0x0872,"GeForce G102M"},
    {0x0873,"GeForce G102M"},
    {0x0874,"C79 ION"},
    {0x0876,"GeForce 9400M / ION"},
    {0x087a,"GeForce 9400"},
    {0x087d,"C79 ION"},
    {0x087e,"C79 ION LE"},
    {0x087f,"C79 ION LE"},
    {0x08a0,"GeForce 320M"},
    {0x08a2,"GeForce 320M"},
    {0x08a3,"GeForce 320M"},
    {0x08a4,"GeForce 320M"},
    {0x08a5,"GeForce 320M"},
    {0x0a20,"GeForce GT 220"},
    {0x0a21,"GeForce GT 330M"},
    {0x0a22,"GeForce 315"},
    {0x0a23,"GeForce 210"},
    {0x0a24,"GeForce 405"},
    {0x0a26,"GeForce 405"},
    {0x0a27,"GeForce 405"},
    {0x0a28,"GeForce GT 230M"},
    {0x0a29,"GeForce GT 330M"},
    {0x0a2a,"GeForce GT 230M"},
    {0x0a2b,"GeForce GT 330M"},
    {0x0a2c,"NVS 5100M"},
    {0x0a2d,"GeForce GT 320M"},
    {0x0a30,"GeForce 505"},
    {0x0a32,"GeForce GT 415"},
    {0x0a34,"GeForce GT 240M"},
    {0x0a35,"GeForce GT 325M"},
    {0x0a38,"Quadro 400"},
    {0x0a3c,"Quadro FX 880M"},
    {0x0a60,"GeForce G210"},
    {0x0a62,"GeForce 205"},
    {0x0a63,"GeForce 310"},
    {0x0a64,"GT218 ION"},
    {0x0a65,"GeForce 210"},
    {0x0a66,"GeForce 310"},
    {0x0a67,"GeForce 315"},
    {0x0a68,"GeForce G 105M"},
    {0x0a69,"GeForce G 105M"},
    {0x0a6a,"NVS 2100M"},
    {0x0a6c,"NVS 3100M"},
    {0x0a6e,"GeForce 305M"},
    {0x0a6f,"GT218M ION"},
    {0x0a70,"GeForce 310M"},
    {0x0a71,"GeForce 305M"},
    {0x0a72,"GeForce 310M"},
    {0x0a73,"GeForce 305M"},
    {0x0a74,"GeForce G210M"},
    {0x0a75,"GeForce 310M"},
    {0x0a76,"ION 2"},
    {0x0a78,"Quadro FX 380 LP"},
    {0x0a7a,"GeForce 315M"},
    {0x0a7b,"GeForce 505"},
    {0x0a7c,"Quadro FX 380M"},
    {0x0ab8,"MCP79 AHCI Controller"},
    {0x0ab9,"MCP79 AHCI Controller"},
    {0x0aba,"MCP79 AHCI Controller"},
    {0x0abb,"MCP79 AHCI Controller"},
    {0x0ad4,"MCP78S [GeForce 8200] AHCI Controller"},
    {0x0ca0,"GeForce GT 330"},
    {0x0ca2,"GeForce GT 320"},
    {0x0ca3,"GeForce GT 240"},
    {0x0ca4,"GeForce GT 340"},
    {0x0ca5,"GeForce GT 220"},
    {0x0ca7,"GeForce GT 330"},
    {0x0ca8,"GeForce GTS 260M"},
    {0x0ca9,"GeForce GTS 250M"},
    {0x0cac,"GeForce GT 220/315"},
    {0x0caf,"GeForce GT 335M"},
    {0x0cb0,"GeForce GTS 350M"},
    {0x0cb1,"GeForce GTS 360M"},
    {0x0cbc,"Quadro FX 1800M"},
    {0x0dc0,"GeForce GT 440"},
    {0x0dc4,"GeForce GTS 450"},
    {0x0dc5,"GeForce GTS 450 OEM"},
    {0x0dc6,"GeForce GTS 450 OEM"},
    {0x0dcd,"GeForce GT 555M"},
    {0x0dce,"GeForce GT 555M"},
    {0x0dd1,"GeForce GTX 460M"},
    {0x0dd2,"GeForce GT 445M"},
    {0x0dd3,"GeForce GT 435M"},
    {0x0dd6,"GeForce GT 550M"},
    {0x0dd8,"Quadro 2000"},
    {0x0dda,"Quadro 2000M"},
    {0x0de0,"GeForce GT 440"},
    {0x0de1,"GeForce GT 430"},
    {0x0de2,"GeForce GT 420"},
    {0x0de3,"GeForce GT 635M"},
    {0x0de4,"GeForce GT 520"},
    {0x0de5,"GeForce GT 530"},
    {0x0de7,"GeForce GT 610"},
    {0x0de8,"GeForce GT 620M"},
    {0x0de9,"GeForce GT 620M/630M/635M/640M LE"},
    {0x0dea,"GeForce 610M"},
    {0x0deb,"GeForce GT 555M"},
    {0x0dec,"GeForce GT 525M"},
    {0x0ded,"GeForce GT 520M"},
    {0x0dee,"GeForce GT 415M"},
    {0x0def,"NVS 5400M"},
    {0x0df0,"GeForce GT 425M"},
    {0x0df1,"GeForce GT 420M"},
    {0x0df2,"GeForce GT 435M"},
    {0x0df3,"GeForce GT 420M"},
    {0x0df4,"GeForce GT 540M"},
    {0x0df5,"GeForce GT 525M"},
    {0x0df6,"GeForce GT 550M"},
    {0x0df7,"GeForce GT 520M"},
    {0x0df8,"Quadro 600"},
    {0x0df9,"Quadro 500M"},
    {0x0dfa,"Quadro 1000M"},
    {0x0dfc,"NVS 5200M"},
    {0x0e22,"GeForce GTX 460"},
    {0x0e23,"GeForce GTX 460 SE"},
    {0x0e24,"GeForce GTX 460 OEM"},
    {0x0e30,"GeForce GTX 470M"},
    {0x0e31,"GeForce GTX 485M"},
    {0x0e3a,"Quadro 3000M"},
    {0x0e3b,"Quadro 4000M"},
    {0x0f00,"GeForce GT 630"},
    {0x0f01,"GeForce GT 620"},
    {0x0f02,"GeForce GT 730"},
    {0x0f03,"GeForce GT 610"},
    {0x0f06,"GeForce GT 730"},
    {0x0fa0,"GK11x_FPGA"},
    {0x0fa5,"GK11x"},
    {0x0fa7,"Tegra on x86 (PEATRANS)"},
    {0x0fc0,"GeForce GT 640 OEM"},
    {0x0fc1,"GeForce GT 640"},
    {0x0fc2,"GeForce GT 630 OEM"},
    {0x0fc4,"D14P1-15"},
    {0x0fc5,"GeForce GT 1030"},
    {0x0fc6,"GeForce GTX 650"},
    {0x0fc8,"GeForce GT 740"},
    {0x0fc9,"GeForce GT 730"},
    {0x0fcb,"EXK107"},
    {0x0fcc,"GeForce GT 720"},
    {0x0fcd,"GeForce GT 755M"},
    {0x0fce,"GeForce GT 640M LE"},
    {0x0fcf,"GEN3 ESI"},
    {0x0fd0,"NB1G"},
    {0x0fd1,"GeForce GT 650M"},
    {0x0fd2,"GeForce GT 640M"},
    {0x0fd3,"GeForce GT 640M LE"},
    {0x0fd4,"GeForce GTX 660M"},
    {0x0fd5,"GeForce GT 650M Mac Edition"},
    {0x0fd6,"N13P-GS-W"},
    {0x0fd7,"GK107-GTX"},
    {0x0fd8,"GeForce GT 640M Mac Edition"},
    {0x0fd9,"GeForce GT 645M"},
    {0x0fda,"GK107-ES-A1"},
    {0x0fdb,"GK107-ESP-A1"},
    {0x0fdc,"GK107-INT22-A1"},
    {0x0fdd,"GK107-INT11-A1"},
    {0x0fde,"GK107-ES-KA-E1"},
    {0x0fdf,"GeForce GT 740M"},
    {0x0fe0,"GeForce GTX 660M Mac Edition"},
    {0x0fe1,"GeForce GT 730M"},
    {0x0fe2,"GeForce GT 745M"},
    {0x0fe3,"GeForce GT 745M"},
    {0x0fe4,"GeForce GT 750M"},
    {0x0fe5,"GeForce K340 USM"},
    {0x0fe6,"GRID K1 NVS USM"},
    {0x0fe7,"GRID K100 vGPU"},
    {0x0fe8,"N14P-GS"},
    {0x0fe9,"GeForce GT 750M Mac Edition"},
    {0x0fea,"GeForce GT 755M Mac Edition"},
    {0x0fec,"GeForce 710A"},
    {0x0fed,"GeForce 820M"},
    {0x0fee,"GeForce 810M"},
    {0x0fef,"GRID K340"},
    {0x0ff0,"NB1Q"},
    {0x0ff1,"NVS 1000"},
    {0x0ff2,"GRID K1"},
    {0x0ff3,"Quadro K420"},
    {0x0ff5,"GRID K1 Tesla USM"},
    {0x0ff6,"Quadro K1100M"},
    {0x0ff7,"GRID K140Q vGPU"},
    {0x0ff8,"Quadro K500M"},
    {0x0ff9,"Quadro K2000D"},
    {0x0ffa,"Quadro K600"},
    {0x0ffb,"Quadro K2000M"},
    {0x0ffc,"Quadro K1000M"},
    {0x0ffd,"NVS 510"},
    {0x0ffe,"Quadro K2000"},
    {0x0fff,"Quadro 410"},
    {0x1001,"GK110B GeForce GTX TITAN Z"},
    {0x1003,"GK110 GeForce GTX Titan LE"},
    {0x1004,"GeForce GTX 780"},
    {0x1005,"GK110 GeForce GTX TITAN"},
    {0x1007,"GeForce GTX 780 Rev. 2"},
    {0x1008,"GeForce GTX 780 Ti 6GB"},
    {0x100a,"GeForce GTX 780 Ti"},
    {0x100c,"GK110B GeForce GTX TITAN Black"},
    {0x101e,"Tesla K20X"},
    {0x101f,"Tesla K20"},
    {0x1020,"Tesla K20X"},
    {0x1021,"Tesla K20Xm"},
    {0x1022,"Tesla K20c"},
    {0x1023,"Tesla K40m"},
    {0x1024,"Tesla K40c"},
    {0x1026,"Tesla K20s"},
    {0x1027,"Tesla K40st"},
    {0x1028,"Tesla K20m"},
    {0x1029,"Tesla K40s"},
    {0x102a,"Tesla K40t"},
    {0x102d,"Tesla K80"},
    {0x102e,"Tesla K40d"},
    {0x102f,"GK110BGL Tesla Stella Solo"},
    {0x103a,"Quadro K6000"},
    {0x103c,"Quadro K5200"},
    {0x103f,"GK110BGL Tesla Stella SXM"},
    {0x1040,"GeForce GT 520"},
    {0x1042,"GeForce 510"},
    {0x1045,"GF119"},
    {0x1048,"GeForce 605"},
    {0x1049,"GeForce GT 620 OEM"},
    {0x104a,"GeForce GT 610"},
    {0x104b,"GeForce GT 625 OEM"},
    {0x104c,"GeForce GT 705"},
    {0x104d,"GeForce GT 710"},
    {0x1050,"GeForce GT 520M"},
    {0x1051,"GeForce GT 520MX"},
    {0x1052,"GeForce GT 520M"},
    {0x1054,"GeForce 410M"},
    {0x1055,"GeForce 410M"},
    {0x1056,"NVS 4200M"},
    {0x1057,"Quadro NVS 4200M"},
    {0x1058,"GeForce 610M"},
    {0x1059,"GeForce 610M"},
    {0x105a,"GeForce 610M"},
    {0x105b,"GeForce 705M"},
    {0x107c,"NVS 315"},
    {0x107d,"NVS 310"},
    {0x1080,"GeForce GTX 580"},
    {0x1081,"GeForce GTX 570"},
    {0x1082,"GeForce GTX 560 Ti OEM"},
    {0x1084,"GeForce GTX 560 OEM"},
    {0x1086,"GeForce GTX 570 Rev. 2"},
    {0x1087,"GeForce GTX 560 Ti 448 Cores"},
    {0x1088,"GeForce GTX 590"},
    {0x1089,"GeForce GTX 580 Rev. 2"},
    {0x108b,"GeForce GTX 580"},
    {0x108e,"Tesla C2090"},
    {0x1091,"Tesla M2090"},
    {0x1094,"Tesla M2075"},
    {0x1096,"Tesla C2050 / C2075"},
    {0x109a,"Quadro 5010M"},
    {0x109b,"Quadro 7000"},
    {0x10c0,"GeForce 9300 GS Rev. 2"},
    {0x10c3,"GeForce 8400 GS Rev. 3"},
    {0x10c5,"GeForce 405"},
    {0x10d8,"NVS 300"},
    {0x1140,"GeForce 610M/710M/810M/820M / GT 620M/625M/630M/720M"},
    {0x1180,"GeForce GTX 680"},
    {0x1182,"GeForce GTX 760 Ti"},
    {0x1183,"GeForce GTX 660 Ti"},
    {0x1184,"GeForce GTX 770"},
    {0x1185,"GeForce GTX 660 OEM"},
    {0x1186,"GeForce GTX 660 Ti"},
    {0x1187,"GeForce GTX 760"},
    {0x1188,"GeForce GTX 690"},
    {0x1189,"GeForce GTX 670"},
    {0x118a,"GRID K520"},
    {0x118b,"GRID K2 GeForce USM"},
    {0x118c,"GRID K2 NVS USM"},
    {0x118d,"GRID K200 vGPU"},
    {0x118e,"GeForce GTX 760 OEM"},
    {0x118f,"Tesla K10"},
    {0x1191,"GeForce GTX 760 Rev. 2"},
    {0x1193,"GeForce GTX 760 Ti OEM"},
    {0x1194,"Tesla K8"},
    {0x1195,"GeForce GTX 660 Rev. 2"},
    {0x1198,"GeForce GTX 880M"},
    {0x1199,"GeForce GTX 870M"},
    {0x119a,"GeForce GTX 860M"},
    {0x119d,"GeForce GTX 775M Mac Edition"},
    {0x119e,"GeForce GTX 780M Mac Edition"},
    {0x119f,"GeForce GTX 780M"},
    {0x11a0,"GeForce GTX 680M"},
    {0x11a1,"GeForce GTX 670MX"},
    {0x11a2,"GeForce GTX 675MX Mac Edition"},
    {0x11a3,"GeForce GTX 680MX"},
    {0x11a4,"GK104-ESA"},
    {0x11a5,"GK104-ESA"},
    {0x11a7,"GeForce GTX 675MX"},
    {0x11a8,"Quadro K5100M"},
    {0x11a9,"GeForce GTX 870M"},
    {0x11aa,"GK104-INT"},
    {0x11ac,"GK104-CS"},
    {0x11af,"GK104GLM GRID IceCube"},
    {0x11b0,"GRID K240Q / K260Q vGPU"},
    {0x11b1,"GRID K2 Tesla USM"},
    {0x11b4,"Quadro K4200"},
    {0x11b6,"Quadro K3100M"},
    {0x11b7,"Quadro K4100M"},
    {0x11b8,"Quadro K5100M"},
    {0x11b9,"GK104GLM"},
    {0x11ba,"Quadro K5000"},
    {0x11bb,"Quadro 4100"},
    {0x11bc,"Quadro K5000M"},
    {0x11bd,"Quadro K4000M"},
    {0x11be,"Quadro K3000M"},
    {0x11bf,"GRID K2"},
    {0x11c0,"GeForce GTX 660"},
    {0x11c1,"D14P2-30"},
    {0x11c2,"GeForce GTX 650 Ti Boost"},
    {0x11c3,"GeForce GTX 650 Ti OEM"},
    {0x11c4,"GeForce GTX 645 OEM"},
    {0x11c5,"GeForce GT 740"},
    {0x11c6,"GeForce GTX 650 Ti"},
    {0x11c7,"GeForce GTX 750 Ti"},
    {0x11c8,"GeForce GTX 650 OEM"},
    {0x11cb,"GeForce GT 740"},
    {0x11d0,"GK106-INT353"},
    {0x11d1,"GK106-INT343"},
    {0x11d2,"GK106-INT232"},
    {0x11d3,"GK106-ES"},
    {0x11e0,"GeForce GTX 770M"},
    {0x11e1,"GeForce GTX 765M"},
    {0x11e2,"GeForce GTX 765M"},
    {0x11e3,"GeForce GTX 760M"},
    {0x11e7,"GK106M"},
    {0x11fa,"Quadro K4000"},
    {0x11fc,"Quadro K2100M"},
    {0x11ff,"NB1Q"},
    {0x1200,"GeForce GTX 560 Ti"},
    {0x1201,"GeForce GTX 560"},
    {0x1202,"GeForce GTX 560 Ti OEM"},
    {0x1203,"GeForce GTX 460 SE v2"},
    {0x1205,"GeForce GTX 460 v2"},
    {0x1206,"GeForce GTX 555"},
    {0x1207,"GeForce GT 645 OEM"},
    {0x1208,"GeForce GTX 560 SE"},
    {0x1210,"GeForce GTX 570M"},
    {0x1211,"GeForce GTX 580M"},
    {0x1212,"GeForce GTX 675M"},
    {0x1213,"GeForce GTX 670M"},
    {0x1241,"GeForce GT 545 OEM"},
    {0x1243,"GeForce GT 545"},
    {0x1244,"GeForce GTX 550 Ti"},
    {0x1245,"GeForce GTS 450 Rev. 2"},
    {0x1246,"GeForce GT 550M"},
    {0x1247,"GeForce GT 555M/635M"},
    {0x1248,"GeForce GT 555M/635M"},
    {0x1249,"GeForce GTS 450 Rev. 3"},
    {0x124b,"GeForce GT 640 OEM"},
    {0x124d,"GeForce GT 555M/635M"},
    {0x1251,"GeForce GT 560M"},
    {0x1280,"GeForce GT 635"},
    {0x1281,"GeForce GT 710"},
    {0x1282,"GeForce GT 640 Rev. 2"},
    {0x1283,"D15M2-10"},
    {0x1284,"GeForce GT 630 Rev. 2"},
    {0x1285,"GK208-100"},
    {0x1286,"GeForce GT 720"},
    {0x1287,"GeForce GT 730"},
    {0x1288,"GeForce GT 720"},
    {0x1289,"GeForce GT 710"},
    {0x128a,"GK208B"},
    {0x128b,"GeForce GT 710"},
    {0x128c,"GK208B"},
    {0x1290,"GeForce GT 730M"},
    {0x1291,"GeForce GT 735M"},
    {0x1292,"GeForce GT 740M"},
    {0x1293,"GeForce GT 730M"},
    {0x1294,"GeForce GT 740M"},
    {0x1295,"GeForce 710M"},
    {0x1296,"GeForce 825M"},
    {0x1298,"GeForce GT 720M"},
    {0x1299,"GeForce 920M"},
    {0x129a,"GeForce 910M"},
    {0x12a0,"GK208"},
    {0x12ad,"GK208-ES"},
    {0x12ae,"GK208-CS1-C"},
    {0x12af,"GK208-INT"},
    {0x12b0,"GK208-CS-Q"},
    {0x12b1,"GK208 INT"},
    {0x12b9,"Quadro K610M"},
    {0x12ba,"Quadro K510M"},
    {0x130b,"Q12U-1"},
    {0x1340,"GeForce 830M"},
    {0x1341,"GeForce 840M"},
    {0x1344,"GeForce 845M"},
    {0x1346,"GeForce 930M"},
    {0x1347,"GeForce 940M"},
    {0x1348,"GeForce 945M / 945A"},
    {0x1349,"GeForce 930M"},
    {0x134b,"GeForce 940MX"},
    {0x134d,"GeForce 940MX"},
    {0x134e,"GeForce 930MX"},
    {0x134f,"GeForce 920MX"},
    {0x137a,"Quadro K620M / Quadro M500M"},
    {0x137b,"Quadro M520 Mobile"},
    {0x137d,"GeForce 940A"},
    {0x1380,"GeForce GTX 750 Ti"},
    {0x1381,"GeForce GTX 750"},
    {0x1382,"GeForce GTX 745"},
    {0x1389,"GRID M30"},
    {0x1390,"GeForce 845M"},
    {0x1391,"GeForce GTX 850M"},
    {0x1392,"GeForce GTX 860M"},
    {0x1393,"GeForce 840M"},
    {0x1398,"GeForce 845M"},
    {0x1399,"GeForce 945M"},
    {0x139a,"GeForce GTX 950M"},
    {0x139b,"GeForce GTX 960M"},
    {0x139c,"GeForce 940M"},
    {0x139d,"GeForce GTX 750 Ti"},
    {0x13ad,"GM107 INT52"},
    {0x13ae,"GM107 CS1"},
    {0x13b0,"Quadro M2000M"},
    {0x13b1,"Quadro M1000M"},
    {0x13b2,"Quadro M600M"},
    {0x13b3,"Quadro K2200M"},
    {0x13b4,"Quadro M620 Mobile"},
    {0x13b6,"Quadro M1200 Mobile"},
    {0x13b9,"NVS 810"},
    {0x13ba,"Quadro K2200"},
    {0x13bb,"Quadro K620"},
    {0x13bc,"Quadro K1200"},
    {0x13bd,"Tesla M10"},
    {0x13be,"GM107 CS1"},
    {0x13bf,"GM107 INT52"},
    {0x13c0,"GeForce GTX 980"},
    {0x13c1,"GM204"},
    {0x13c2,"GeForce GTX 970"},
    {0x13c3,"GM204"},
    {0x13c4,"D17U-20"},
    {0x13d7,"GeForce GTX 980M"},
    {0x13d8,"GeForce GTX 960 OEM / 970M"},
    {0x13d9,"GeForce GTX 965M"},
    {0x13da,"GeForce GTX 980 Mobile"},
    {0x13e4,"GM204 Graphics ES-A"},
    {0x13e7,"GeForce GTX 980 Engineering Sample"},
    {0x13f0,"Quadro M5000"},
    {0x13f1,"Quadro M4000"},
    {0x13f2,"Tesla M60"},
    {0x13f3,"Tesla M6"},
    {0x13f8,"Quadro M5000M / M5000 SE"},
    {0x13f9,"Quadro M4000M"},
    {0x13fa,"Quadro M3000M"},
    {0x13fb,"Quadro M5500"},
    {0x1401,"GeForce GTX 960"},
    {0x1402,"GeForce GTX 950"},
    {0x1404,"GeForce GTX 960 FAKE"},
    {0x1406,"GeForce GTX 960 OEM"},
    {0x1407,"GeForce GTX 750 v2"},
    {0x1427,"GeForce GTX 965M"},
    {0x1430,"Quadro M2000"},
    {0x1431,"Tesla M4"},
    {0x1436,"Quadro M2200 Mobile"},
    {0x15c2,"CMP 100-100"},
    {0x15f0,"Quadro GP100"},
    {0x15f1,"GP100GL"},
    {0x15f7,"Tesla P100 PCIe 12GB"},
    {0x15f8,"Tesla P100 PCIe 16GB"},
    {0x15f9,"Tesla P100 SXM2 16GB"},
    {0x15fa,"DGX Station / PH402 SKU 200"},
    {0x15fb,"GP100 SKU 200"},
    {0x15fc,"Tesla P100-DGXS-16GB"},
    {0x15ff,"GP100 SKU 15ff"},
    {0x1613,"GRID M60 Service Provider"},
    {0x1617,"GeForce GTX 980M"},
    {0x1618,"GeForce GTX 970M"},
    {0x1619,"GeForce GTX 965M"},
    {0x161a,"GeForce GTX 980 Mobile"},
    {0x1667,"GeForce GTX 965M"},
    {0x1676,"Quadro M2200 Mobile"},
    {0x1725,"GP100"},
    {0x172e,"GP100"},
    {0x172f,"GP100"},
    {0x174d,"GeForce MX130"},
    {0x174e,"GeForce MX110"},
    {0x1789,"GRID M3-3020"},
    {0x179c,"GeForce 940MX"},
    {0x17c2,"GM200 GeForce GTX TITAN X"},
    {0x17c8,"GeForce GTX 980 Ti"},
    {0x17f0,"Quadro M6000"},
    {0x17f1,"Quadro M6000 24GB"},
    {0x17fd,"Tesla M40"},
    {0x1b00,"GP102 TITAN X Pascal"},
    {0x1b01,"GeForce GTX 1080 Ti 10GB"},
    {0x1b02,"GP102 TITAN Xp"},
    {0x1b04,"GP102"},
    {0x1b06,"GeForce GTX 1080 Ti"},
    {0x1b07,"P102-100"},
    {0x1b30,"Quadro P6000"},
    {0x1b38,"Tesla P40"},
    {0x1b39,"Tesla P10"},
    {0x1b70,"GP102GL"},
    {0x1b78,"GP102GL"},
    {0x1b80,"GeForce GTX 1080"},
    {0x1b81,"GeForce GTX 1070"},
    {0x1b82,"GeForce GTX 1070 Ti"},
    {0x1b83,"GeForce GTX 1060 6GB"},
    {0x1b84,"GeForce GTX 1060 3GB"},
    {0x1b87,"P104-100"},
    {0x1ba0,"GeForce GTX 1080 Mobile"},
    {0x1ba1,"GeForce GTX 1070 Mobile"},
    {0x1ba2,"GeForce GTX 1070 Mobile"},
    {0x1ba9,"GP104M"},
    {0x1baa,"GP104M"},
    {0x1bad,"GeForce GTX 1070 Engineering Sample"},
    {0x1bb0,"Quadro P5000"},
    {0x1bb1,"Quadro P4000"},
    {0x1bb3,"Tesla P4"},
    {0x1bb4,"Tesla P6"},
    {0x1bb5,"Quadro P5200 Mobile"},
    {0x1bb6,"Quadro P5000 Mobile"},
    {0x1bb7,"Quadro P4000 Mobile"},
    {0x1bb8,"Quadro P3000 Mobile"},
    {0x1bb9,"Quadro P4200 Mobile"},
    {0x1bbb,"Quadro P3200 Mobile"},
    {0x1bc7,"P104-101"},
    {0x1be0,"GeForce GTX 1080 Mobile"},
    {0x1be1,"GeForce GTX 1070 Mobile"},
    {0x1c00,"GP106"},
    {0x1c01,"GP106"},
    {0x1c02,"GeForce GTX 1060 3GB"},
    {0x1c03,"GeForce GTX 1060 6GB"},
    {0x1c04,"GeForce GTX 1060 5GB"},
    {0x1c06,"GeForce GTX 1060 6GB Rev. 2"},
    {0x1c07,"P106-100"},
    {0x1c09,"P106-090"},
    {0x1c20,"GeForce GTX 1060 Mobile"},
    {0x1c21,"GeForce GTX 1050 Ti Mobile"},
    {0x1c22,"GeForce GTX 1050 Mobile"},
    {0x1c23,"GeForce GTX 1060 Mobile Rev. 2"},
    {0x1c2d,"GP106M"},
    {0x1c30,"Quadro P2000"},
    {0x1c31,"Quadro P2200"},
    {0x1c35,"Quadro P2000 Mobile / DRIVE PX 2 AutoChauffeur"},
    {0x1c36,"P106M"},
    {0x1c60,"GeForce GTX 1060 Mobile 6GB"},
    {0x1c61,"GeForce GTX 1050 Ti Mobile"},
    {0x1c62,"GeForce GTX 1050 Mobile"},
    {0x1c70,"GP106GL"},
    {0x1c81,"GeForce GTX 1050"},
    {0x1c82,"GeForce GTX 1050 Ti"},
    {0x1c83,"GeForce GTX 1050 3GB"},
    {0x1c8c,"GeForce GTX 1050 Ti Mobile"},
    {0x1c8d,"GeForce GTX 1050 Mobile"},
    {0x1c8e,"GP107M"},
    {0x1c8f,"GeForce GTX 1050 Ti Max-Q"},
    {0x1c90,"GeForce MX150"},
    {0x1c91,"GeForce GTX 1050 3 GB Max-Q"},
    {0x1c92,"GeForce GTX 1050 Mobile"},
    {0x1c94,"GeForce MX350"},
    {0x1c96,"GeForce MX350"},
    {0x1ca7,"GP107GL"},
    {0x1ca8,"GP107GL"},
    {0x1caa,"GP107GL"},
    {0x1cb1,"Quadro P1000"},
    {0x1cb2,"Quadro P600"},
    {0x1cb3,"Quadro P400"},
    {0x1cb6,"Quadro P620"},
    {0x1cba,"Quadro P2000 Mobile"},
    {0x1cbb,"Quadro P1000 Mobile"},
    {0x1cbc,"Quadro P600 Mobile"},
    {0x1cbd,"Quadro P620"},
    {0x1ccc,"GeForce GTX 1050 Ti Mobile"},
    {0x1ccd,"GeForce GTX 1050 Mobile"},
    {0x1cfa,"Quadro P2000"},
    {0x1cfb,"Quadro P1000"},
    {0x1d01,"GeForce GT 1030"},
    {0x1d02,"GeForce GT 1010"},
    {0x1d10,"GeForce MX150"},
    {0x1d11,"GeForce MX230"},
    {0x1d12,"GeForce MX150"},
    {0x1d13,"GeForce MX250"},
    {0x1d16,"GeForce MX330"},
    {0x1d33,"Quadro P500 Mobile"},
    {0x1d34,"Quadro P520"},
    {0x1d52,"GeForce MX250"},
    {0x1d56,"GeForce MX330"},
    {0x1d81,"GV100 TITAN V"},
    {0x1d83,"CMP 100-200"},
    {0x1d84,"CMP 100-210"},
    {0x1db0,"Tesla GV100 SXM2-16GB SKU 890"},
    {0x1db1,"Tesla V100 SXM2 16GB"},
    {0x1db2,"Tesla V100 DGXS 16GB"},
    {0x1db3,"Tesla V100 FHHL 16GB"},
    {0x1db4,"Tesla V100 PCIe 16GB"},
    {0x1db5,"Tesla V100 SXM2 32GB"},
    {0x1db6,"Tesla V100 PCIe 32GB"},
    {0x1db7,"Tesla V100 DGXS 32GB"},
    {0x1db8,"Tesla V100 SXM3 32GB"},
    {0x1dba,"Quadro GV100"},
    {0x1dbd,"Tesla GV100 DGX1-V"},
    {0x1dbe,"GV100 Engineering Sample"},
    {0x1dc1,"CMP 100-200"},
    {0x1df0,"Tesla PG500-216"},
    {0x1df2,"Tesla PG503-216"},
    {0x1df4,"CMP 100-210"},
    {0x1df5,"Tesla V100 SXM2 16GB"},
    {0x1df6,"Tesla V100S PCIe 32GB"},
    {0x1e02,"TU102 TITAN RTX"},
    {0x1e03,"GeForce RTX 2080 Ti 12GB"},
    {0x1e04,"GeForce RTX 2080 Ti"},
    {0x1e07,"GeForce RTX 2080 Ti Rev. A"},
    {0x1e09,"CMP 50HX"},
    {0x1e2d,"GeForce RTX 2080 Ti Engineering Sample"},
    {0x1e2e,"GeForce RTX 2080 Ti 12GB Engineering Sample"},
    {0x1e30,"Quadro RTX 6000/8000"},
    {0x1e35,"Tesla T10"},
    {0x1e36,"Quadro RTX 6000"},
    {0x1e37,"Tesla T10 16GB / GRID RTX T10-2/T10-4/T10-8"},
    {0x1e38,"Tesla T40 24GB"},
    {0x1e3c,"TU102GL"},
    {0x1e3d,"TU102GL"},
    {0x1e3e,"TU102GL"},
    {0x1e78,"Quadro RTX 6000/8000"},
    {0x1e81,"GeForce RTX 2080 SUPER"},
    {0x1e82,"GeForce RTX 2080"},
    {0x1e84,"GeForce RTX 2070 SUPER"},
    {0x1e87,"GeForce RTX 2080 Rev. A"},
    {0x1e89,"GeForce RTX 2060"},
    {0x1e90,"GeForce RTX 2080 Mobile"},
    {0x1e91,"GeForce RTX 2070 SUPER Mobile / Max-Q"},
    {0x1e93,"GeForce RTX 2080 SUPER Mobile / Max-Q"},
    {0x1eab,"TU104M"},
    {0x1eae,"GeForce GTX 2080 Engineering Sample"},
    {0x1eb0,"Quadro RTX 5000"},
    {0x1eb1,"Quadro RTX 4000"},
    {0x1eb4,"T4G"},
    {0x1eb5,"Quadro RTX 5000 Mobile / Max-Q"},
    {0x1eb6,"Quadro RTX 4000 Mobile / Max-Q"},
    {0x1eb8,"Tesla T4"},
    {0x1eb9,"TU104GL"},
    {0x1eba,"PG189 SKU600"},
    {0x1ebe,"TU104GL"},
    {0x1ec2,"GeForce RTX 2070 SUPER"},
    {0x1ec7,"GeForce RTX 2070 SUPER"},
    {0x1ed0,"GeForce RTX 2080 Mobile"},
    {0x1ed1,"GeForce RTX 2070 SUPER Mobile / Max-Q"},
    {0x1ed3,"GeForce RTX 2080 SUPER Mobile / Max-Q"},
    {0x1ef5,"Quadro RTX 5000 Mobile Refresh"},
    {0x1f02,"GeForce RTX 2070"},
    {0x1f03,"GeForce RTX 2060 12GB"},
    {0x1f04,"TU106"},
    {0x1f06,"GeForce RTX 2060 SUPER"},
    {0x1f07,"GeForce RTX 2070 Rev. A"},
    {0x1f08,"GeForce RTX 2060 Rev. A"},
    {0x1f09,"GeForce GTX 1660 SUPER"},
    {0x1f0a,"GeForce GTX 1650"},
    {0x1f0b,"CMP 40HX"},
    {0x1f10,"GeForce RTX 2070 Mobile"},
    {0x1f11,"GeForce RTX 2060 Mobile"},
    {0x1f12,"GeForce RTX 2060 Max-Q"},
    {0x1f14,"GeForce RTX 2070 Mobile / Max-Q Refresh"},
    {0x1f15,"GeForce RTX 2060 Mobile"},
    {0x1f2e,"TU106M"},
    {0x1f36,"Quadro RTX 3000 Mobile / Max-Q"},
    {0x1f42,"GeForce RTX 2060 SUPER"},
    {0x1f47,"GeForce RTX 2060 SUPER"},
    {0x1f50,"GeForce RTX 2070 Mobile / Max-Q"},
    {0x1f51,"GeForce RTX 2060 Mobile"},
    {0x1f54,"GeForce RTX 2070 Mobile"},
    {0x1f55,"GeForce RTX 2060 Mobile"},
    {0x1f76,"Quadro RTX 3000 Mobile Refresh"},
    {0x1f81,"TU117"},
    {0x1f82,"GeForce GTX 1650"},
    {0x1f83,"GeForce GTX 1630"},
    {0x1f91,"GeForce GTX 1650 Mobile / Max-Q"},
    {0x1f92,"GeForce GTX 1650 Mobile"},
    {0x1f94,"GeForce GTX 1650 Mobile"},
    {0x1f95,"GeForce GTX 1650 Ti Mobile"},
    {0x1f96,"GeForce GTX 1650 Mobile / Max-Q"},
    {0x1f97,"GeForce MX450"},
    {0x1f98,"GeForce MX450"},
    {0x1f99,"GeForce GTX 1650 Mobile / Max-Q"},
    {0x1f9c,"GeForce MX450"},
    {0x1f9d,"GeForce GTX 1650 Mobile / Max-Q"},
    {0x1f9f,"GeForce MX550"},
    {0x1fa0,"GeForce MX550"},
    {0x1fa1,"TU117M"},
    {0x1fae,"TU117GL"},
    {0x1fb0,"Quadro T1000 Mobile"},
    {0x1fb1,"T600"},
    {0x1fb2,"Quadro T400 Mobile"},
    {0x1fb6,"T600 Laptop"},
    {0x1fb7,"T550 Laptop"},
    {0x1fb8,"Quadro T2000 Mobile / Max-Q"},
    {0x1fb9,"Quadro T1000 Mobile"},
    {0x1fba,"T600 Mobile"},
    {0x1fbb,"Quadro T500 Mobile"},
    {0x1fbc,"T1200 Laptop"},
    {0x1fbf,"TU117GL"},
    {0x1fd9,"GeForce GTX 1650 Mobile Refresh"},
    {0x1fdd,"GeForce GTX 1650 Mobile Refresh"},
    {0x1ff0,"T1000 8GB"},
    {0x1ff2,"T400 4GB / T400E"},
    {0x1ff9,"Quadro T1000 Mobile"},
    {0x2080,"GA100"},
    {0x2081,"GA100"},
    {0x2082,"CMP 170HX"},
    {0x20b0,"A100 SXM4 40GB"},
    {0x20b1,"A100 PCIe 40GB"},
    {0x20b2,"A100 SXM4 80GB"},
    {0x20b3,"A100-SXM-64GB"},
    {0x20b4,"GA100"},
    {0x20b5,"A100 PCIe 80GB"},
    {0x20b6,"PG506-232"},
    {0x20b7,"A30 PCIe"},
    {0x20b8,"A100X"},
    {0x20b9,"A30X"},
    {0x20bb,"DRIVE A100 PROD"},
    {0x20bd,"A800 SXM4 40GB"},
    {0x20be,"GRID A100A"},
    {0x20bf,"GRID A100B"},
    {0x20c0,"GA100 Initial DevID"},
    {0x20c2,"CMP 170HX"},
    {0x20f0,"A100-PG506-207"},
    {0x20f1,"A100 PCIe 40GB"},
    {0x20f2,"A100-PG506-217"},
    {0x20f3,"A800-SXM4-80GB"},
    {0x20f5,"A800 80GB PCIe"},
    {0x20f6,"A800 40GB PCIe"},
    {0x20fd,"AX800 Converged Accelerator"},
    {0x20fe,"GA100 INT SKU"},
    {0x20ff,"GA100"},
    {0x2182,"GeForce GTX 1660 Ti"},
    {0x2183,"TU116"},
    {0x2184,"GeForce GTX 1660"},
    {0x2186,"PG160 SKU18"},
    {0x2187,"GeForce GTX 1650 SUPER"},
    {0x2188,"GeForce GTX 1650"},
    {0x2189,"CMP 30HX"},
    {0x2191,"GeForce GTX 1660 Ti Mobile"},
    {0x2192,"GeForce GTX 1650 Ti Mobile"},
    {0x21ae,"TU116GL"},
    {0x21bf,"TU116GL"},
    {0x21c2,"TU116"},
    {0x21c3,"TU116"},
    {0x21c4,"GeForce GTX 1660 SUPER"},
    {0x21d1,"GeForce GTX 1660 Ti Mobile"},
    {0x2200,"GA102"},
    {0x2203,"GeForce RTX 3090 Ti"},
    {0x2204,"GeForce RTX 3090"},
    {0x2205,"GeForce RTX 3080 Ti 20GB"},
    {0x2206,"GeForce RTX 3080"},
    {0x2207,"GeForce RTX 3070 Ti"},
    {0x2208,"GeForce RTX 3080 Ti"},
    {0x220a,"GeForce RTX 3080 12GB"},
    {0x220d,"CMP 90HX"},
    {0x2216,"GeForce RTX 3080 Lite Hash Rate"},
    {0x222b,"GeForce RTX 3090 Engineering Sample"},
    {0x222f,"GeForce RTX 3080 11GB / 12GB Engineering Sample"},
    {0x2230,"RTX A6000"},
    {0x2231,"RTX A5000"},
    {0x2232,"RTX A4500"},
    {0x2233,"RTX A5500"},
    {0x2235,"A40"},
    {0x2236,"A10"},
    {0x2237,"A10G"},
    {0x2238,"A10M"},
    {0x223f,"GA102GL"},
    {0x22ce,"GB10 GEN5 X4 PCIe host"},
    {0x22d0,"GB10 GEN4 X1 PCIe host"},
    {0x2302,"GH100"},
    {0x230c,"H20 NVL16"},
    {0x230e,"H20 NVL16"},
    {0x2313,"H100 CNX"},
    {0x2321,"H100L 94GB"},
    {0x2322,"H800 PCIe"},
    {0x2324,"H800"},
    {0x2328,"H20B"},
    {0x2329,"H20"},
    {0x232c,"H20 HBM3e"},
    {0x2330,"H100 SXM5 80GB"},
    {0x2331,"H100 PCIe"},
    {0x2335,"H200 SXM 141GB"},
    {0x2336,"H100"},
    {0x2337,"H100 SXM5 64GB"},
    {0x2338,"H100 SXM5 96GB"},
    {0x2339,"H100 SXM5 94GB"},
    {0x233a,"H800L 94GB"},
    {0x233b,"H200 NVL"},
    {0x233d,"H100 96GB"},
    {0x2342,"GH200 120GB / 480GB"},
    {0x2343,"GH100"},
    {0x2345,"GH100-88K-A1"},
    {0x2348,"GH200 144G HBM3e"},
    {0x237e,"H100 GH3"},
    {0x237f,"GH100 Skinny Joe"},
    {0x23b0,"GH100"},
    {0x23f0,"GH100"},
    {0x2414,"GeForce RTX 3060 Ti"},
    {0x2420,"GeForce RTX 3080 Ti Mobile"},
    {0x2438,"RTX A5500 Laptop"},
    {0x2460,"GeForce RTX 3080 Ti Laptop"},
    {0x2480,"GA104 Reserved Dev ID A"},
    {0x2482,"GeForce RTX 3070 Ti"},
    {0x2483,"GA104"},
    {0x2484,"GeForce RTX 3070"},
    {0x2486,"GeForce RTX 3060 Ti"},
    {0x2487,"GeForce RTX 3060"},
    {0x2488,"GeForce RTX 3070 Lite Hash Rate"},
    {0x2489,"GeForce RTX 3060 Ti Lite Hash Rate"},
    {0x248a,"CMP 70HX"},
    {0x248c,"GeForce RTX 3070 Ti"},
    {0x248d,"GeForce RTX 3070"},
    {0x248e,"GeForce RTX 3060 Ti"},
    {0x249c,"GeForce RTX 3080 Mobile / Max-Q 8GB/16GB"},
    {0x249d,"GeForce RTX 3070 Mobile / Max-Q"},
    {0x249f,"GA104M"},
    {0x24a0,"Geforce RTX 3070 Ti Laptop"},
    {0x24a4,"GA104M"},
    {0x24ac,"GeForce RTX 30x0 Engineering Sample"},
    {0x24ad,"GeForce RTX 3060 Engineering Sample"},
    {0x24af,"GeForce RTX 3070 Engineering Sample"},
    {0x24b0,"RTX A4000"},
    {0x24b1,"RTX A4000H"},
    {0x24b6,"RTX A5000 Mobile"},
    {0x24b7,"RTX A4000 Mobile"},
    {0x24b8,"RTX A3000 Mobile"},
    {0x24b9,"RTX A3000 12GB Laptop"},
    {0x24ba,"RTX A4500 Laptop"},
    {0x24bb,"RTX A3000 Laptop"},
    {0x24bf,"GeForce RTX 3070 Engineering Sample"},
    {0x24c0,"GA104 Initial Dev ID B"},
    {0x24c7,"GeForce RTX 3060 8GB"},
    {0x24c8,"GeForce RTX 3070 GDDR6X"},
    {0x24c9,"GeForce RTX 3060 Ti GDDR6X"},
    {0x24dc,"GeForce RTX 3080 Mobile / Max-Q 8GB/16GB"},
    {0x24dd,"GeForce RTX 3070 Mobile / Max-Q"},
    {0x24df,"GA104M"},
    {0x24e0,"Geforce RTX 3070 Ti Laptop"},
    {0x24fa,"RTX A4500 Embedded"},
    {0x2501,"GeForce RTX 3060"},
    {0x2503,"GeForce RTX 3060"},
    {0x2504,"GeForce RTX 3060 Lite Hash Rate"},
    {0x2505,"GA106"},
    {0x2507,"Geforce RTX 3050"},
    {0x2508,"GeForce RTX 3050 OEM"},
    {0x2509,"GeForce RTX 3060 12GB Rev. 2"},
    {0x2520,"GeForce RTX 3060 Mobile / Max-Q"},
    {0x2521,"GeForce RTX 3060 Laptop"},
    {0x2523,"GeForce RTX 3050 Ti Mobile / Max-Q"},
    {0x252f,"GeForce RTX 3060 Engineering Sample"},
    {0x2531,"RTX A2000"},
    {0x2544,"GeForce RTX 3060"},
    {0x2560,"GeForce RTX 3060 Mobile / Max-Q"},
    {0x2561,"GeForce RTX 3060 Laptop"},
    {0x2563,"GeForce RTX 3050 Ti Mobile / Max-Q"},
    {0x2571,"RTX A2000 12GB"},
    {0x2582,"GeForce RTX 3050 8GB"},
    {0x2583,"GeForce RTX 3050 4GB"},
    {0x2584,"GeForce RTX 3050 6GB"},
    {0x25a0,"GeForce RTX 3050 Ti Mobile"},
    {0x25a2,"GeForce RTX 3050 Mobile"},
    {0x25a3,"GA107"},
    {0x25a4,"GA107"},
    {0x25a5,"GeForce RTX 3050 Mobile"},
    {0x25a6,"GeForce MX570"},
    {0x25a7,"GeForce MX570"},
    {0x25a9,"GeForce RTX 2050"},
    {0x25aa,"GeForce MX570 A"},
    {0x25ab,"GeForce RTX 3050 4GB Laptop"},
    {0x25ac,"GeForce RTX 3050 6GB Laptop"},
    {0x25ad,"GeForce RTX 2050"},
    {0x25af,"GeForce RTX 3050 Engineering Sample"},
    {0x25b0,"RTX A1000"},
    {0x25b2,"RTX A400"},
    {0x25b5,"RTX A4 Mobile"},
    {0x25b6,"A2 / A16"},
    {0x25b8,"RTX A2000 Mobile"},
    {0x25b9,"RTX A1000 Laptop"},
    {0x25ba,"RTX A2000 8GB Laptop"},
    {0x25bb,"RTX A500 Laptop"},
    {0x25bc,"RTX A1000 6GB Laptop"},
    {0x25bd,"RTX A500 Laptop"},
    {0x25e0,"GeForce RTX 3050 Ti Mobile"},
    {0x25e2,"GeForce RTX 3050 Mobile"},
    {0x25e5,"GeForce RTX 3050 Mobile"},
    {0x25ec,"GeForce RTX 3050 6GB Laptop"},
    {0x25ed,"GeForce RTX 2050"},
    {0x25f9,"RTX A1000 Embedded"},
    {0x25fa,"RTX A2000 Embedded"},
    {0x25fb,"RTX A500 Embedded"},
    {0x2681,"AD102 RTX TITAN Ada"},
    {0x2684,"GeForce RTX 4090"},
    {0x2685,"GeForce RTX 4090 D"},
    {0x2689,"GeForce RTX 4070 Ti SUPER"},
    {0x26af,"PG137"},
    {0x26b1,"RTX 6000 Ada Generation"},
    {0x26b2,"RTX 5000 Ada Generation"},
    {0x26b3,"RTX 5880 Ada Generation"},
    {0x26b5,"L40"},
    {0x26b7,"L20"},
    {0x26b8,"L40G"},
    {0x26b9,"L40S"},
    {0x26ba,"L20"},
    {0x26bb,"L30"},
    {0x26f5,"L40 CNX"},
    {0x2702,"GeForce RTX 4080 SUPER"},
    {0x2703,"GeForce RTX 4080 SUPER"},
    {0x2704,"GeForce RTX 4080"},
    {0x2705,"GeForce RTX 4070 Ti SUPER"},
    {0x2709,"GeForce RTX 4070"},
    {0x2717,"GeForce RTX 4090 Laptop"},
    {0x2730,"RTX 5000 Ada Generation Laptop"},
    {0x2757,"GeForce RTX 4090 Laptop"},
    {0x2770,"RTX 5000 Ada Generation Embedded"},
    {0x2782,"GeForce RTX 4070 Ti"},
    {0x2783,"GeForce RTX 4070 SUPER"},
    {0x2785,"AC AD104 20GB"},
    {0x2786,"GeForce RTX 4070"},
    {0x2788,"GeForce RTX 4060 Ti"},
    {0x27a0,"GeForce RTX 4080 Max-Q / Mobile"},
    {0x27b0,"RTX 4000 SFF Ada Generation"},
    {0x27b1,"RTX 4500 Ada Generation"},
    {0x27b2,"RTX 4000 Ada Generation"},
    {0x27b7,"L16"},
    {0x27ba,"RTX 4000 Ada Generation Laptop"},
    {0x27bb,"RTX 3500 Ada Generation Laptop"},
    {0x27e0,"GeForce RTX 4080 Max-Q / Mobile"},
    {0x27fa,"RTX 4000 Ada Generation Embedded"},
    {0x27fb,"RTX 3500 Ada Generation Embedded"},
    {0x2803,"GeForce RTX 4060 Ti"},
    {0x2805,"GeForce RTX 4060 Ti 16GB"},
    {0x2808,"GeForce RTX 4060"},
    {0x2820,"GeForce RTX 4070 Max-Q / Mobile"},
    {0x2822,"GeForce RTX 3050 A Laptop"},
    {0x2838,"RTX 3000 Ada Generation Laptop"},
    {0x2860,"GeForce RTX 4070 Max-Q / Mobile"},
    {0x2878,"RTX 3000 Ada Generation Embedded"},
    {0x2882,"GeForce RTX 4060"},
    {0x28a0,"GeForce RTX 4060 Max-Q / Mobile"},
    {0x28a1,"GeForce RTX 4050 Max-Q / Mobile"},
    {0x28a3,"GeForce RTX 3050 A Laptop"},
    {0x28b0,"RTX 2000 / 2000E Ada Generation"},
    {0x28b8,"RTX 2000 Ada Generation Laptop"},
    {0x28b9,"RTX 1000 Ada Generation Laptop"},
    {0x28ba,"RTX 500 Ada Generation Laptop"},
    {0x28bb,"RTX 500 Ada Generation Laptop"},
    {0x28e0,"GeForce RTX 4060 Max-Q / Mobile"},
    {0x28e1,"GeForce RTX 4050 Max-Q / Mobile"},
    {0x28e3,"GeForce RTX 3050 A Laptop"},
    {0x28f8,"RTX 2000 Ada Generation Embedded"},
    {0x2900,"GB100 Reserved Dev ID A"},
    {0x2901,"B200"},
    {0x2909,"HGX B200 168GB"},
    {0x2924,"GB100"},
    {0x2925,"GB100"},
    {0x293d,"GB100"},
    {0x2940,"GB100 Reserved Dev ID B"},
    {0x2941,"HGX GB200"},
    {0x297e,"GB100"},
    {0x2980,"GB102 Reserved Dev ID A"},
    {0x29bb,"DRIVE P2021"},
    {0x29c0,"GB102 Reserved Dev ID B"},
    {0x29f1,"GB102"},
    {0x2b00,"GB10B Jetson AGX Thor"},
    {0x2b85,"GeForce RTX 5090"},
    {0x2b87,"GeForce RTX 5090 D"},
    {0x2b8c,"GeForce RTX 5090 D V2"},
    {0x2bb1,"RTX PRO 6000 Blackwell Workstation Edition"},
    {0x2bb2,"RTX PRO 6000D Blackwell Workstation Edition"},
    {0x2bb3,"RTX PRO 5000 Blackwell / RTX PRO 5000 72GB Blackwell"},
    {0x2bb4,"RTX PRO 6000 Blackwell Max-Q Workstation Edition"},
    {0x2bb5,"RTX PRO 6000 Blackwell Server Edition"},
    {0x2bb9,"RTX 6000D"},
    {0x2bbc,"RTX PRO 6000D Blackwell Max-Q Workstation Edition"},
    {0x2c02,"GeForce RTX 5080"},
    {0x2c05,"GeForce RTX 5070 Ti"},
    {0x2c18,"GeForce RTX 5090 Max-Q / Mobile"},
    {0x2c19,"GeForce RTX 5080 Max-Q / Mobile"},
    {0x2c2c,"GB6-256(N22W-ES-A1)"},
    {0x2c31,"RTX PRO 4500 Blackwell"},
    {0x2c33,"RTX PRO 4000 Blackwell SFF Edition"},
    {0x2c34,"RTX PRO 4000 Blackwell"},
    {0x2c38,"RTX PRO 5000 Blackwell Generation Laptop"},
    {0x2c39,"RTX PRO 4000 Blackwell Generation Laptop"},
    {0x2c3a,"RTX PRO 4500 Blackwell Server Edition"},
    {0x2c58,"GeForce RTX 5090 Max-Q / Mobile"},
    {0x2c59,"GeForce RTX 5080 Max-Q / Mobile"},
    {0x2c77,"RTX PRO 5000 Blackwell Embedded"},
    {0x2c79,"RTX PRO 4000 Blackwell Embedded"},
    {0x2d04,"GeForce RTX 5060 Ti"},
    {0x2d05,"GeForce RTX 5060"},
    {0x2d18,"GeForce RTX 5070 Max-Q / Mobile"},
    {0x2d19,"GeForce RTX 5060 Max-Q / Mobile"},
    {0x2d2c,"GB6-128 (N22Y-ES-A1)"},
    {0x2d30,"RTX PRO 2000 Blackwell"},
    {0x2d39,"RTX PRO 2000 Blackwell Generation Laptop"},
    {0x2d58,"GeForce RTX 5070 Max-Q / Mobile"},
    {0x2d59,"GeForce RTX 5060 Max-Q / Mobile"},
    {0x2d79,"RTX PRO 2000 Blackwell Embedded"},
    {0x2d83,"GeForce RTX 5050"},
    {0x2d98,"GeForce RTX 5050 Max-Q / Mobile"},
    {0x2db8,"RTX PRO 1000 Blackwell Generation Laptop"},
    {0x2db9,"RTX PRO 500 Blackwell Generation Laptop"},
    {0x2dd8,"GeForce RTX 5050 Max-Q / Mobile"},
    {0x2df9,"RTX PRO 500 Blackwell Embedded"},
    {0x2e03,"RTX Spark N1X (6144-core Blackwell RTX GPU)"},
    {0x2e06,"RTX Spark N1X (5120-core Blackwell RTX GPU)"},
    {0x2e12,"GB10"},
    {0x2e13,"RTX Spark N1X"},                  // pci.ids 2026.09.25
    {0x2c09,"GeForce RTX 5070"},
    // pci.ids 2026.10.14
    {0x27b6,"L2"}, {0x27b8,"L4"},             // two-character models the generator dropped
    {0x290a,"B200"},                           // B100 rows stay unnamed: upstream conflicts
    {0x3002,"GR100"}, {0x307e,"GR100"}, {0x307f,"GR100"},
    {0x3041,"VR NVL72 / NVL4"},                // pci.ids 2026.12.10
    {0x2682,"GeForce RTX 4090 Ti"},
    // pci.ids 2026.11.14 / driver 620.70.06
    {0x2bbd,"RTX PRO 5500 Blackwell Workstation Edition"},
    {0x2f02,"GeForce RTX 5070 SUPER"},
    {0x2687,"GeForce RTX 4080"},
    {0x2e02,"GB20B JMJWOA-Generic-GPU"},
    {0x3080,"GR102"}, {0x30ff,"GR102"},
    {0x3183,"GB110"}, {0x3184,"GB110"},
    {0x3400,"GB10B Tegra iGPU"},
    {0x2e2a,"GB20B JMJWOA-Generic-GPU"},
    {0x2f04,"GeForce RTX 5070"},
    {0x2f06,"GeForce RTX 5060"},
    {0x2f18,"GeForce RTX 5070 Ti Mobile"},
    {0x2f38,"RTX PRO 3000 Blackwell Generation Laptop"},
    {0x2f58,"GeForce RTX 5070 Ti Mobile"},
    {0x3000,"GR100 Reserved Dev ID A"},
    {0x3021,"GR100 PCIe Faber"},
    {0x3040,"GR100 Reserved Dev ID B"},
    {0x30c0,"GR102"},
    {0x3180,"GB110 Reserved Dev ID A"},
    {0x3182,"B300 SXM6 AC"},
    {0x31a1,"GB300 MaxQ"},
    {0x31c0,"GB110 Reserved Dev ID B"},
    {0x31c2,"GB300"},
    {0x31c3,"GB300"},       // keep: pci.ids says "GB300-252", which is only subsystem 23AB
    {0x31fe,"GB110"},
    {0x3200,"GB112"},
    {0x3224,"GB112"},
    {0x323e,"GB112"},
    {0x3340,"GB120"},
};

// "Intel Graphics" and friends carry no model information.
static bool is_generic_gpu_name(const string& n) {
    string l = n;
    for (auto& c : l) c = (char)tolower((unsigned char)c);
    return l.empty() || l == "graphics" || l == "intel graphics" ||
           l == "radeon graphics" || l == "device" || l == "vga compatible controller" ||
           l.find("integrated graphics control") != string::npos;
}

// Curated first, then generated.  That order is only safe because the curated
// table has been reduced to rows upstream does not carry at all, plus two
// friendlier names for GB10 and Thor - see the invariant on the curated table.
// The generated table no longer contains a single bare "Intel Graphics": a
// bracket alias naming no model is replaced by the codename in front of it, so
// a Panther Lake iGPU reads "Panther Lake Graphics" and a Wildcat Lake one
// reads "Wildcat Lake Graphics" instead of sharing one meaningless string.
static string gpu_name_from_tables(const string& v4, const string& d4) {
    if (v4.empty() || d4.empty()) return "";
    uint16_t id = (uint16_t)strtoul(d4.c_str(), nullptr, 16);
    const char* gen = nullptr;      // generated from upstream pci.ids
    const char* cur = nullptr;      // curated
    if (v4 == "8086") {
        gen = pci_table_lookup(INTEL_GPU_IDS, sizeof(INTEL_GPU_IDS)/sizeof(*INTEL_GPU_IDS), id);
        cur = pci_table_lookup(INTEL_GPU_NEW, sizeof(INTEL_GPU_NEW)/sizeof(*INTEL_GPU_NEW), id);
    } else if (v4 == "10de") {
        gen = pci_table_lookup(NVIDIA_GPU_IDS, sizeof(NVIDIA_GPU_IDS)/sizeof(*NVIDIA_GPU_IDS), id);
        cur = pci_table_lookup(NVIDIA_GPU_NEW, sizeof(NVIDIA_GPU_NEW)/sizeof(*NVIDIA_GPU_NEW), id);
    } else if (v4 == "1002") {
        gen = pci_table_lookup(AMD_GPU_IDS, sizeof(AMD_GPU_IDS)/sizeof(*AMD_GPU_IDS), id);
        cur = pci_table_lookup(AMD_GPU_NEW, sizeof(AMD_GPU_NEW)/sizeof(*AMD_GPU_NEW), id);
    }
    if (cur) return string(cur);
    if (gen) return string(gen);
    return string();
}

// Render nodes are readable by the "render" group; card nodes usually are not.
static string render_node_for_bus(const string& bus_id) {
    const string drm = "/sys/class/drm";
    if (bus_id.empty() || !dir_exists(drm)) return "";
    for (auto& n : list_dir(drm)) {
        if (n.rfind("renderD", 0) != 0) continue;
        if (read_link_base(drm + "/" + n + "/device") == bus_id) return "/dev/dri/" + n;
    }
    return "";
}

// Reads a soname symlink such as libze_loader.so.1 -> libze_loader.so.1.16.0
// and returns just the version tail ("1.16.0").
static string soname_version(const string& stem) {
    static const char* DIRS[] = {
        "/usr/lib/x86_64-linux-gnu", "/lib/x86_64-linux-gnu", "/usr/lib/aarch64-linux-gnu",
        "/usr/lib64", "/usr/lib", "/usr/local/lib", "/opt/intel/oneapi/lib"
    };
    const string link   = stem + ".so.1";
    const string prefix = stem + ".so.";
    string fallback;
    for (const char* d : DIRS) {
        string p = string(d) + "/" + link;
        string target = read_link_base(p);          // "" when p is absent or not a symlink
        if (target.rfind(prefix, 0) == 0) {
            string v = target.substr(prefix.size());
            if (v != "1") return v;                 // "1" alone carries no version
        }
        // Library present but unversioned (or a plain file): report presence only.
        if (fallback.empty() && (!target.empty() || file_exists(p))) fallback = "installed";
    }
    return fallback;
}

// --------------------------------------------------------- ROCm version -----
//
// The AMD counterpart to "CUDA :" and "Level Zero :".  It is deliberately a
// FILE READ, never a dlopen.
//
// The tempting route is hipRuntimeGetVersion() out of libamdhip64, but every
// HIP entry point begins with HIP_INIT, which runs hip::init() -> the full
// runtime bring-up: amd::Runtime::init(), amd::Device::getDevices() and a
// context per GPU.  That opens /dev/kfd and every render node, needs the render
// group, spawns worker threads and WAKES A SUSPENDED dGPU.  Merely asking a
// monitor for a version string must not do any of that.  (nvmlSystemGet-
// CudaDriverVersion, by contrast, touches no GPU at all - which is why the
// NVIDIA path may dlopen and this one may not.)
//
// Note also that the three AMD version numbers are NOT interchangeable: the
// ROCm release (6.4.1) is the one a user recognises; the HIP version (60441134)
// encodes major*10^7 + minor*10^5 + patch where the patch field is a build date
// stamp; and hipDriverGetVersion returns the same value as the runtime one.
// Only the ROCm release is worth printing.
static string rocm_version() {
    // 1. /opt/rocm/.info/version, written by the rocm-core package (component
    //    CORE_RUNTIME, so present on a runtime-only install, mode 0644).
    //    ROCm <= 6.4.4 writes "6.4.1-123"; 7.0.0+ dropped the -BUILD_ID suffix.
    //    BUILD_ID defaults to 9999 on unofficial builds, so the suffix is cut
    //    either way rather than displayed.
    auto read_info = [](const string& dir) -> string {
        string v;
        if (!rd_str(dir + "/.info/version", v)) return "";
        size_t dash = v.find('-');
        if (dash != string::npos) v = v.substr(0, dash);
        v = trim(v);
        // Accept only N.N[.N[.N]] - anything else is not a version.
        if (v.empty() || !isdigit((unsigned char)v[0])) return "";
        int dots = 0;
        for (char c : v) {
            if (c == '.') { dots++; continue; }
            if (!isdigit((unsigned char)c)) return "";
        }
        return (dots >= 1 && dots <= 3) ? v : string();
    };

    // Compare field by field as integers.  Lexicographically "6.10.0" sorts
    // below "6.9.0" and "10.0.0" below "7.2.0", so a string compare would pick
    // the older install the first time AMD ships a two-digit field - and the
    // ROCm major reached 10 in 2026.
    auto newer = [](const string& a, const string& b) {
        size_t i = 0, j = 0;
        while (i < a.size() || j < b.size()) {
            long x = 0, y = 0;
            while (i < a.size() && a[i] != '.') x = x * 10 + (a[i++] - '0');
            while (j < b.size() && b[j] != '.') y = y * 10 + (b[j++] - '0');
            if (x != y) return x > y;
            if (i < a.size()) i++;
            if (j < b.size()) j++;
        }
        return false;
    };
    // ROCm 10 packages rocm-core per release under <root>/core-X.Y/.info/version
    // (TheRock layout), with no top-level .info at all.
    auto read_root = [&](const string& root) -> string {
        string v = read_info(root);
        if (!v.empty()) return v;
        string best;
        if (dir_exists(root))
            for (auto& n : list_dir(root)) {
                if (n.rfind("core-", 0) != 0) continue;
                string cv = read_info(root + "/" + n);
                if (!cv.empty() && (best.empty() || newer(cv, best))) best = cv;
            }
        return best;
    };

    if (const char* env = getenv("ROCM_PATH")) {
        string v = read_root(env);
        if (!v.empty()) return v;
    }
    {
        string v = read_root("/opt/rocm");
        if (!v.empty()) return v;
    }
    // 2. A versioned install whose /opt/rocm alternatives symlink was never
    //    made.  Highest version wins.
    if (dir_exists("/opt")) {
        string best;
        for (auto& n : list_dir("/opt")) {
            if (n.rfind("rocm-", 0) != 0) continue;
            string v = read_root("/opt/" + n);
            if (!v.empty() && (best.empty() || newer(v, best))) best = v;
        }
        if (!best.empty()) return best;
    }
    // 3. Distro-native ROCm (Debian/Ubuntu package it into /usr/lib and ship no
    //    .info directory at all).  librocm-core's third soname field is
    //    ROCM_LIBPATCH_VERSION = major*10000 + minor*100 + patch, so
    //    librocm-core.so.1.0.70204 is ROCm 7.2.4.
    {
        // No /lib/<triplet>: it is a symlink to the /usr entry on every
        // merged-usr distro, and scanning a 1700-entry directory twice to throw
        // both copies away is pure waste.
        static const char* DIRS[] = { "/usr/lib/x86_64-linux-gnu", "/usr/lib/aarch64-linux-gnu",
                                      "/usr/lib64", "/usr/lib", "/opt/rocm/lib" };
        const string pfx = "librocm-core.so.1.0.";
        long bestCode = 0;
        for (const char* d : DIRS) {
            if (!dir_exists(d)) continue;
            for (auto& n : list_dir(d)) {
                if (n.rfind(pfx, 0) != 0) continue;
                const string digits = n.substr(pfx.size());
                if (digits.empty() || digits.size() > 6) continue;
                bool numeric = true;
                for (char c : digits) if (!isdigit((unsigned char)c)) numeric = false;
                if (!numeric) continue;
                long code = atol(digits.c_str());
                long maj = code / 10000;
                if (maj < 1 || maj > 99) continue;
                if (code > bestCode) bestCode = code;   // newest, not first-sorted
            }
        }
        if (bestCode > 0)
            return sfmt("%ld.%ld.%ld", bestCode / 10000, (bestCode / 100) % 100, bestCode % 100);
    }
    // 4. Ubuntu 26.04 packages ROCm 7.1 in universe, but nothing - not even
    //    `apt install rocm` - pulls in librocm-core1, so steps 1-3 find
    //    nothing on a typical install.  The HIP runtime's soname is
    //    libamdhip64.so.<major>.<minor>.<build>: the first two fields are the
    //    ROCm release, and only those two are reported.
    {
        static const char* DIRS[] = { "/usr/lib/x86_64-linux-gnu", "/usr/lib/aarch64-linux-gnu",
                                      "/usr/lib64", "/usr/lib", "/opt/rocm/lib" };
        int bm = 0, bn = 0;
        for (const char* d : DIRS) {
            if (!dir_exists(d)) continue;
            for (auto& n : list_dir(d)) {
                if (n.rfind("libamdhip64.so.", 0) != 0) continue;
                int a = 0, b = 0, c = 0;
                if (sscanf(n.c_str() + 15, "%d.%d.%d", &a, &b, &c) != 3) continue;
                if (a < 5 || a > 99 || b > 99) continue;      // ROCm 5.x and later
                if (a > bm || (a == bm && b > bn)) { bm = a; bn = b; }
            }
        }
        if (bm > 0) return sfmt("%d.%d", bm, bn);
    }
    return "";      // no ROCm installed - the normal case on a consumer Ryzen
}

// GuC / HuC firmware version out of debugfs.  i915 and xe use different wording:
//   i915: "\tversion: found 70.29.2"     or "\tversion: wanted 70.29.2, found 70.29.2"
//   xe  : "\tfound release version 70.29.2"
static string parse_uc_fw_version(const string& path) {
    ifstream f(path);
    if (!f) return "";
    string line;
    while (getline(f, line)) {
        size_t p = line.find("found release version ");
        if (p != string::npos) return trim(line.substr(p + 22));
        if (line.find("version:") != string::npos) {
            size_t q = line.rfind("found ");
            if (q != string::npos) {
                string v = trim(line.substr(q + 6));
                size_t comma = v.find(',');
                if (comma != string::npos) v = trim(v.substr(0, comma));
                if (!v.empty()) return v;
            }
        }
    }
    return "";
}

// debugfs is root-only on Ubuntu, so every caller treats this as best effort.
static string debugfs_dri_dir(const string& bus_id) {
    const string base = "/sys/kernel/debug/dri";
    if (!dir_exists(base)) return "";
    if (!bus_id.empty() && dir_exists(base + "/" + bus_id)) return base + "/" + bus_id;
    // Older kernels name the directories by minor index.  Only fall back to one
    // when there is exactly one candidate, otherwise a second GPU would be
    // handed the first GPU's firmware versions.
    string only;
    int found = 0;
    for (int i = 0; i < 8; i++) {
        string p = base + "/" + to_string(i);
        if (dir_exists(p)) { found++; if (only.empty()) only = p; }
    }
    return (found == 1) ? only : string();
}

static string read_os_pretty_name() {
    ifstream f("/etc/os-release");
    string line;
    while (getline(f, line)) {
        if (line.rfind("PRETTY_NAME=", 0) != 0) continue;
        string v = line.substr(12);
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
        return trim(v);
    }
    return "";
}

// ------------------------------------------------- hybrid core topology -----
// Intel hybrid parts (Alder Lake and newer) expose their core classes through
// the perf hybrid PMU:
//     /sys/devices/cpu_core/cpus   -> Performance cores
//     /sys/devices/cpu_atom/cpus   -> Efficient cores
// Newer kernels additionally expose /sys/devices/system/cpu/types/<name>/cpumap.
// Both list CPUs as a range list, e.g. "0-7" or "0-3,8-11".
static void parse_cpu_list(const string& list, vector<int>& out) {
    size_t i = 0;
    while (i < list.size()) {
        size_t comma = list.find(',', i);
        string tok = trim(list.substr(i, comma == string::npos ? string::npos : comma - i));
        if (!tok.empty()) {
            size_t dash = tok.find('-');
            if (dash == string::npos) out.push_back(atoi(tok.c_str()));
            else {
                int a = atoi(tok.substr(0, dash).c_str());
                int b = atoi(tok.substr(dash + 1).c_str());
                for (int v = a; v <= b && v - a < 4096; v++) out.push_back(v);
            }
        }
        if (comma == string::npos) break;
        i = comma + 1;
    }
}

// A core with no level-3 cache is off the LLC ring - that is exactly how the
// Low-Power Efficient island is wired on Meteor Lake / Lunar Lake / Arrow Lake.
static bool cpu_has_l3(int cpu) {
    string base = "/sys/devices/system/cpu/cpu" + to_string(cpu) + "/cache";
    if (!dir_exists(base)) return true;          // unknown: assume it does
    for (auto& n : list_dir(base)) {
        if (n.rfind("index", 0) != 0) continue;
        long long lvl;
        if (rd_ll(base + "/" + n + "/level", lvl) && lvl == 3) return true;
    }
    return false;
}

// Returns a per-CPU class string ("P", "E", "LP-E") or an empty vector when the
// CPU is not hybrid / the kernel does not report core types.
//
// Three perf PMU groups can exist, not two:
//   cpu_core      P-cores
//   cpu_atom      E-cores (and, on most parts, the LP-E island as well)
//   cpu_lowpower  LP-E cores of a DIFFERENT microarchitecture than the E-cores
//                 (kernel 6.13+; Arrow Lake-H, whose Crestmont LP-E island sits
//                 beside Skymont E-cores).  Reading only core/atom used to drop
//                 those four cores out of every class.
// The groups only exist when perf knows the model (Panther Lake 6.15+, Wildcat
// Lake 6.18+, Nova Lake 7.0+); detect_core_types_intel_cpuid() covers the rest.
static void split_atom_by_l3(const vector<int>& pcores, const vector<int>& ecores,
                             int ncpu, vector<string>& types) {
    // A core with no L3 is off the LLC ring: that is how the Low-Power E island
    // is wired on Meteor Lake, Lunar Lake and Panther Lake.  Only trust the
    // signal when the P-cores DO report an L3 - a kernel that publishes no
    // cache topology at all must not turn every E-core into an LP-E core.
    bool pHasL3 = false;
    for (int c : pcores) if (c >= 0 && c < ncpu && cpu_has_l3(c)) { pHasL3 = true; break; }
    for (int c : ecores) {
        if (c < 0 || c >= ncpu) continue;
        types[(size_t)c] = (pHasL3 && !cpu_has_l3(c)) ? "LP-E" : "E";
    }
}

static vector<string> detect_core_types_linux(int ncpu) {
    vector<string> types((size_t)ncpu);
    vector<int> pcores, ecores, lpcores;
    string s;

    if (rd_str("/sys/devices/cpu_core/cpus", s))     parse_cpu_list(s, pcores);
    if (rd_str("/sys/devices/cpu_atom/cpus", s))     parse_cpu_list(s, ecores);
    if (rd_str("/sys/devices/cpu_lowpower/cpus", s)) parse_cpu_list(s, lpcores);

    if (pcores.empty() && ecores.empty() && lpcores.empty()) {
        const string tdir = "/sys/devices/system/cpu/types";
        if (dir_exists(tdir)) {
            for (auto& n : list_dir(tdir)) {
                string map;
                if (!rd_str(tdir + "/" + n + "/cpumap", map)) continue;
                string low = n;
                for (auto& c : low) c = (char)tolower((unsigned char)c);
                if      (low.find("core") != string::npos) parse_cpu_list(map, pcores);
                else if (low.find("atom") != string::npos) parse_cpu_list(map, ecores);
            }
        }
    }
    if (pcores.empty() || (ecores.empty() && lpcores.empty())) return {};   // not hybrid

    for (int c : pcores) if (c >= 0 && c < ncpu) types[(size_t)c] = "P";
    split_atom_by_l3(pcores, ecores, ncpu, types);
    for (int c : lpcores) if (c >= 0 && c < ncpu) types[(size_t)c] = "LP-E";
    return types;
}

// Fallback for a hybrid Intel part the running kernel's perf does not know yet
// (Panther Lake before 6.15, Wildcat Lake before 6.18, Nova Lake before 7.0):
// CPUID leaf 0x1A, read on each CPU, gives the core type in EAX[31:24] -
// 0x40 Core, 0x20 Atom.  Same pinned-CPUID approach as the AMD path.
#if !XPU_X86
static vector<string> detect_core_types_intel_cpuid(int) { return {}; }
#else
static vector<string> detect_core_types_intel_cpuid(int ncpu) {
    if (cpu_is_amd() || ncpu <= 0) return {};
    uint32_t r[4];
    if (!cpuid_at(0, 0, r) || r[0] < 0x1A) return {};
    if (!cpuid_at(7, 0, r) || !(r[3] & (1u << 15))) return {};   // CPUID.7.EDX[15] = hybrid
    vector<int> pcores, ecores;
    for (int i = 0; i < ncpu; i++) {
        uint32_t t = 0;
        bool pinned = with_cpu_pinned(i, [&]() {
            uint32_t q[4];
            if (cpuid_at(0x1A, 0, q)) t = q[0] >> 24;
        });
        // All or nothing: a cpuset that forbids some CPUs would otherwise leave
        // them unclassified beside classified ones, skewing every class average.
        if (!pinned) return {};
        if (t == 0x40) pcores.push_back(i);
        else if (t == 0x20) ecores.push_back(i);
        else return {};
    }
    if (pcores.empty() || ecores.empty()) return {};
    vector<string> types((size_t)ncpu);
    for (int c : pcores) types[(size_t)c] = "P";
    split_atom_by_l3(pcores, ecores, ncpu, types);
    return types;
}
#endif

// ------------------------------------------------- RAPL via the perf PMU ----
// /sys/class/powercap/.../energy_uj is 0400 root-only, but the very same
// counters are also exposed as perf events on the "power" PMU, which only
// needs perf_event_paranoid <= 0 or CAP_PERFMON.  That gives unprivileged
// watts on machines where the sysfs path is closed.
//   power/energy-pkg/   package (CPU)
//   power/energy-gpu/   PP1 = the integrated GPU
//   power/energy-psys/  whole-SoC platform budget
struct RaplPerfEvent {
    // One counter per package.  The power PMU publishes a cpumask with one CPU
    // per die/package; opening only CPU 0 measured socket 0, so a two-socket
    // EPYC or Xeon read HALF its real power - and that figure then blocked the
    // correct all-socket HSMP reading.  All or nothing: if any package cannot
    // be opened, the event is not used.
    vector<int>      fds;
    vector<uint64_t> prev;
    double   scale   = 0.0;     // joules per raw count
    int64_t  prev_ns = 0;
    bool     primed  = false;
    Opt      watts;

    bool open_event(const char* name) {
        long long type = 0;
        const string pmu = "/sys/bus/event_source/devices/power";
        if (!rd_ll(pmu + "/type", type)) return false;
        string base = pmu + "/events/" + name;
        string cfg;
        if (!rd_str(base, cfg)) return false;            // event absent on this CPU
        size_t eq = cfg.find("event=");
        if (eq == string::npos) return false;
        uint64_t config = strtoull(cfg.c_str() + eq + 6, nullptr, 0);
        string sc;
        if (rd_str(base + ".scale", sc)) scale = atof(sc.c_str());
        if (scale <= 0) return false;

        vector<int> cpus;
        string mask;
        if (rd_str(pmu + "/cpumask", mask)) parse_cpu_list(mask, cpus);
        if (cpus.empty()) cpus.push_back(0);
        // Kernels 7.0 to 7.4-rc2 (commit 525e0064f3d8, reverted by a74c332aaf46,
        // Cc stable) made the powercap-registered power PMU - Panther Lake,
        // Wildcat Lake and every TPMI Xeon - list EVERY CPU of the package in
        // cpumask.  Summing one counter per listed CPU then read N times the
        // real package power (~16x on a PTL laptop, ~72x on Diamond Rapids).
        // Keep exactly one CPU per (package, die); if the topology cannot be
        // read, the counter is not used at all.
        {
            set<pair<long long, long long>> seen;
            vector<int> one;
            for (int cpu : cpus) {
                string t = "/sys/devices/system/cpu/cpu" + to_string(cpu) + "/topology/";
                long long pkg = -1, die = 0;
                if (!rd_ll(t + "physical_package_id", pkg)) {
                    if (cpus.size() == 1) { one.push_back(cpu); break; }   // nothing to dedupe
                    return false;
                }
                rd_ll(t + "die_id", die);
                if (seen.insert({pkg, die}).second) one.push_back(cpu);
            }
            cpus.swap(one);
        }
        for (int cpu : cpus) {
            struct perf_event_attr attr;
            memset(&attr, 0, sizeof(attr));
            attr.type   = (uint32_t)type;
            attr.size   = sizeof(attr);
            attr.config = config;
            // RAPL events are system-wide only: pid = -1, one CPU per package.
            int fd = (int)syscall(__NR_perf_event_open, &attr, -1, cpu, -1, 0);
            if (fd < 0) { close_all(); return false; }
            fds.push_back(fd);
        }
        prev.assign(fds.size(), 0);
        return true;
    }
    RaplPerfEvent() = default;
    RaplPerfEvent(const RaplPerfEvent&) = delete;             // owns fds
    RaplPerfEvent& operator=(const RaplPerfEvent&) = delete;
    void close_all() { for (int fd : fds) close(fd); fds.clear(); }
    void sample() {
        if (fds.empty()) return;
        vector<uint64_t> cur(fds.size(), 0);
        for (size_t i = 0; i < fds.size(); i++)
            if (read(fds[i], &cur[i], sizeof(uint64_t)) != (ssize_t)sizeof(uint64_t)) return;
        int64_t t = now_ns_mono();
        if (primed && t > prev_ns) {
            double dj = 0;
            for (size_t i = 0; i < fds.size(); i++) dj += (double)(cur[i] - prev[i]) * scale;
            double dt = (t - prev_ns) / 1e9;
            if (dt > 0 && dj >= 0) watts.set(dj / dt);
        }
        prev = cur; prev_ns = t; primed = true;
    }
    ~RaplPerfEvent() { close_all(); }
};

// ------------------------------------------- per-engine GPU busy (perf) -----
// i915 and xe each register a perf PMU with per-engine counters - the same
// source intel_gpu_top / gputop use, and far more informative than aggregate
// RC6/gtidle residency.  The two drivers count differently:
//   i915  "rcs0-busy" etc., .unit "ns"      busy = d(busy ns) / d(wall ns)
//   xe    "engine-active-ticks" and "engine-total-ticks", NO .unit file, one
//         event per engine selected by config fields (gt, engine_class,
//         engine_instance - bit positions published under format/)
//                                            busy = d(active) / d(total)
// xe has never had a "-busy" event, so on Battlemage and Panther Lake the old
// ns-only rule silently dropped every engine.  An i915 event whose unit is not
// ns is still skipped rather than misread.
struct EnginePmu {
    string   label;                 // "rcs0", "vcs0", ...
    int      gt       = -1;         // xe: owning GT id; -1 for i915
    int      fd       = -1;         // i915: busy ns     xe: active ticks
    int      fd_total = -1;         // xe only: total ticks
    uint64_t prev = 0, prev_total = 0;
    int64_t  prev_ns = 0;
    bool     primed  = false;
    Opt      busy_pct;

    void sample() {
        if (fd < 0) return;
        uint64_t v = 0, tot = 0;
        if (read(fd, &v, sizeof(v)) != (ssize_t)sizeof(v)) return;
        if (fd_total >= 0 && read(fd_total, &tot, sizeof(tot)) != (ssize_t)sizeof(tot)) return;
        int64_t t = now_ns_mono();
        if (primed && t > prev_ns) {
            double p = -1;
            if (fd_total >= 0) {
                // Total ticks advance with wall time (GuC quanta); a total that
                // did not move means GuC activity data is not initialised - no
                // data, so no value.
                double da = (double)(v - prev), dt = (double)(tot - prev_total);
                if (dt > 0) p = 100.0 * da / dt;
            } else {
                double dwall = (double)(t - prev_ns);
                if (dwall > 0) p = 100.0 * (double)(v - prev) / dwall;   // ns busy
            }
            // A few percent over 100 is sampling jitter; far over is a glitch.
            if (p >= 0 && p <= 105) busy_pct.set(p > 100 ? 100 : p);
        }
        prev = v; prev_total = tot; prev_ns = t; primed = true;
    }
};

// "config:12-19" -> shift 12, width 8.  Returns false for anything else.
static bool pmu_format_field(const string& pmuDir, const char* name, int& shift, int& width) {
    string f;
    if (!rd_str(pmuDir + "/format/" + name, f) || f.rfind("config:", 0) != 0) return false;
    int a = -1, b = -1;
    if (sscanf(f.c_str() + 7, "%d-%d", &a, &b) < 1 || a < 0 || a > 63) return false;
    if (b < a) b = a;
    if (b > 63) return false;
    shift = a; width = b - a + 1;
    return true;
}

static uint64_t pmu_event_code(const string& cfg) {
    size_t eq = cfg.find("event=");
    if (eq == string::npos) eq = cfg.find("config=");
    if (eq == string::npos) return UINT64_MAX;
    eq = cfg.find('=', eq);
    return strtoull(cfg.c_str() + eq + 1, nullptr, 0);
}

static int perf_open_raw(uint32_t type, uint64_t config) {
    struct perf_event_attr attr;
    memset(&attr, 0, sizeof(attr));
    attr.type   = type;
    attr.size   = sizeof(attr);
    attr.config = config;
    return (int)syscall(__NR_perf_event_open, &attr, -1, 0, -1, 0);
}

// xe: probe every (gt, class, instance).  xe_pmu's event_init rejects an
// engine that does not exist (event_to_hwe -> -ENOENT), so the probe itself is
// the engine list and no DRM query is needed.  Classes are
// DRM_XE_ENGINE_CLASS_* from xe_drm.h.
// Side effect, and it matters: xe_pmu_event_init() takes a runtime-PM
// reference AND GT forcewake for every engine event, held until the event is
// closed.  While these are open the GT cannot enter C6, so gtidle residency
// stops advancing and "100 - idle" would read ~100% busy on an idle GPU.
// The GT figures are therefore derived from these engine counters instead
// whenever they are open (see linux_sample), and the row says so.
static void discover_xe_engines(const string& pmuDir, uint32_t type, vector<EnginePmu>& out) {
    string ca, ct;
    if (!rd_str(pmuDir + "/events/engine-active-ticks", ca) ||
        !rd_str(pmuDir + "/events/engine-total-ticks",  ct)) return;
    uint64_t evA = pmu_event_code(ca), evT = pmu_event_code(ct);
    if (evA == UINT64_MAX || evT == UINT64_MAX) return;
    int evS = 0, evW = 12, gS = 60, gW = 4, cS = 20, cW = 8, iS = 12, iW = 8;
    pmu_format_field(pmuDir, "event", evS, evW);
    bool haveGt = pmu_format_field(pmuDir, "gt", gS, gW);
    if (!pmu_format_field(pmuDir, "engine_class", cS, cW) ||
        !pmu_format_field(pmuDir, "engine_instance", iS, iW)) return;
    static const char* CLS[] = { "rcs", "bcs", "vcs", "vecs", "ccs" };
    set<string> used;
    for (uint64_t gt = 0; gt < (haveGt ? 4u : 1u); gt++)
        for (uint64_t cls = 0; cls < 5; cls++)
            for (uint64_t inst = 0; inst < 8; inst++) {
                uint64_t base = (gt << gS) | (cls << cS) | (inst << iS);
                int fa = perf_open_raw(type, base | (evA << evS));
                if (fa < 0) {
                    if (errno == EACCES || errno == EPERM) return;   // paranoid: give up quietly
                    continue;       // fused-off instances leave gaps (vcs0, vcs2)
                }
                int ft = perf_open_raw(type, base | (evT << evS));
                if (ft < 0) { close(fa); continue; }
                EnginePmu e;
                e.label = sfmt("%s%d", CLS[cls], (int)inst);
                if (!used.insert(e.label).second) e.label += sfmt("/gt%d", (int)gt);
                e.fd = fa; e.fd_total = ft; e.gt = (int)gt;
                out.push_back(e);
            }
}

// Finds the perf PMU belonging to one card: "i915_0000_03_00.0" /
// "xe_0000_03_00.0" on multi-GPU kernels, or a bare "i915" on older ones.
static string find_gpu_pmu_dir(const string& driver, const string& bus_id) {
    const string base = "/sys/bus/event_source/devices";
    if (!dir_exists(base) || driver.empty()) return "";
    // i915_pmu.c / xe_pmu.c build the name as "<driver>_<dev_name>" and then
    // strreplace(':', '_') only - the dot before the PCI function is KEPT, so
    // the real name is "i915_0000_00_02.0".  Try that first, then the
    // fully-substituted spelling, then the legacy bare "i915".
    string colons = bus_id, both = bus_id;
    for (auto& c : colons) if (c == ':') c = '_';
    for (auto& c : both)   if (c == ':' || c == '.') c = '_';
    for (const string& cand : { driver + "_" + colons, driver + "_" + both, driver })
        if (dir_exists(base + "/" + cand)) return base + "/" + cand;
    return "";
}

static void discover_engine_pmus(const string& pmuDir, vector<EnginePmu>& out) {
    if (pmuDir.empty()) return;
    long long type = 0;
    if (!rd_ll(pmuDir + "/type", type)) return;
    string edir = pmuDir + "/events";
    if (!dir_exists(edir)) return;

    if (file_exists(edir + "/engine-active-ticks")) {     // xe
        if (g_xe_engines) discover_xe_engines(pmuDir, (uint32_t)type, out);
        return;
    }
    for (auto& name : list_dir(edir)) {
        if (name.find('.') != string::npos) continue;        // ".unit" / ".scale"
        if (name.find("busy") == string::npos) continue;     // engine busy only
        string unit;
        // Only a nanosecond counter can become a percentage of wall time.
        if (!rd_str(edir + "/" + name + ".unit", unit) || unit != "ns") continue;
        string cfg;
        if (!rd_str(edir + "/" + name, cfg)) continue;
        size_t eq = cfg.find("event=");
        if (eq == string::npos) eq = cfg.find("config=");
        if (eq == string::npos) continue;
        eq = cfg.find('=', eq);
        uint64_t config = strtoull(cfg.c_str() + eq + 1, nullptr, 0);

        struct perf_event_attr attr;
        memset(&attr, 0, sizeof(attr));
        attr.type   = (uint32_t)type;
        attr.size   = sizeof(attr);
        attr.config = config;
        int fd = (int)syscall(__NR_perf_event_open, &attr, -1, 0, -1, 0);
        if (fd < 0) continue;                                 // perf_event_paranoid > 0
        EnginePmu e;
        e.label = name;
        size_t d = e.label.rfind("-busy");
        if (d != string::npos) e.label.erase(d);
        e.fd = fd;
        out.push_back(e);
    }
}

// ---------------------------------------------------------------- RAPL ------
struct RaplDomain {
    string   name;            // package-0, core, uncore, dram, psys ...
    string   path;
    long long max_range_uj = 0;
    long long prev_uj      = -1;
    int64_t   prev_t_ns    = 0;
    bool      readable     = false;   // energy_uj is readable by this process
    Opt       watts;
    Opt       limit_w;
};

// g_rapl_blocked: RAPL domains exist but energy_uj cannot be read.  Since
// CVE-2020-8694 the counter is mode 0400 root-only on Ubuntu, which is the
// single most common reason the power column is empty.
static bool g_rapl_present = false;
static bool g_rapl_blocked = false;

static void discover_rapl(vector<RaplDomain>& out) {
    const string base = "/sys/class/powercap";
    if (!dir_exists(base)) return;
    // Both the MSR and the MMIO backend publish a "package-0" domain.  Summing
    // both would double-count package power, so the first spelling of a given
    // domain name wins and list_dir() sorts "intel-rapl:" before
    // "intel-rapl-mmio:" only by luck - order the preference explicitly.
    vector<string> entries;
    for (auto& n : list_dir(base)) {
        if (n.rfind("intel-rapl", 0) != 0) continue;
        if (n.rfind("intel-rapl-mmio", 0) == 0) continue;   // second pass
        entries.push_back(n);
    }
    for (auto& n : list_dir(base))
        if (n.rfind("intel-rapl-mmio", 0) == 0) entries.push_back(n);

    set<string> seen;
    for (auto& n : entries) {
        string p = base + "/" + n;
        string nm;
        if (!rd_str(p + "/name", nm) || nm.empty()) continue;   // not a domain
        if (!seen.insert(nm).second) continue;                  // already have it
        g_rapl_present = true;

        RaplDomain d;
        d.name = nm;
        d.path = p;
        long long r;
        if (rd_ll(p + "/max_energy_range_uj", r)) d.max_range_uj = r;
        // The power limit is world-readable even when energy_uj is not, so it
        // is worth keeping the domain either way.
        long long lim;
        if (rd_ll(p + "/constraint_0_power_limit_uw", lim) && lim > 0)
            d.limit_w.set(lim / 1e6);
        long long probe;
        d.readable = rd_ll(p + "/energy_uj", probe);
        if (!d.readable) g_rapl_blocked = true;
        out.push_back(d);
    }
}

static void rapl_sample(vector<RaplDomain>& doms) {
    int64_t t = now_ns_mono();
    for (auto& d : doms) {
        if (!d.readable) continue;
        long long uj;
        if (!rd_ll(d.path + "/energy_uj", uj)) continue;
        if (d.prev_uj >= 0) {
            long long duj = uj - d.prev_uj;
            if (duj < 0 && d.max_range_uj > 0) duj += d.max_range_uj;  // counter wrap
            double dt = (t - d.prev_t_ns) / 1e9;
            if (dt > 0 && duj >= 0) d.watts.set((duj / 1e6) / dt);
        }
        d.prev_uj   = uj;
        d.prev_t_ns = t;
    }
}

// ------------------------------------------------ AMD APU gpu_metrics v3.0 --
// /sys/class/drm/cardN/device/gpu_metrics is a world-readable binary snapshot
// of the SMU metrics table.  Format 3.0 is the APU layout used by Strix Point,
// Krackan Point and Strix Halo (SMU 14.0.x) and later SMU 15 parts, and it is
// the only unprivileged place that carries:
//   - the GFX-only power (hwmon power1 on an APU is the whole SOCKET),
//   - per-column NPU (IPU) activity and NPU power - read here, the NPU is not
//     woken, unlike the amdxdna sensor ioctl,
//   - per-core CPU temperatures (upstream k10temp binds Strix Halo only from
//     6.18; Ubuntu backported it, so this is the fallback, not the rule).
// Layout: include/kgd_pp_interface.h, struct gpu_metrics_v3_0, 264 bytes.  The
// driver pre-fills the table with 0xFF, so an all-ones field is "not reported".
// Units per smu14_driver_if_v14_0_0.h: temperatures centi-C, power mW,
// activity % [0-100], clocks MHz.
struct ApuMetrics {
    bool ok = false;
    int  fmt = 0;                 // 3 (gpu_metrics 3.0) or 2 (2.1)
    Opt  core_temp_max_c;
    Opt  gfx_w, ipu_w;
    Opt  npu_util_pct, ipu_clk_mhz;
    Opt  apu_w;                   // 3.0: whole APU package (cores + GPU + NPU + SoC), mW u32
    Opt  cores_w;                 // sum of per-core power (firmware estimate)
    bool socket_u16 = false;      // 2.1: socket power is a u16 mW field - wraps at 65.5 W
};



static ApuMetrics read_apu_metrics(const string& path) {
    ApuMetrics m;
    if (path.empty()) return m;
    ifstream f(xr(path), std::ios::binary);
    if (!f) return m;
    vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (b.size() < 4) return m;
    uint16_t size = (uint16_t)(b[0] | (b[1] << 8));
    auto u16 = [&](size_t o) { return (uint32_t)(b[o] | (b[o + 1] << 8)); };
    // ---- gpu_metrics 2.1 (120 bytes): Phoenix / Hawk Point (SMU 13.0.4),
    // Rembrandt (yellow_carp) and Raphael / Granite Ridge iGPU (13.0.5).
    // Read here: per-core temperatures (centi-C, offset 8, 8 slots) and
    // per-core power (u16 mW, offset 48, 8 slots).  NOT read: offset 46 is
    // named average_gfx_power but carries VDDCR_VDD (a rail shared with the
    // CPU), offset 42 is never filled, and 13.0.5 fills no core fields at all
    // (they stay 0xFFFF and drop out by themselves).
    if (b[2] == 2 && b[3] == 1) {
        if (b.size() < 120 || size < 120) return m;
        m.fmt = 2;
        m.socket_u16 = true;
        for (int i = 0; i < 8; i++) {
            uint32_t v = u16(8 + 2 * (size_t)i);
            if (v == 0xFFFF || v == 0) continue;
            double c = v / 100.0;
            if (c > 0 && c < 150 && (!m.core_temp_max_c.has || c > m.core_temp_max_c.v)) m.core_temp_max_c.set(c);
        }
        double sum = 0; int n = 0;
        for (int i = 0; i < 8; i++) {
            uint32_t v = u16(48 + 2 * (size_t)i);
            if (v == 0xFFFF) continue;
            sum += v / 1000.0; n++;
        }
        if (n) m.cores_w.set(sum);
        m.ok = true;
        return m;
    }
    if (b.size() < 264) return m;
    if (b[2] != 3 || b[3] != 0 || size < 264) return m;       // format 3, content 0 only
    m.fmt = 3;
    auto u32 = [&](size_t o) { return (uint32_t)b[o] | ((uint32_t)b[o + 1] << 8) |
                                      ((uint32_t)b[o + 2] << 16) | ((uint32_t)b[o + 3] << 24); };
    auto temp = [&](size_t o, Opt& out) {                     // centi-C
        uint32_t v = u16(o);
        if (v == 0xFFFF || v == 0) return;
        double c = v / 100.0;                                   // centi-C
        if (c > 0 && c < 150) out.set(c);
    };
    auto watts32 = [&](size_t o, Opt& out) {
        uint32_t v = u32(o);
        if (v == 0xFFFFFFFFu) return;
        double w = v / 1000.0;                                  // mW
        if (w >= 0 && w < 1000) out.set(w);
    };
    for (int i = 0; i < 16; i++) {
        Opt t; temp(8 + 2 * (size_t)i, t);
        if (t.has && (!m.core_temp_max_c.has || t.v > m.core_temp_max_c.v)) m.core_temp_max_c = t;
    }
    // NPU: mean of the per-column busy figures (offset 46, 8 columns).
    // IpuBusy is 0-100 per the PMFW header and the AMD PMF driver's npu_busy.
    // It is NOT rescaled by analogy with the GFX field (which older PMFW sent
    // x100): that guess turned 25 % into 0.2 %.  A column above 100 makes the
    // sample N/A instead.
    {
        double sum = 0; int n = 0; bool bad = false;
        for (int i = 0; i < 8; i++) {
            uint32_t v = u16(46 + 2 * (size_t)i);
            if (v == 0xFFFF) continue;
            if (v > 100) { bad = true; break; }
            sum += v; n++;
        }
        if (n && !bad) m.npu_util_pct.set(sum / n);
    }
    { uint32_t v = u16(116); if (v != 0xFFFF) m.ipu_w.set(v / 1000.0); }
    watts32(124, m.gfx_w);
    // average_apu_power (u32 mW, offset 120): the APU package - cores, GFX,
    // NPU and SoC - without a SmartShift dGPU, which socket power (112)
    // includes.  The honest counterpart of Intel's RAPL package domain, and
    // readable without root.  average_all_core_power (u32 mW, 132) is the
    // cores-only firmware estimate.  Psys (168) is NOT used: it is a u16 in
    // mW and cannot represent more than 65.5 W.
    watts32(120, m.apu_w);
    watts32(132, m.cores_w);
    // Time-filtered TARGET NPU clock: non-zero even while the NPU is gated,
    // so the caller shows it only when the NPU is actually doing work.
    { uint32_t v = u16(180); if (v != 0xFFFF && v > 0 && v < 10000) m.ipu_clk_mhz.set(v); }
    m.ok = true;
    return m;
}

// ---------------------------------------------------------------- GPU -------
struct GtNode {
    string    label;             // tile0/gt0  |  i915  |  gt1
    string    residency_path;    // cumulative idle ms
    string    freq_act_path;     // frequency actually clocked (0 while parked in RC6)
    string    freq_cur_path;     // GuC-requested frequency: NOT displayed (not a measurement)
    string    freq_max_path;
    long long prev_res_ms = -1;
    int64_t   prev_t_ns   = 0;
};

struct GpuCard {
    bool            is_amd = false;      // amdgpu: a completely different sysfs surface
    string          busy_path;           // amdgpu gpu_busy_percent
    string          mem_busy_path;       // amdgpu mem_busy_percent
    string          gtt_total_path, gtt_used_path;
    Opt             sclk_max_mhz;        // parsed once from pp_dpm_sclk
    string          pcie_bw_path;        // amdgpu pcie_bw
    string          metrics_path;        // amdgpu gpu_metrics (binary SMU table)
    vector<EnginePmu> engines;           // i915 / xe per-engine busy
    string          card;          // card0
    string          dev_path;      // /sys/class/drm/card0/device
    string          driver;        // xe | i915 | <other>
    string          name;
    string          bus_id;
    string          hwmon;
    string          vram_total_path, vram_used_path;
    vector<GtNode>  gts;
    string          energy_path;           // hwmon energy1_input (card) or energy2_input (pkg)
    long long       prev_energy_uj = -1;   // hwmon energy fallback
    int64_t         prev_energy_t  = 0;
    string          render_node;           // /dev/dri/renderD*
    bool            discrete = false;
    string          driver_ver;            // "xe 1.1.0"
    string          driver_desc;           // "Intel Xe2 Graphics"
    string          firmware_ver;          // "GuC 70.29.2  HuC 8.5.4"
    bool            identity_only = false; // listed, but this backend has no sensors for it
    bool            ident_pending = false; // card was asleep at start: identify when awake
    long long       prev_susp_ms  = -1;    // power/runtime_suspended_time at last sample
};

// device/power/runtime_status is a PM-core attribute: reading it never wakes
// the device.  Almost everything else does - opening an amdgpu render node
// always, every amdgpu sysfs read up to 6.12, every xe ioctl and gtidle read -
// so a monitor that polls a sleeping hybrid-laptop dGPU keeps it awake and then
// reports it as awake.  A suspended card is shown as such and left alone.
static bool runtime_suspended(const string& dev_path) {
    string st;
    return rd_str(dev_path + "/power/runtime_status", st) && st == "suspended";
}

// Peak engine clock: the numerically last DPM level in pp_dpm_sclk.  Lines
// look like "1: 2371Mhz *", and a deep-sleep "S:" line shifts every index, so
// parse the values and never the indices.
static Opt amd_sclk_max(const string& dev) {
    ifstream f(xr(dev + "/pp_dpm_sclk"));
    string line; double mx = 0;
    while (getline(f, line)) {
        size_t c = line.find(':');
        if (c == string::npos) continue;
        double v = atof(line.c_str() + c + 1);
        if (v > mx) mx = v;
    }
    return mx > 0 ? Opt(mx) : Opt();
}

static void identify_card(GpuCard& gc) {
    string node = render_node_for_bus(gc.bus_id);
    gc.render_node = node;
    DrmIdent id = node.empty() ? DrmIdent() : drm_ident(node);
    if (!id.ok && file_exists("/dev/dri/" + gc.card)) id = drm_ident("/dev/dri/" + gc.card);
    if (id.ok) {
        gc.driver_ver  = sfmt("%s %d.%d.%d", id.name.c_str(), id.major, id.minor, id.patch);
        gc.driver_desc = id.desc;
        if (gc.driver.empty()) gc.driver = id.name;
    }
    gc.ident_pending = false;
}

// `nvml_ok` says whether NVML actually loaded.  When it did, NVIDIA cards are
// left to it; when it did not - the kernel driver is bound but libnvidia-ml.so.1
// is missing, which is routine inside containers - the card is still listed here
// so the user sees the hardware rather than an empty table.
static void discover_gpus(vector<GpuCard>& out, const set<string>& nvml_bus) {
    const string drm = "/sys/class/drm";
    if (!dir_exists(drm)) return;
    for (auto& n : list_dir(drm)) {
        if (n.rfind("card", 0) != 0) continue;
        if (n.find('-') != string::npos) continue;              // card0-eDP-1 etc.
        string card = drm + "/" + n;
        string dev  = card + "/device";
        if (!dir_exists(dev)) continue;

        GpuCard gc;
        gc.card     = n;
        gc.dev_path = dev;
        gc.driver   = read_link_base(dev + "/driver");
        gc.bus_id   = read_link_base(card + "/device");         // e.g. 0000:00:02.0

        // NVIDIA cards are reported through NVML, which knows far more about
        // them than DRM does; listing them here as well would double-count.
        // A card is left to NVML only when NVML actually returned a handle
        // for that PCI address.  NVML loading is not enough: a pre-Turing GPU
        // under a 590+ driver, a GPU the user cannot open, or one hidden by a
        // container's cgroup would otherwise vanish from the table.
        if (gc.driver == "nvidia" || gc.driver == "nvidia-drm") {
            string b = gc.bus_id;
            for (auto& ch : b) ch = (char)tolower((unsigned char)ch);
            if (nvml_bus.count(b)) continue;
            gc.identity_only = true;      // name and bus id only; NVML has the rest
        }
        // On Jetson Orin /sys/class/drm/card* is the Tegra *display* controller,
        // not the compute GPU (which is nvgpu on host1x, never a DRM driver).
        // Reporting it as the GPU would be actively wrong.
        if (gc.driver == "tegra" || gc.driver == "tegra-udrm" || gc.driver == "tegra-drm") continue;

        gc.hwmon    = hwmon_under(dev, gc.driver);   // "amdgpu" / "xe" / "i915"
        const bool asleep = runtime_suspended(dev);

        // ---- amdgpu: a direct sensor surface, no residency arithmetic ----
        if (gc.driver == "amdgpu") {
            gc.is_amd = true;
            if (file_exists(dev + "/gpu_busy_percent"))  gc.busy_path     = dev + "/gpu_busy_percent";
            if (file_exists(dev + "/mem_busy_percent"))  gc.mem_busy_path = dev + "/mem_busy_percent";
            if (file_exists(dev + "/mem_info_vram_total")) {
                gc.vram_total_path = dev + "/mem_info_vram_total";
                gc.vram_used_path  = dev + "/mem_info_vram_used";
            }
            if (file_exists(dev + "/mem_info_gtt_total")) {
                gc.gtt_total_path = dev + "/mem_info_gtt_total";
                gc.gtt_used_path  = dev + "/mem_info_gtt_used";
            }
            if (file_exists(dev + "/gpu_metrics")) gc.metrics_path = dev + "/gpu_metrics";
            if (!asleep) gc.sclk_max_mhz = amd_sclk_max(dev);   // else read once awake
        }

        // ---- xe driver: device/tileN/gtM/gtidle/idle_residency_ms ----
        if (!gc.is_amd)
        for (auto& tname : list_dir(dev)) {
            if (tname.rfind("tile", 0) != 0) continue;
            string tpath = dev + "/" + tname;
            for (auto& gname : list_dir(tpath)) {
                if (gname.rfind("gt", 0) != 0) continue;
                string gpath = tpath + "/" + gname;
                string res   = gpath + "/gtidle/idle_residency_ms";
                if (!file_exists(res)) continue;
                GtNode gt;
                gt.label          = tname + "/" + gname;
                gt.residency_path = res;
                if (file_exists(gpath + "/freq0/act_freq")) gt.freq_act_path = gpath + "/freq0/act_freq";
                if (file_exists(gpath + "/freq0/cur_freq")) gt.freq_cur_path = gpath + "/freq0/cur_freq";
                if (file_exists(gpath + "/freq0/rp0_freq")) gt.freq_max_path = gpath + "/freq0/rp0_freq";
                else if (file_exists(gpath + "/freq0/max_freq")) gt.freq_max_path = gpath + "/freq0/max_freq";
                gc.gts.push_back(gt);
            }
            // dGPU VRAM (xe)
            if (gc.vram_total_path.empty()) {
                if (file_exists(tpath + "/physical_vram_size_bytes")) {
                    gc.vram_total_path = tpath + "/physical_vram_size_bytes";
                    if (file_exists(tpath + "/mem_info_vram_used"))
                        gc.vram_used_path = tpath + "/mem_info_vram_used";
                } else if (file_exists(tpath + "/mem_info_vram_total")) {
                    gc.vram_total_path = tpath + "/mem_info_vram_total";
                    gc.vram_used_path  = tpath + "/mem_info_vram_used";
                }
            }
        }

        // ---- i915 driver ----
        // Multi-GT parts (Meteor Lake and later) expose per-GT nodes under
        // card/gt/gtN.  Those are authoritative; the card-level legacy files
        // only describe GT0, so mixing the two sources gives inconsistent
        // residency and frequency between tiles.  Prefer per-GT when present.
        if (gc.gts.empty() && !gc.is_amd) {
            string gtdir = card + "/gt";
            if (dir_exists(gtdir)) {
                for (auto& gname : list_dir(gtdir)) {
                    if (gname.rfind("gt", 0) != 0) continue;
                    string g = gtdir + "/" + gname;
                    if (!file_exists(g + "/rc6_residency_ms")) continue;
                    GtNode gt;
                    gt.label          = gname;
                    gt.residency_path = g + "/rc6_residency_ms";
                    if (file_exists(g + "/rps_act_freq_mhz")) gt.freq_act_path = g + "/rps_act_freq_mhz";
                    if (file_exists(g + "/rps_cur_freq_mhz")) gt.freq_cur_path = g + "/rps_cur_freq_mhz";
                    if      (file_exists(g + "/rps_RP0_freq_mhz")) gt.freq_max_path = g + "/rps_RP0_freq_mhz";
                    else if (file_exists(g + "/rps_max_freq_mhz")) gt.freq_max_path = g + "/rps_max_freq_mhz";
                    gc.gts.push_back(gt);
                }
            }
            // Single-GT / older i915: card-level legacy attributes.
            if (gc.gts.empty() && file_exists(card + "/power/rc6_residency_ms")) {
                GtNode gt;
                gt.label          = "gt0";
                gt.residency_path = card + "/power/rc6_residency_ms";
                if (file_exists(card + "/gt_act_freq_mhz")) gt.freq_act_path = card + "/gt_act_freq_mhz";
                if (file_exists(card + "/gt_cur_freq_mhz")) gt.freq_cur_path = card + "/gt_cur_freq_mhz";
                if      (file_exists(card + "/gt_RP0_freq_mhz")) gt.freq_max_path = card + "/gt_RP0_freq_mhz";
                else if (file_exists(card + "/gt_max_freq_mhz")) gt.freq_max_path = card + "/gt_max_freq_mhz";
                gc.gts.push_back(gt);
            }
            if (gc.vram_total_path.empty() && file_exists(dev + "/mem_info_vram_total")) {
                gc.vram_total_path = dev + "/mem_info_vram_total";
                gc.vram_used_path  = dev + "/mem_info_vram_used";
            }
        }

        // No residency counters and not amdgpu means there is nothing to sample -
        // except for an NVIDIA card whose NVML library is missing, which is
        // listed anyway so the user sees the hardware rather than an empty table.
        if (gc.gts.empty() && !gc.is_amd && !gc.identity_only) continue;

        string v4, d4;
        pci_ids_of(dev, v4, d4);
        // Compiled-in table first, installed pci.ids second.  Ours is generated from a
        // recent upstream and normalised; the installed copy is of arbitrary vintage and
        // routinely a year behind, and it is the fallback that covers silicon newer than
        // our snapshot.
        string builtin = gpu_name_from_tables(v4, d4);
        string pretty  = prefer_bracketed(pci_name_lookup(v4, d4));
        if (!builtin.empty())
            gc.name = vendor_pretty(v4) + " " + builtin;
        else if (!pretty.empty() && !is_generic_gpu_name(pretty))
            gc.name = tidy_name(pretty);
        else if (!v4.empty())
            gc.name = vendor_pretty(v4) + " Graphics [" + v4 + ":" + d4 + "]";
        else
            gc.name = "Graphics Device";
        // ---- driver identity (DRM_IOCTL_VERSION on the render node) ----
        // Opening the node wakes a sleeping card, so a suspended one is
        // identified on the first sample that finds it awake.
        if (asleep) { gc.ident_pending = true; gc.render_node = render_node_for_bus(gc.bus_id); }
        else        identify_card(gc);
        // ---- GuC / HuC firmware (debugfs, root only - best effort) ----
        if (!asleep) {
            string dbg = debugfs_dri_dir(gc.bus_id);
            if (!dbg.empty()) {
                string guc, huc;
                for (int g = 0; g < 4 && (guc.empty() || huc.empty()); g++) {
                    string gt = dbg + "/gt" + to_string(g) + "/uc/";
                    if (guc.empty()) guc = parse_uc_fw_version(gt + "guc_info");
                    if (huc.empty()) huc = parse_uc_fw_version(gt + "huc_info");
                }
                if (guc.empty()) guc = parse_uc_fw_version(dbg + "/gt/uc/guc_info");
                if (huc.empty()) huc = parse_uc_fw_version(dbg + "/gt/uc/huc_info");
                string fw;
                if (!guc.empty()) fw = "GuC " + guc;
                if (!huc.empty()) fw += (fw.empty() ? "" : "  ") + string("HuC ") + huc;
                gc.firmware_ver = fw;
            }
        }

        // A card with a VRAM memory region is discrete.  boot_vga is a weaker
        // signal (a headless dGPU is not boot_vga either), so use the query.
        if (gc.is_amd) {
            // The gpu_metrics format says it outright: 1.x is the dGPU layout,
            // 2.x and 3.x are APU layouts.  The VRAM size is only a fallback -
            // a Strix Halo configured with a 64-96 GiB carveout would otherwise
            // pass for a discrete card and have its socket power shown as GPU power.
            int fmt = 0;
            if (!gc.metrics_path.empty() && !asleep) {
                ifstream mf(xr(gc.metrics_path), std::ios::binary);
                unsigned char hdr[4] = {0, 0, 0, 0};
                if (mf.read((char*)hdr, 4)) fmt = hdr[2];
            }
            string v4a, d4a;
            pci_ids_of(dev, v4a, d4a);
            // MI300A is an APU (Zen 4 cores on the package, AMD_IS_APU) that
            // nevertheless uses the 1.x dGPU metrics layout, so its hwmon power1
            // is socket power too.  The one exception to the format rule.
            if (d4a == "74a0")               gc.discrete = false;
            else if (fmt == 2 || fmt == 3)   gc.discrete = false;
            else if (fmt == 1)               gc.discrete = true;
            else if (file_exists(dev + "/mem_info_vram_vendor")) {     // stat only: no wake
                // amdgpu hides this attribute when no VRAM vendor is known,
                // which is always the case on an APU (gfx9+ integrated system
                // info never sets one), so its presence means a real card.
                // gmc v6-v8 (Polaris and older) never set a vendor either, so
                // those still fall through to the size test below.
                gc.discrete = true;
            } else if (asleep) {
                // amdgpu runtime-suspends discrete boards only (BOCO/BACO);
                // an APU's iGPU stays up while the system runs.
                gc.discrete = true;
            } else {
                // An APU's "VRAM" is usually a small BIOS carveout; a real card has GiBs.
                Opt vt;
                if (!gc.vram_total_path.empty() &&
                    rd_opt_ll(gc.vram_total_path, vt, 1.0 / (1024.0 * 1024.0)))
                    gc.discrete = vt.v > 2048.0;
            }
        } else {
            // xe / i915 only: the query ioctl numbers mean something else to
            // other DRM drivers (nvidia-drm when NVML is missing, for one).
            VramInfo vi;
            if (asleep)
                // i915 and xe register hwmon only for discrete cards (both
                // return early for !IS_DGFX), and the hwmon dir is a stat away.
                gc.discrete = !gc.hwmon.empty();
            else {
                if (gc.driver == "xe" || gc.driver == "i915") vi = query_vram(gc.render_node, gc.driver);
                gc.discrete = vi.total_mib.has && vi.total_mib.v > 0;
            }
        }
        if (gc.bus_id.empty()) gc.bus_id = NA;
        if (!gc.is_amd && !gc.hwmon.empty()) {
            if      (file_exists(gc.hwmon + "/energy1_input")) gc.energy_path = gc.hwmon + "/energy1_input";
            else if (file_exists(gc.hwmon + "/energy2_input")) gc.energy_path = gc.hwmon + "/energy2_input";
        }
        if (!gc.is_amd)
            discover_engine_pmus(find_gpu_pmu_dir(gc.driver, gc.bus_id), gc.engines);
        else if (file_exists(dev + "/pcie_bw"))
            gc.pcie_bw_path = dev + "/pcie_bw";

        out.push_back(gc);
    }
}

// -------------------------------------------------- Jetson / Tegra (Orin) ---
//
// Orin's compute GPU is nvgpu, a host1x platform device.  It is not a DRM
// driver, NVML does not exist on JetPack 5/6 (NVIDIA: "NVML is not supported on
// Jetson"), and its DRM card node is the display controller.  So it gets its
// own sysfs backend.
//
// Jetson THOR is deliberately NOT handled here: it ships the open-RM driver on
// PCI and is an ordinary NVML device, so it falls through to the NVML path
// above with the same shared-memory handling as DGX Spark.

struct TegraGpu {
    bool   present = false;
    string devfreq;        // /sys/class/devfreq/17000000.gpu
    string load_path;      // per-mille, 0..1000
    string name = "NVIDIA Tegra GPU";
};

// Thor's test, straight out of jetson-stats: the GPU devfreq domain is named
// gpu-gpc-0 rather than <address>.gpu.
static bool tegra_is_thor() {
    return dir_exists("/sys/class/devfreq/gpu-gpc-0");
}

// Is this actually an NVIDIA Tegra?  Without this gate any ARM board with a
// devfreq-managed GPU matches - a Rockchip RK3588's Mali sits at
// /sys/class/devfreq/fb000000.gpu with of_node "gpu" - and would be printed as
// an "NVIDIA Tegra GPU" running "nvgpu".  A wrong vendor is worse than N/A.
static bool platform_is_tegra() {
    for (const char* p : { "/proc/device-tree/compatible",
                           "/sys/firmware/devicetree/base/compatible" }) {
        string sp(p);
        ifstream f(xr(sp), ios::binary);
        if (!f) continue;
        // The property is a list of NUL-separated strings, so read it whole.
        string blob((istreambuf_iterator<char>(f)), istreambuf_iterator<char>());
        if (blob.find("nvidia,tegra") != string::npos) return true;
    }
    return false;
}

static void discover_tegra_gpu(TegraGpu& t) {
    if (tegra_is_thor()) return;                   // handled by NVML
    const string base = "/sys/class/devfreq";
    if (!dir_exists(base)) return;
    // Never hardcode 17000000 - the address differs across Orin Nano/NX/AGX.
    // Match the device-tree node name instead, as jetson-stats does.
    for (auto& n : list_dir(base)) {
        string p = base + "/" + n;
        string of;
        rd_str(p + "/device/of_node/name", of);
        // gv11b/gp10b/ga10b/gb10b are NVIDIA die names and identify a Tegra on
        // their own.  A bare "gpu" of_node does not - a Rockchip RK3588's Mali
        // has exactly that - so the loose matches need the device-tree gate.
        bool named = (of == "gv11b" || of == "gp10b" || of == "ga10b" || of == "gb10b");
        bool loose = (of == "gpu"   || n.find(".gpu") != string::npos);
        if (!named && !(loose && platform_is_tegra())) continue;
        t.present = true;
        t.devfreq = p;
        // ga10b is Orin's GPU die, gv11b Xavier's, gp10b the TX2's.
        if      (of == "ga10b") t.name = "NVIDIA Orin GPU";
        else if (of == "gv11b") t.name = "NVIDIA Xavier GPU";
        else if (of == "gp10b") t.name = "NVIDIA Tegra X2 GPU";
        for (const string& cand : { p + "/device/load",
                                    string("/sys/devices/platform/gpu.0/load"),
                                    string("/sys/devices/gpu.0/load") })
            if (file_exists(cand)) { t.load_path = cand; break; }
        break;
    }
}

// ------------------------------------------- INA3221 / INA238 power rails ---
//
// Two unit traps live here and both are worth 1000x:
//   * INA3221 exposes NO power attribute.  P(mW) = in<c>_input(mV) * curr<c>_input(mA) / 1000.
//   * INA238 (Thor's carrier-board monitor) DOES expose power1_input, in MICROWATTS.
struct PowerRail { string label; double watts = 0; };

static void read_ina_rails(vector<PowerRail>& out) {
    const string i2c = "/sys/bus/i2c/devices";
    if (!dir_exists(i2c)) return;
    for (auto& dev : list_dir(i2c)) {
        string dp = i2c + "/" + dev;
        string chip;
        if (!rd_str(dp + "/name", chip)) continue;
        bool is3221 = (chip == "ina3221");
        bool is238  = (chip == "ina238" || chip == "ina226" || chip == "ina219");
        if (!is3221 && !is238) continue;
        string hw = dp + "/hwmon";
        if (!dir_exists(hw)) continue;
        for (auto& hn : list_dir(hw)) {
            string h = hw + "/" + hn;
            // INA3221: channels 1-3 are the rails (in1-3 bus mV, curr1-3 mA).
            // in4-in6 are SHUNT voltages in microvolts and curr4 the summed
            // current, so "in4 x curr4" is not a rail - it fabricated a
            // plausible ~20 W "ch4".  INA219/226/238 have one rail: in1 is the
            // bus voltage (in0 is the shunt), power1 the product in uW.
            const int maxc = is3221 ? 3 : 1;
            for (int c = 1; c <= maxc; c++) {
                string label;
                rd_str(sfmt("%s/in%d_label", h.c_str(), c), label);
                if (label == "NC") continue;             // not connected
                long long uw = 0;
                PowerRail r;
                r.label = label.empty() ? sfmt("%s ch%d", chip.c_str(), c) : label;
                if (is238 && rd_ll(sfmt("%s/power%d_input", h.c_str(), c), uw) && uw > 0) {
                    r.watts = (double)uw / 1e6;          // microwatts
                } else {
                    long long mv = 0, ma = 0;
                    if (!rd_ll(sfmt("%s/in%d_input",   h.c_str(), c), mv)) continue;
                    if (!rd_ll(sfmt("%s/curr%d_input", h.c_str(), c), ma)) continue;
                    r.watts = (double)mv * (double)ma / 1e6;   // mV * mA -> W
                }
                out.push_back(r);
            }
        }
    }
}

// Which single device, if any, a rail measures.
//
// Substring matching is not good enough here: Orin Nano and Orin NX label their
// combined rail VDD_CPU_GPU_CV, which contains both "CPU" and "GPU", so a naive
// find() would report one measurement as both the CPU's power and the GPU's.
// A rail that spans more than one domain is shown as a labelled sub-unit and
// never as a device's power.
enum RailDomain { RAIL_OTHER, RAIL_CPU, RAIL_GPU };

// Rail labels are board-specific and not consistently cased, so every test on
// one goes through here rather than calling find() on the raw string.
static bool rail_mentions(const string& label, const char* what) {
    string l = label;
    for (auto& c : l) c = (char)toupper((unsigned char)c);
    return l.find(what) != string::npos;
}
// Whole "_"-separated token: "CV" in VDD_CPU_CV, never inside another word.
static bool rail_token(const string& label, const char* what) {
    string l = "_" + label + "_";
    for (auto& c : l) c = (char)toupper((unsigned char)c);
    return l.find("_" + string(what) + "_") != string::npos;
}

static RailDomain rail_domain(const string& label) {
    bool cpu = rail_mentions(label, "CPU");
    bool gpu = rail_mentions(label, "GPU");
    if (cpu && gpu) return RAIL_OTHER;          // e.g. VDD_CPU_GPU_CV - shared
    // VDD_GPU_SOC (AGX Orin) feeds the GPU AND the SOC island, so claiming it
    // as GPU power overstates the GPU.  A rail that names the SOC beside the
    // CPU or GPU is shown, labelled, and never claimed as either device's draw.
    // VDD_CPU_CV likewise feeds the CV engines (DLA / PVA) with the CPU.
    bool shared = rail_mentions(label, "SOC") || rail_token(label, "CV");
    if (cpu) return shared ? RAIL_OTHER : RAIL_CPU;   // VDD_CPU
    if (gpu) return shared ? RAIL_OTHER : RAIL_GPU;   // VDD_GPU
    return RAIL_OTHER;
}

// How a rail should be described next to the power it reports.
static string rail_note(const string& label) {
    RailDomain d = rail_domain(label);
    if (d == RAIL_OTHER && rail_mentions(label, "CPU") && rail_mentions(label, "GPU"))
        return "  (shared CPU+GPU rail)";
    if (d == RAIL_OTHER && rail_mentions(label, "GPU") && rail_mentions(label, "SOC"))
        return "  (GPU + SOC island)";
    if (d == RAIL_OTHER && rail_mentions(label, "CPU") && rail_mentions(label, "SOC"))
        return "  (CPU + SOC island)";
    if (d == RAIL_OTHER && rail_mentions(label, "CPU") && rail_token(label, "CV"))
        return "  (CPU + CV engines)";
    return "";
}

// A rail named VIN / POM_5V_IN / VDD_IN is the board total and REPLACES the
// module rails; only when none exists is summing them correct.
// AGX Orin has no single input rail: module power is the HV input (VDD_GPU_SOC
// + VDD_CPU_CV) plus the MV input VIN_SYS_5V0, and VDDQ_VDD2_1V8AO is nested
// INSIDE VIN_SYS_5V0 - so a plain sum counts it twice.
static Opt total_rail_watts(const vector<PowerRail>& rails, string* what = nullptr) {
    static const char* TOTALS[] = { "VIN", "POM_5V_IN", "VDD_IN" };
    if (what) *what = "board input (VIN rail)";
    for (const char* want : TOTALS)
        for (const auto& r : rails)
            if (r.label == want) return Opt(r.watts);
    if (rails.empty()) return Opt();
    bool mv = false;
    for (const auto& r : rails) if (r.label == "VIN_SYS_5V0") mv = true;
    double sum = 0;
    for (const auto& r : rails) {
        if (mv && r.label.rfind("VDDQ", 0) == 0) continue;     // inside VIN_SYS_5V0
        sum += r.watts;
    }
    if (what) *what = mv ? "module input (sum of input rails)" : "sum of monitored rails";
    return Opt(sum);
}

// ------------------------------------------------------ Grace CPU power -----
//
// Grace and Grace-Hopper *servers* expose an ACPI power meter: power1_average is
// already in microWATTS, so there is no energy-delta arithmetic as with RAPL.
// GB10 (DGX Spark) does NOT have it - NVIDIA has stated there is no method to
// monitor CPU power and no plans to expose the rails - so this scan correctly
// finds nothing there and the field stays N/A.
// Grace platforms expose SEVERAL meters at once - one per socket for the CPU
// module, one for SysIO, and on GH200 one for the whole module including the
// GPU and its HBM.  Taking whichever hwmon node sorts first would print a
// GH200's ~450 W module draw in the CPU row, so the rail is selected by name:
// only a meter whose power1_oem_info names the CPU or Grace is accepted, and
// anything else is left as N/A.
static Opt grace_cpu_watts(string& label_out, Opt& cap_out) {
    const string base = "/sys/class/hwmon";
    if (!dir_exists(base)) return Opt();
    // NVIDIA's Grace tuning guide: "Grace Power Socket N" is the socket TOTAL
    // (CPU rail + DRAM + SoC); "CPU Power Socket N" is the CPU rail only, and is
    // contained in the former; "Module Power Socket N" adds the GPU and its HBM.
    // Two buckets, summed per bucket, never across - adding Grace and CPU
    // meters counted the CPU rail twice (~150 W for a ~100 W socket).
    double w[2] = {0, 0}, cp[2] = {0, 0};
    int    nf[2] = {0, 0};
    bool   hc[2] = {false, false};
    string first[2];
    for (auto& n : list_dir(base)) {
        string h = base + "/" + n;
        string p = h + "/device";
        string drv;
        rd_str(h + "/name", drv);
        if (drv != "power_meter") continue;        // the ACPI power-meter driver
        long long uw = 0;
        if (!rd_ll(p + "/power1_average", uw)) continue;
        string oem;
        if (!rd_str(p + "/power1_oem_info", oem)) continue;
        string u = oem;
        for (auto& c : u) c = (char)toupper((unsigned char)c);
        // "Grace Power Socket 0" / "CPU Power" - but never "Module Power",
        // which on GH200 covers the GPU and its HBM as well.
        if (u.find("MODULE") != string::npos) continue;
        int b;
        if (u.find("GRACE") != string::npos || u.find("TOTAL") != string::npos) b = 0;
        else if (u.find("CPU") != string::npos)                                  b = 1;
        else continue;
        // A Grace CPU Superchip publishes one meter per socket; every socket
        // in the chosen bucket is summed.
        w[b] += (double)uw / 1e6;
        nf[b]++;
        Opt c;
        if (rd_opt_ll(p + "/power1_cap", c, 1e-6) && c.has) { cp[b] += c.v; hc[b] = true; }
        if (nf[b] == 1) first[b] = oem;
    }
    // The socket total only when it covers at least as many sockets as the
    // CPU-rail meters do - a box where one socket publishes only "CPU Power"
    // would otherwise be half-summed and labelled as the total.
    int b = (nf[0] && nf[0] >= nf[1]) ? 0 : 1;
    if (nf[b] == 0) return Opt();
    const char* what = b == 0 ? "socket total incl. DRAM" : "CPU rail only";
    label_out = nf[b] > 1 ? sfmt("%d sockets summed, %s", nf[b], what)
                          : first[b] + " (" + what + ")";
    if (hc[b]) cap_out.set(cp[b]);
    return Opt(w[b]);
}

// ---------------------------------------------------------------- NPU -------
struct NpuDev {
    string    name;
    string    node;              // accel0
    string    path;              // /sys/class/accel/accel0
    string    dev_path;          // .../device
    string    driver;
    string    bus_id;
    string    hwmon;
    string    busy_path;         // npu_busy_time_us (microseconds, kernel 6.11+)
    string    rt_active_path;    // power/runtime_active_time (milliseconds, always present)
    string    devnode;           // /dev/accel/accelN
    string    driver_ver;        // /sys/module/intel_vpu/version
    string    firmware_ver;      // debugfs fw_version (root only)
    Opt       core_clock_mhz;    // DRM_IVPU_PARAM_CORE_CLOCK_RATE
    long long prev_busy_us = -1;
    int64_t   prev_t_ns    = 0;
    long long prev_rt_ms   = -1;
    int64_t   prev_rt_t_ns = 0;
};

static void discover_npus(vector<NpuDev>& out) {
    const string base = "/sys/class/accel";
    if (!dir_exists(base)) return;
    for (auto& n : list_dir(base)) {
        if (n.rfind("accel", 0) != 0) continue;
        NpuDev d;
        d.node     = n;
        d.path     = base + "/" + n;
        d.dev_path = d.path + "/device";
        d.driver   = read_link_base(d.dev_path + "/driver");
        d.bus_id   = read_link_base(d.path + "/device");
        d.hwmon    = hwmon_under(d.dev_path);
        for (const char* c : { "/npu_busy_time_us", "/npu_busy_time" }) {
            if (file_exists(d.path + c))     { d.busy_path = d.path + c;     break; }
            if (file_exists(d.dev_path + c)) { d.busy_path = d.dev_path + c; break; }
        }
        // Runtime-PM fallback for kernels older than 6.11, which have no
        // npu_busy_time_us.  Units are milliseconds, and it measures "device
        // resumed" rather than "jobs in flight", so it is only a coarse proxy.
        // Never for amdxdna: it holds the NPU awake for a 5 s autosuspend
        // delay after every job (and opening the node wakes it on 6.14-6.18),
        // so "resumed" time read ~90-100% on an NPU doing 10 ms of work.
        if (d.driver != "amdxdna") {
            if (file_exists(d.dev_path + "/power/runtime_active_time"))
                d.rt_active_path = d.dev_path + "/power/runtime_active_time";
            else if (file_exists(d.path + "/power/runtime_active_time"))
                d.rt_active_path = d.path + "/power/runtime_active_time";
        }

        d.devnode = "/dev/accel/" + n;
        if (!file_exists(d.devnode)) d.devnode.clear();
        if (d.driver == "amdxdna") {
            // AMD XDNA (Ryzen AI). sysfs carries identity only; utilization
            // lives behind DRM_IOCTL_AMDXDNA_GET_INFO / QUERY_SENSORS.
            rd_str("/sys/module/amdxdna/version", d.driver_ver);
            rd_str(d.dev_path + "/fw_version", d.firmware_ver);
        } else {
            rd_str("/sys/module/intel_vpu/version", d.driver_ver);
            if (d.driver_ver.empty()) rd_str("/sys/module/ivpu/version", d.driver_ver);
        }

        // Firmware build string (debugfs, root only).
        if (!d.bus_id.empty()) {
            string dbg = "/sys/kernel/debug/accel/" + d.bus_id;
            if (!rd_str(dbg + "/fw_version", d.firmware_ver))
                rd_str(dbg + "/fw_name", d.firmware_ver);
        }

        // Maximum core clock via the ivpu GET_PARAM ioctl (no root needed) -
        // but only where it means "maximum" and nothing better exists:
        //  * ivpu only.  The same ioctl number on amdxdna is CREATE_HWCTX.
        //  * kernel 6.9+.  On 6.8 CORE_CLOCK_RATE returned the LIVE PLL clock
        //    (or 0 when the NPU slept), which would land in the max column.
        //  * not when npu_max_frequency_mhz / freq/hw_max_freq exist (6.15+):
        //    sysfs already has it, and closing an ivpu fd wakes the NPU.
        bool sysfsMax = file_exists(d.path + "/npu_max_frequency_mhz") ||
                        file_exists(d.dev_path + "/npu_max_frequency_mhz") ||
                        file_exists(d.dev_path + "/freq/hw_max_freq");
        if (!d.devnode.empty() && d.driver == "intel_vpu" && !sysfsMax && kernel_at_least(6, 9)) {
            int fd = open(d.devnode.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd >= 0) {
                XpuIvpuParam p;
                memset(&p, 0, sizeof(p));
                p.param = XPU_IVPU_PARAM_CORE_CLOCK_RATE;
                if (ioctl(fd, XPU_DRM_IOCTL_IVPU_GET_PARAM, &p) == 0 && p.value > 0)
                    d.core_clock_mhz.set((double)p.value / 1e6);   // reported in Hz
                close(fd);
            }
        }

        string v4, d4;
        pci_ids_of(d.dev_path, v4, d4);
        // Same order as the GPU path: compiled-in table first, installed pci.ids second.
        string builtin = gpu_name_from_tables(v4, d4);
        string pretty  = prefer_bracketed(pci_name_lookup(v4, d4));
        if (v4 == "1022") {
            string vbnv;
            rd_str(d.dev_path + "/vbnv", vbnv);
            builtin = amd_npu_name(vbnv, d4);
        }
        if (!builtin.empty())
            d.name = vendor_pretty(v4) + " " + builtin;
        else if (!pretty.empty() && !is_generic_gpu_name(pretty))
            d.name = tidy_name(pretty);
        else if (!v4.empty())
            d.name = vendor_pretty(v4) + " NPU [" + v4 + ":" + d4 + "]";
        else
            d.name = "Compute Accelerator";
        if (d.bus_id.empty()) d.bus_id = NA;
        if (d.driver.empty()) d.driver = "accel";
        out.push_back(d);
    }
}

// ---------------------------------------------------------------- state -----
struct LinuxState {
    map<string, CpuTimes> prev_cpu;
    vector<RaplDomain>    rapl;
    RaplPerfEvent         perf_pkg, perf_gpu;   // unprivileged watts fallback
    vector<GpuCard>       gpus;
    vector<NpuDev>        npus;
    NvmlState             nvml;            // NVIDIA: GeForce, datacenter, GB10, Thor
    TegraGpu              tegra;           // Jetson Orin (no NVML on JetPack 5/6)
    bool                  have_ina = false;   // Jetson power rails present
    bool                  cpu_amd  = false;   // vendor_id AuthenticAMD (or Hygon)
    bool                  cpu_hygon = false;  // vendor_id HygonGenuine
    int                   cpu_family = -1, cpu_model = -1;
    bool                  zen6_max_hidden = false;   // kernel max_freq was a placeholder
    string                cpu_name = "CPU";
    string                cpu_gov  = "";
    string                kernel   = "";
    bool                  primed   = false;
    StackVersions         versions;
    vector<string>        core_types;      // per-CPU "P" / "E" / "LP-E", empty if not hybrid
    vector<Opt>           core_max_mhz;    // per-CPU rated maximum
};

static void linux_init(LinuxState& st) {
    // CPU model name
    {
        const string cpuinfo = "/proc/cpuinfo";
        ifstream f(xr(cpuinfo));
        string line;
        while (getline(f, line)) {
            if (line.rfind("vendor_id", 0) == 0 &&
                (line.find("AuthenticAMD") != string::npos || line.find("HygonGenuine") != string::npos))
                st.cpu_amd = true;      // Hygon uses AMD's RAPL MSRs too
            if (line.rfind("vendor_id", 0) == 0 && line.find("HygonGenuine") != string::npos)
                st.cpu_hygon = true;
            if (line.rfind("cpu family", 0) == 0) {
                size_t c = line.find(':');
                if (c != string::npos) st.cpu_family = atoi(line.c_str() + c + 1);
            }
            if (line.rfind("model", 0) == 0 && line.rfind("model name", 0) != 0) {
                size_t c = line.find(':');
                if (c != string::npos) st.cpu_model = atoi(line.c_str() + c + 1);
            }
            if (line.rfind("model name", 0) == 0) {
                size_t c = line.find(':');
                if (c != string::npos) st.cpu_name = tidy_cpu_name(line.substr(c + 1));
                break;
            }
        }
        // tidy up: "Intel(R) Core(TM) Ultra 7 155H" -> keep as-is (English)
    }
    rd_str("/sys/devices/system/cpu/cpu0/cpufreq/scaling_driver", st.cpu_gov);
    if (st.cpu_gov.empty()) st.cpu_gov = "cpufreq";
    {
        ifstream f("/proc/sys/kernel/osrelease");
        if (f) getline(f, st.kernel);
        st.kernel = trim(st.kernel);
    }
    // CPU topology: logical processor count, per-core max clock, hybrid classes
    {
        int ncpu = 0;
        auto stat = read_proc_stat();
        while (stat.count("cpu" + to_string(ncpu))) ncpu++;
        st.core_max_mhz.assign((size_t)(ncpu > 0 ? ncpu : 1), Opt());
        for (int i = 0; i < ncpu; i++)
            rd_opt_ll("/sys/devices/system/cpu/cpu" + to_string(i) + "/cpufreq/cpuinfo_max_freq",
                      st.core_max_mhz[(size_t)i], 1.0 / 1000.0);
        st.core_types = detect_core_types_linux(ncpu);
        if (st.core_types.empty()) st.core_types = detect_core_types_intel_cpuid(ncpu);
        if (st.core_types.empty()) st.core_types = detect_core_types_amd(ncpu);
        // Zen 6 client parts: Linux 7.4 (4817d3e2b90d, b3f9051ae263) feeds
        // amd-pstate a HARDCODED max_freq for every SKU - 5025 / 3524 / 2399 MHz
        // for P / E / LP cores, "temporary hardcoded values" per the commit -
        // so a lower SKU reads the flagship's clock.  Those exact values on a
        // Zen 6 part are therefore not a rated maximum and are dropped.
        bool zen6 = st.cpu_amd && !st.cpu_hygon && st.cpu_family == 0x1A &&
                    ((st.cpu_model >= 0x50 && st.cpu_model <= 0x5F) ||
                     (st.cpu_model >= 0x80 && st.cpu_model <= 0xAF) ||
                     (st.cpu_model >= 0xC0 && st.cpu_model <= 0xCF) ||
                     (st.cpu_model >= 0xD8 && st.cpu_model <= 0xEF));
        if (zen6)
            for (auto& m : st.core_max_mhz)
                if (m.has && (m.v == 5025.0 || m.v == 3524.0 || m.v == 2399.0)) {
                    m = Opt();
                    st.zen6_max_hidden = true;
                }
    }

    discover_rapl(st.rapl);
    // Only worth opening when the sysfs counters are unreadable - or absent:
    // upstream 6.8-6.11 has no powercap for Zen 5 and Ubuntu's 6.8 none for
    // Arrow Lake-U, while the perf power PMU covers every Zen by feature flag.
    if (g_rapl_blocked || !g_rapl_present) {
        st.perf_pkg.open_event("energy-pkg");
        st.perf_gpu.open_event("energy-gpu");
        st.perf_pkg.sample();
        st.perf_gpu.sample();
    }
    // NVML first: whether it loaded decides how NVIDIA DRM cards are handled.
    nvml_init(st.nvml);
    {
        set<string> nvbus;
        for (const auto& ng : st.nvml.gpus) if (!ng.bus_id.empty()) nvbus.insert(ng.bus_id);
        discover_gpus(st.gpus, nvbus);
    }
    discover_npus(st.npus);
    discover_tegra_gpu(st.tegra);
    {
        vector<PowerRail> probe;
        read_ina_rails(probe);
        // INA2xx parts are common far beyond Jetson (Raspberry Pi power HATs,
        // dev boards); their rails are only interpreted on a Tegra platform.
        st.have_ina = platform_is_tegra() && !probe.empty();
    }

    // ---- software stack inventory ----
    {
        StackVersions& v = st.versions;
        v.os     = read_os_pretty_name();
        v.kernel = st.kernel.empty() ? string() : ("kernel " + st.kernel);
        rd_str("/sys/devices/system/cpu/cpu0/microcode/version", v.cpu_microcode);
        // The header describes ONE GPU, and on a hybrid machine that has to be
        // the discrete card: it is the one doing the work, and its driver and
        // compute runtime are what a bug report needs.  Card order says nothing
        // - on an Intel-iGPU + Radeon laptop card0 is the iGPU - so the discrete
        // card is picked explicitly, with card0 as the fallback.
        {
            const GpuCard* primary = nullptr;
            for (const auto& g : st.gpus) {
                if (!primary) primary = &g;
                // identity_only means an NVIDIA card on the proprietary driver
                // whose NVML is missing.  query_vram only speaks xe and i915, so
                // such a card always reports discrete == false even when it is a
                // dGPU - without this it would lose to an iGPU at card0 and the
                // header would name Intel's driver on an NVIDIA machine.
                if (g.discrete || g.identity_only) { primary = &g; break; }
            }
            if (primary) {
                // A card asleep at start has not been opened yet; its driver
                // name still says what is bound.
                v.gpu_driver      = !primary->driver_ver.empty() ? primary->driver_ver
                                                                 : primary->driver;
                v.gpu_driver_desc = primary->driver_desc;
                v.gpu_firmware    = primary->firmware_ver;
                const string& d   = primary->driver;
                if      (d == "amdgpu")                        v.gpu_vendor = "amd";
                else if (d == "xe" || d == "i915")             v.gpu_vendor = "intel";
                else if (d == "nvidia" || d == "nvidia-drm")   v.gpu_vendor = "nvidia";
            } else if (!st.nvml.driver_ver.empty()) {
                v.gpu_driver = "nvidia " + st.nvml.driver_ver;
            }
        }
        // NVML loading at all means an NVIDIA GPU is present and driving.
        if (!st.nvml.gpus.empty()) v.gpu_vendor = "nvidia";
        // Jetson Orin is NVIDIA silicon even though it has no NVML and never
        // appears under DRM - naming Intel's runtime beside it would be absurd.
        if (st.tegra.present) v.gpu_vendor = "nvidia";
        v.cuda = st.nvml.cuda_ver;
        v.nvml = st.nvml.nvml_ver;
        // Only asked on an AMD machine.  ROCm packages turn up on mixed ML
        // workstations, and reporting one on an NVIDIA box would put an AMD
        // runtime label next to an "nvidia" driver field.  This also keeps the
        // directory scan off every non-AMD machine.
        if (v.gpu_vendor == "amd") v.rocm = rocm_version();
        if (!st.npus.empty()) {
            v.npu_driver   = st.npus[0].driver_ver;
            v.npu_firmware = st.npus[0].firmware_ver;
        }
        v.level_zero     = soname_version("libze_loader");
        v.level_zero_gpu = soname_version("libze_intel_gpu");
        // Ubuntu 26.04 also ships the legacy runtime (Gen12 / Alchemist era)
        // as its own soname; a machine with only that one has a GPU backend.
        if (v.level_zero_gpu.empty()) {
            string legacy = soname_version("libze_intel_gpu_legacy1");
            if (!legacy.empty()) v.level_zero_gpu = legacy + " (legacy)";
        }
        v.level_zero_npu = soname_version("libze_intel_npu");
        if (v.level_zero_npu.empty())                       // renamed in NPU driver 1.16.0
            v.level_zero_npu = soname_version("libze_intel_vpu");
    }

    st.prev_cpu = read_proc_stat();
    rapl_sample(st.rapl);
    // Prime every delta-based GPU counter here.  The default run is a single
    // sample one interval after init, so a counter first read in linux_sample()
    // would never produce a value in that mode.
    for (auto& g : st.gpus) {
        rd_ll(g.dev_path + "/power/runtime_suspended_time", g.prev_susp_ms);
        if (runtime_suspended(g.dev_path)) continue;     // priming would wake it
        for (auto& gt : g.gts) {
            long long v;
            if (rd_ll(gt.residency_path, v)) { gt.prev_res_ms = v; gt.prev_t_ns = now_ns_mono(); }
        }
        for (auto& e : g.engines) e.sample();
        long long uj;
        if (!g.energy_path.empty() && rd_ll(g.energy_path, uj)) {
            g.prev_energy_uj = uj; g.prev_energy_t = now_ns_mono();
        }
    }
    for (auto& n : st.npus) {
        long long v;
        if (!n.busy_path.empty() && rd_ll(n.busy_path, v)) { n.prev_busy_us = v; n.prev_t_ns = now_ns_mono(); }
        // Prime the runtime-PM fallback too, otherwise a pre-6.11 kernel would
        // report N/A for the whole of a --once run.
        if (!n.rt_active_path.empty() && rd_ll(n.rt_active_path, v)) {
            n.prev_rt_ms = v; n.prev_rt_t_ns = now_ns_mono();
        }
    }
}

static void linux_sample(LinuxState& st, Sample& s) {
    s.platform  = "Linux";
    s.host_note = "kernel " + (st.kernel.empty() ? string(NA) : st.kernel);
    s.versions  = st.versions;
    rapl_sample(st.rapl);
    st.perf_pkg.sample();
    st.perf_gpu.sample();
    if (st.perf_pkg.watts.has || st.perf_gpu.watts.has)
        s.power_hint.clear();          // the perf PMU is supplying watts: nothing to warn about
    else if (g_rapl_blocked)
        // Without root the watts come from the perf "power" PMU, which needs
        // CAP_PERFMON (Ubuntu's default perf_event_paranoid is 4).  The
        // per-binary capability is the narrowest of the three fixes, so it is
        // named first.
        s.power_hint = "CPU watts need root or CAP_PERFMON (RAPL energy_uj is 0400, CVE-2020-8694).  "
                       "Once: sudo setcap cap_perfmon+ep \"$(command -v xpu-top)\"  "
                       "(install.sh does this) - or run 'sudo xpu-top'.";
    else if (!g_rapl_present && XPU_X86)
        // RAPL is an x86 interface.  Telling a Grace or Jetson user to load
        // intel_rapl_msr would just send them chasing a module that will never
        // exist on their machine, so the hint is x86-only.
        s.power_hint = "no RAPL domains under /sys/class/powercap "
                       "(load intel_rapl_msr / intel_rapl_common).";


    // One read of the AMD APU's SMU metrics table per sample, shared by the
    // CPU (temperature fallback), the iGPU (GFX-only power) and the XDNA NPU.
    ApuMetrics apu;
    const GpuCard* apuCard = nullptr;       // the card the table came from
    for (const auto& gc : st.gpus)
        if (gc.is_amd && !gc.discrete && !gc.metrics_path.empty()) {
            apu = read_apu_metrics(gc.metrics_path);
            if (apu.ok) { apuCard = &gc; break; }
        }

    // ------------------------------------------------------------- CPU -----
    Device cpu;
    cpu.index    = 0;
    cpu.type     = "CPU";
    cpu.name     = st.cpu_name;
    cpu.driver   = st.cpu_gov;
    cpu.driver_ver = st.kernel;
    cpu.firmware_ver = st.versions.cpu_microcode;   // CPU microcode revision
    cpu.bus_id   = NA;
    cpu.mem_kind = "System";

    auto cur = read_proc_stat();
    if (cur.count("cpu") && st.prev_cpu.count("cpu"))
        cpu.util_pct.set(cpu_delta_pct(st.prev_cpu["cpu"], cur["cpu"]));
    // Below this share of the interval a core has almost certainly had no
    // scheduler tick in the last 20 ms, so its reported clock is not a measurement.
    const double CPU_IDLE_CLOCK_PCT = 2.0;
    int idle_cores = 0;
    for (int i = 0; ; i++) {
        string key = "cpu" + to_string(i);
        if (!cur.count(key)) break;
        SubUnit su;
        su.owner = "CPU";
        su.name  = "core" + to_string(i);
        if ((size_t)i < st.core_types.size()) su.core_type = st.core_types[(size_t)i];
        if ((size_t)i < st.core_max_mhz.size()) su.clock_max_mhz = st.core_max_mhz[(size_t)i];
        if (st.prev_cpu.count(key)) su.util_pct.set(cpu_delta_pct(st.prev_cpu[key], cur[key]));
        // On x86 both cpuinfo_avg_freq (6.15+) and scaling_cur_freq end in
        // arch_freq_get_on_cpu(), which computes APERF/MPERF over the LAST
        // SCHEDULER TICK.  A CPU that has been idle for more than 20 ms has no
        // recent tick, so the function falls back to the last requested
        // frequency or plain cpu_khz (the base clock) - a stale, plausible
        // number.  amd-pstate-epp documents its value as "stale" for the same
        // reason.  A core that was idle for the whole interval therefore gets
        // N/A rather than a figure that was never measured.
        Opt f;
        if (rd_opt_ll("/sys/devices/system/cpu/" + key + "/cpufreq/cpuinfo_avg_freq", f, 1.0/1000.0) ||
            rd_opt_ll("/sys/devices/system/cpu/" + key + "/cpufreq/scaling_cur_freq", f, 1.0/1000.0))
            su.clock_mhz = f;
        if (XPU_X86 && su.util_pct.has && su.util_pct.v < CPU_IDLE_CLOCK_PCT) {
            su.clock_mhz = Opt();
            idle_cores++;
        }
        cpu.subs.push_back(su);
    }
    st.prev_cpu = cur;

    // clocks: average current across cores, max of cpuinfo_max_freq
    {
        double sum = 0; int cnt = 0; double mx = 0; bool haveMax = false;
        for (auto& su : cpu.subs) if (su.clock_mhz.has) { sum += su.clock_mhz.v; cnt++; }
        if (cnt) cpu.clock_cur_mhz.set(sum / cnt);
        for (auto& su : cpu.subs)
            if (su.clock_max_mhz.has && su.clock_max_mhz.v > mx) { mx = su.clock_max_mhz.v; haveMax = true; }
        if (haveMax) cpu.clock_max_mhz.set(mx);
        // /proc/cpuinfo "cpu MHz" is the same arch_freq_get_on_cpu() value, so
        // it is only a fallback where no core was excluded as idle.
        if (!cpu.clock_cur_mhz.has && idle_cores == 0) {   // fallback: /proc/cpuinfo "cpu MHz"
            ifstream f("/proc/cpuinfo");
            string line; double s2 = 0; int c2 = 0;
            while (getline(f, line)) {
                if (line.rfind("cpu MHz", 0) == 0) {
                    size_t c = line.find(':');
                    if (c != string::npos) { s2 += atof(line.c_str() + c + 1); c2++; }
                }
            }
            if (c2) cpu.clock_cur_mhz.set(s2 / c2);
        }
    }

    if (st.zen6_max_hidden) {
        SubUnit su;
        su.owner = "CPU";
        su.name  = "max clock: kernel reports a placeholder (Zen 6)";
        cpu.subs.push_back(su);
    }
    if (idle_cores > 0) {
        SubUnit su;
        su.owner = "CPU";
        su.name  = sfmt("clock: N/A on %d idle core%s (not measurable)",
                        idle_cores, idle_cores == 1 ? "" : "s");
        cpu.subs.push_back(su);
    }

    // memory
    system_mem_mib(cpu.mem_total_mib, cpu.mem_used_mib);

    // temperature
    {
        string hw = hwmon_by_name({"coretemp", "k10temp", "zenpower"});
        bool got = false;
        // Hygon: k10temp readings were judged unusable and the driver dropped
        // Hygon (08e6615c909b, Cc stable); an older kernel still binds it.
        if (st.cpu_hygon && !hw.empty()) {
            string nm;
            rd_str(hw + "/name", nm);
            if (nm == "k10temp") hw.clear();
        }
        bool pkg_invalid = false;   // coretemp: package sensor present but invalid
        if (!hw.empty()) {
            // Intel coretemp labels the package "Package id 0".  k10temp labels
            // channel 0 "Tctl" and, only on the handful of Zen 1/2 parts that
            // carry a firmware offset, channel 1 "Tdie" - prefer Tdie when it
            // exists, because Tctl on those parts is offset by up to +27 C.
            Opt tctl, tdie, pkg;
            vector<pair<string, double>> ccd;      // k10temp Tccd1..16 (0444)
            for (int i = 1; i <= 18; i++) {
                long long mv;
                string lbl;
                rd_str(hw + "/temp" + to_string(i) + "_label", lbl);
                if (!rd_ll(hw + "/temp" + to_string(i) + "_input", mv)) {
                    // Linux 7.4 (f63aaa529cbc, Cc stable): coretemp returns
                    // -ENODATA when the hardware valid bit is clear instead of
                    // a low, plausible value.  That is an answer - "no valid
                    // reading" - and no other zone is substituted for it.
                    if (lbl.find("Package") != string::npos) pkg_invalid = true;
                    continue;
                }
                if      (lbl == "Tdie")                        tdie.set(mv / 1000.0);
                else if (lbl == "Tctl")                        tctl.set(mv / 1000.0);
                else if (lbl.find("Package") != string::npos)  pkg.set(mv / 1000.0);
                else if (lbl.rfind("Tccd", 0) == 0)            ccd.push_back({lbl, mv / 1000.0});
                else if (i == 1 && !pkg.has)                   pkg.set(mv / 1000.0);
            }
            if      (tdie.has) { cpu.temp_c = tdie; got = true; }
            else if (tctl.has) { cpu.temp_c = tctl; got = true; }
            else if (pkg.has)  { cpu.temp_c = pkg;  got = true; }
            // Per-CCD die temperatures: Ryzen 7000/9000 desktop, Threadripper,
            // EPYC.  One line, so a 12-CCD part does not flood the table.
            if (!ccd.empty()) {
                string vals; int n = 0;
                for (const auto& c : ccd) {
                    if (c.second <= 0 || c.second >= 150) continue;
                    vals += sfmt(" %.0f", c.second); n++;
                }
                string line = sfmt("CCD temps (%d), C:", n) + vals;
                SubUnit su;
                su.owner = "CPU";
                su.name  = line;
                cpu.subs.push_back(su);
            }
        }
        // Upstream k10temp binds Strix Halo only from 6.18 (Ubuntu backports
        // it, 6.8.0 included); where it is missing, the SMU
        // table still carries per-core temperatures.
        if (!got && apu.core_temp_max_c.has) {
            cpu.temp_c = apu.core_temp_max_c;
            got = true;
            SubUnit su;
            su.owner = "CPU";
            su.name  = "temp: hottest core, from APU gpu_metrics";
            cpu.subs.push_back(su);
        }
        if (!got && pkg_invalid) {
            got = true;                    // stays N/A, on purpose
            SubUnit su;
            su.owner = "CPU";
            su.name  = "temp: package sensor reports no valid reading";
            cpu.subs.push_back(su);
        }
        if (!got) {
            // Zone numbering is not contiguous, and the names are platform
            // specific and inconsistently cased ("x86_pkg_temp", "CPU-therm" on
            // Jetson), so enumerate and match case-insensitively.
            //
            // Two passes, because list_dir sorts lexicographically and an Orin
            // exposes CPU-therm alongside SOC0/1/2-therm: a single pass would
            // silently return whichever zone sorted first.  A true CPU sensor
            // always wins; an SOC sensor is only a last resort and says so.
            for (int pass = 0; pass < 2 && !cpu.temp_c.has; pass++) {
                for (auto& z : list_dir("/sys/class/thermal")) {
                    if (z.rfind("thermal_zone", 0) != 0) continue;
                    string base = "/sys/class/thermal/" + z;
                    string type;
                    if (!rd_str(base + "/type", type)) continue;
                    string lower = type;
                    for (auto& c : lower) c = (char)tolower((unsigned char)c);
                    bool isCpu = lower.find("x86_pkg_temp") != string::npos ||
                                 lower.find("cpu")          != string::npos;
                    bool isSoc = lower.find("soc")          != string::npos;
                    if (pass == 0 ? !isCpu : !(isSoc && !isCpu)) continue;
                    long long mv;
                    // An offline Tegra sensor reads as a large negative value.
                    if (rd_ll(base + "/temp", mv) && mv > -200000) {
                        cpu.temp_c.set(mv / 1000.0);
                        SubUnit su;
                        su.owner = "CPU";
                        su.name  = "thermal zone '" + type + "'"
                                 + (pass ? "  (no CPU zone found)" : "");
                        cpu.subs.push_back(su);
                        break;
                    }
                }
            }
        }
    }

    // power from RAPL: package-* (+ psys fallback)
    {
        double pkg = 0, lim = 0; bool havePkg = false, haveLim = false;
        Opt psys, psysLim;
        for (auto& d : st.rapl) {
            if (d.name.rfind("package", 0) == 0) {
                if (d.watts.has)   { pkg += d.watts.v; havePkg = true; }
                if (d.limit_w.has) { lim += d.limit_w.v; haveLim = true; }
            } else if (d.name == "psys") {
                psys = d.watts; psysLim = d.limit_w;
            }
            SubUnit su;
            su.owner   = "CPU";
            su.name    = "rapl:" + d.name;
            // On AMD the powercap "core" zone is NOT all cores: the driver reads
            // MSR_AMD_CORE_ENERGY_STATUS on the package's lead CPU only, so it
            // is the energy of that ONE core.  Presenting it as core power
            // would understate a 16-core load by an order of magnitude.
            if (st.cpu_amd && d.name == "core") su.name += " (one core only)";
            if (!d.readable) su.name += "  (needs root)";
            su.power_w = d.watts;
            cpu.subs.push_back(su);
        }
        if (havePkg)                    cpu.power_w.set(pkg);
        else if (st.perf_pkg.watts.has) cpu.power_w = st.perf_pkg.watts;   // perf PMU
        else if (psys.has)              cpu.power_w = psys;
        if (haveLim)         cpu.power_limit_w.set(lim);
        else if (psysLim.has) cpu.power_limit_w = psysLim;

        for (auto& d : st.rapl) if (d.name == "psys" && d.watts.has) s.system_power_w = d.watts;  // JSON only
    }

    // ---- AMD EPYC: HSMP socket power and power LIMIT (kernel 6.16+) ----
    // AMD RAPL has no power-limit register, so on EPYC the cap was always N/A.
    // amd_hsmp_hwmon exposes per-socket power1_input and power1_cap (both
    // 0444/0644, microwatts, no root).  Socket power is used only where RAPL
    // gave nothing; the cap fills the Cap column.
    if (st.cpu_amd) {
        double pw = 0, cap = 0; int np = 0, nc = 0, sock = 0;
        for (const auto& hw : hwmons_named("amd_hsmp_hwmon")) {
            Opt p, c;
            if (rd_opt_ll(hw + "/power1_input", p, 1e-6)) { pw  += p.v; np++; }
            if (rd_opt_ll(hw + "/power1_cap",   c, 1e-6) && c.v > 0) { cap += c.v; nc++; }
            sock++;
        }
        if (sock > 0 && (np == sock || nc == sock)) {
            SubUnit su;
            su.owner = "CPU";
            su.name  = sfmt("hsmp: %d socket%s", sock, sock == 1 ? "" : "s");
            if (np == sock) su.power_w.set(pw);
            cpu.subs.push_back(su);
            if (!cpu.power_w.has && np == sock)       cpu.power_w.set(pw);
            if (!cpu.power_limit_w.has && nc == sock) cpu.power_limit_w.set(cap);
        }
    }

    // ---- AMD APU: package power WITHOUT root, from the SMU's gpu_metrics ----
    // gpu_metrics is world-readable, so on Ryzen AI 300 / Strix Halo /
    // Krackan the CPU row gets watts even where RAPL is root-only.  The row
    // takes the APU package figure (cores + GFX + NPU + SoC - the same scope as
    // Intel's RAPL package); the cores-only estimate is listed beside it.
    // On 2.1 parts (Phoenix, Hawk Point, Rembrandt) there is no package
    // field, and the cores-only sum is the most that can be said.
    if (apu.ok) {
        if (apu.apu_w.has) {
            SubUnit su;
            su.owner = "CPU"; su.name = "APU package: CPU+GPU+NPU+SoC (gpu_metrics)";
            su.power_w = apu.apu_w;
            cpu.subs.push_back(su);
            if (!cpu.power_w.has) cpu.power_w = apu.apu_w;
        }
        if (apu.cores_w.has) {
            SubUnit su;
            su.owner = "CPU"; su.name = "CPU cores only (firmware estimate, gpu_metrics)";
            su.power_w = apu.cores_w;
            cpu.subs.push_back(su);
            if (!cpu.power_w.has) cpu.power_w = apu.cores_w;
        }
        // Watts are on screen without privileges, so the "needs root" hint
        // would only be noise.
        if (cpu.power_w.has) s.power_hint.clear();
    }

    // ---- ARM CPU power: Grace ACPI power meter, or Jetson INA rails ----
    // Neither platform has RAPL, so this only ever runs when the loop above
    // found nothing.  On GB10 (DGX Spark) both probes come back empty and the
    // field stays N/A - NVIDIA has said the CPU rails are not exposed.
    if (!cpu.power_w.has) {
        string rail;
        Opt cap;
        Opt gw = grace_cpu_watts(rail, cap);
        if (gw.has) {
            cpu.power_w = gw;
            if (cap.has && !cpu.power_limit_w.has) cpu.power_limit_w = cap;
            SubUnit su;
            su.owner   = "CPU";
            su.name    = "acpi power meter" + (rail.empty() ? string() : (": " + rail));
            su.power_w = gw;
            cpu.subs.push_back(su);
        } else if (st.have_ina) {
            vector<PowerRail> rails;
            read_ina_rails(rails);
            for (const auto& r : rails) {
                SubUnit su;
                su.owner   = "CPU";
                su.name    = "rail " + r.label + rail_note(r.label);
                su.power_w = Opt(r.watts);
                cpu.subs.push_back(su);
                if (rail_domain(r.label) == RAIL_CPU && !cpu.power_w.has)
                    cpu.power_w.set(r.watts);
            }
            string what;
            Opt tot = total_rail_watts(rails, &what);
            if (tot.has) {
                SubUnit su;
                su.owner   = "CPU";
                // Only a VIN-style rail is the board input; a sum covers just
                // the rails that happen to have a monitor.
                su.name    = what;
                su.power_w = tot;
                cpu.subs.push_back(su);
            }
        }
    }

    build_core_classes(cpu);
    s.devices.push_back(cpu);

    // ------------------------------------------------------------- GPU -----
    int gidx = 0;
    for (auto& gc : st.gpus) {
        Device g;
        g.index    = gidx;
        g.type     = "GPU";
        g.name     = gc.name;
        g.driver       = gc.driver.empty() ? string("drm") : gc.driver;
        g.driver_ver   = gc.driver_ver;
        g.firmware_ver = gc.firmware_ver;
        g.bus_id       = gc.bus_id;
        g.mem_kind = gc.discrete ? "Dedicated" : "Shared";

        {
            SubUnit su;
            su.owner = "GPU" + to_string(gidx);
            su.name  = "pci " + gc.bus_id
                     + (gc.identity_only ? "" : (gc.discrete ? "  (discrete)" : "  (integrated)"));
            g.subs.push_back(su);
        }
        if (gc.identity_only) {
            // The NVIDIA kernel driver is bound but libnvidia-ml.so.1 is not
            // installed (common inside containers), so there is no interface to
            // read this card's sensors from.  Say so instead of showing a row of
            // unexplained N/As.
            SubUnit su;
            su.owner = "GPU" + to_string(gidx);
            // NVML loaded but returned no handle for this address: the GPU is
            // outside the driver's support list (pre-Turing on 590+ needs the
            // 580 legacy branch; Blackwell needs the open kernel module), or
            // this user / container may not open it.
            su.name  = st.nvml.lib.ok ? "NVML has no handle (driver branch/permission)"
                                      : "sensors need NVML - install libnvidia-ml.so.1";
            g.subs.push_back(su);
            g.driver   = "nvidia";
            g.mem_kind = NA;
            s.devices.push_back(g);
            gidx++;
            continue;
        }

        // A suspend between two samples invalidates every delta baseline: xe's
        // gtidle residency and its hwmon energy accumulator restart in D3cold,
        // and a delta across that gap read an idle GT as ~50 % busy and could
        // turn a counter reset into tens of watts.  runtime_suspended_time is
        // a PM-core attribute (no wake) and changes whenever the card slept,
        // even if it suspended and resumed entirely between two samples.
        {
            long long sus = -1;
            rd_ll(gc.dev_path + "/power/runtime_suspended_time", sus);
            bool slept = runtime_suspended(gc.dev_path) ||
                         (sus >= 0 && gc.prev_susp_ms >= 0 && sus != gc.prev_susp_ms);
            gc.prev_susp_ms = sus;
            if (slept) {
                for (auto& gt : gc.gts) gt.prev_res_ms = -1;
                gc.prev_energy_uj = -1;
                for (auto& e : gc.engines) e.primed = false;
            }
        }
        // Asleep: say so and touch nothing else - any further read would wake
        // the card and the row would then describe the monitor's own effect.
        if (runtime_suspended(gc.dev_path)) {
            SubUnit su;
            su.owner = "GPU" + to_string(gidx);
            su.name  = "runtime-suspended (not woken to read)";
            g.subs.push_back(su);
            g.mem_kind = gc.discrete ? "Dedicated" : "Shared";
            s.devices.push_back(g);
            gidx++;
            continue;
        }
        if (gc.ident_pending) {
            identify_card(gc);
            g.driver_ver = gc.driver_ver;
        }
        if (gc.is_amd && !gc.sclk_max_mhz.has) gc.sclk_max_mhz = amd_sclk_max(gc.dev_path);

        if (gc.is_amd) {
            // amdgpu reports activity directly from the SMU.  Every sensor read
            // goes through pm_runtime and returns EPERM on a suspended card, so
            // a failed read means "unavailable", never zero.
            Opt b;
            if (!gc.busy_path.empty() && rd_opt_ll(gc.busy_path, b)) g.util_pct = b;
            if (!gc.mem_busy_path.empty()) {
                Opt mb;
                if (rd_opt_ll(gc.mem_busy_path, mb)) {
                    SubUnit su;
                    su.owner = "GPU" + to_string(gidx);
                    su.name  = "memory controller busy";
                    su.util_pct = mb;
                    g.subs.push_back(su);
                }
            }
            const double B2M = 1.0 / (1024.0 * 1024.0);
            if (gc.discrete) {
                Opt vt, vu;
                if (rd_opt_ll(gc.vram_total_path, vt, B2M)) g.mem_total_mib = vt;
                if (rd_opt_ll(gc.vram_used_path,  vu, B2M)) g.mem_used_mib  = vu;
            } else if (!gc.gtt_total_path.empty()) {
                // On an APU the carveout is not the usable pool - GTT is.  The
                // two are separate pools and are never added together; the
                // carveout gets its own line so neither is hidden.
                // Whichever pool is larger takes the row: normally GTT (half of
                // RAM by default), but a Strix Halo set up with a 64-96 GiB
                // carveout does its real work in the carveout.
                Opt gt, gu, vt, vu;
                rd_opt_ll(gc.gtt_total_path, gt, B2M);
                rd_opt_ll(gc.gtt_used_path,  gu, B2M);
                if (!gc.vram_total_path.empty()) {
                    rd_opt_ll(gc.vram_total_path, vt, B2M);
                    rd_opt_ll(gc.vram_used_path,  vu, B2M);
                }
                bool carveMain = vt.has && vt.v > 0 && (!gt.has || vt.v > gt.v);
                const Opt& mt = carveMain ? vt : gt;
                const Opt& mu = carveMain ? vu : gu;
                const Opt& ot = carveMain ? gt : vt;
                const Opt& ou = carveMain ? gu : vu;
                g.mem_total_mib = mt;
                g.mem_used_mib  = mu;
                g.mem_kind = carveMain ? "Carveout" : "GTT";
                if (ot.has && ot.v > 0) {
                    const char* other = carveMain ? "GTT" : "VRAM carveout";
                    SubUnit su;
                    su.owner = "GPU" + to_string(gidx);
                    su.name  = ou.has ? sfmt("%s %.0f / %.0f MiB (separate pool)", other, ou.v, ot.v)
                                      : sfmt("%s %.0f MiB (separate pool)", other, ot.v);
                    g.subs.push_back(su);
                }
            }
            if (gc.sclk_max_mhz.has) g.clock_max_mhz = gc.sclk_max_mhz;
            if (!gc.hwmon.empty()) {
                Opt f;
                if (rd_opt_ll(gc.hwmon + "/freq1_input", f, 1e-6) && f.v > 0) g.clock_cur_mhz = f;
                // RDNA4 exposes only power1_average (1 W steps); older boards
                // only power1_input.  On an APU either one is the SOCKET power -
                // CPU + GPU + NPU (the amdgpu hwmon ABI: "On APUs this includes
                // the CPU") - so there it is shown as a socket line and the GPU
                // row takes the GFX-only figure from gpu_metrics, or N/A.
                Opt p;
                bool haveP = (rd_opt_ll(gc.hwmon + "/power1_average", p, 1e-6) && p.v > 0) ||
                             (rd_opt_ll(gc.hwmon + "/power1_input",   p, 1e-6) && p.v > 0);
                Opt cap;
                bool haveCap = rd_opt_ll(gc.hwmon + "/power1_cap", cap, 1e-6) && cap.v > 0;
                if (gc.discrete) {
                    if (haveP)   g.power_w       = p;
                    if (haveCap) g.power_limit_w = cap;
                } else {
                    if (apu.gfx_w.has && apuCard == &gc) {
                        g.power_w = apu.gfx_w;
                        SubUnit su;
                        su.owner = "GPU" + to_string(gidx);
                        su.name  = "power: GFX only (gpu_metrics)";
                        su.power_w = apu.gfx_w;
                        g.subs.push_back(su);
                    }
                    if (haveP && apuCard == &gc && apu.socket_u16) {
                        // gpu_metrics 2.1 parts (Phoenix, Hawk Point, Rembrandt,
                        // Raphael / Granite Ridge) carry socket power as a u16 in
                        // mW, so anything above 65.5 W wraps to a small, plausible
                        // number - an 8700G at 80 W would read 14 W.
                        SubUnit su;
                        su.owner = "GPU" + to_string(gidx);
                        su.name  = "socket power: firmware field wraps at 65.5 W - not shown";
                        g.subs.push_back(su);
                    } else if (haveP) {
                        SubUnit su;
                        su.owner = "GPU" + to_string(gidx);
                        su.name  = "socket power, PPT (not the GPU alone)";
                        su.power_w = p;
                        g.subs.push_back(su);
                    }
                    if (haveCap) {
                        SubUnit su;
                        su.owner = "GPU" + to_string(gidx);
                        su.name  = "socket power limit (PPT)";
                        su.power_w = cap;
                        g.subs.push_back(su);
                    }
                    if (!g.power_w.has) {
                        SubUnit su;
                        su.owner = "GPU" + to_string(gidx);
                        su.name  = "power: APU reports socket power only";
                        g.subs.push_back(su);
                    }
                }
                Opt dflt;
                if (gc.discrete &&
                    rd_opt_ll(gc.hwmon + "/power1_cap_default", dflt, 1e-6) && dflt.v > 0) {
                    if (!g.power_limit_w.has) g.power_limit_w = dflt;
                    SubUnit su;
                    su.owner = "GPU" + to_string(gidx);
                    su.name  = "board default power cap";
                    su.power_w = dflt;
                    g.subs.push_back(su);
                }
                // temp1/2/3 are edge/junction/mem, and the mapping is not fixed
                // across ASICs - read the labels instead of assuming.
                for (int i = 1; i <= 4; i++) {
                    Opt tc;
                    if (!rd_opt_ll(gc.hwmon + "/temp" + to_string(i) + "_input", tc, 1e-3)) continue;
                    string lbl;
                    rd_str(gc.hwmon + "/temp" + to_string(i) + "_label", lbl);
                    if (lbl.empty() || lbl == "edge") { if (!g.temp_c.has) g.temp_c = tc; }
                    if (!lbl.empty() && lbl != "edge") {
                        SubUnit su;
                        su.owner = "GPU" + to_string(gidx);
                        su.name  = "temp " + lbl + sfmt(" %.0fC", tc.v);
                        g.subs.push_back(su);
                    }
                }
                Opt fan;
                if (rd_opt_ll(gc.hwmon + "/fan1_input", fan) && fan.v > 0) {
                    SubUnit su;
                    su.owner = "GPU" + to_string(gidx);
                    Opt fmax;
                    su.name  = rd_opt_ll(gc.hwmon + "/fan1_max", fmax) && fmax.v > 0
                             ? sfmt("fan %.0f RPM (max %.0f)", fan.v, fmax.v)
                             : sfmt("fan %.0f RPM", fan.v);
                    g.subs.push_back(su);
                }
            }
            // pcie_bw: "<rx packets> <tx packets> <max payload bytes>" counted over
            // the LAST SECOND (amdgpu_pm.c DOC: pcie_bw) - the driver resets the
            // counters and sleeps for one second inside the read.  It is not a
            // since-boot counter, so two reads must not be subtracted.  Packets x
            // max payload is an upper bound, and the label says so.
            if (!gc.pcie_bw_path.empty()) {
                ifstream f(gc.pcie_bw_path);
                long long rx = 0, tx = 0, mps = 0;
                if (f >> rx >> tx >> mps && mps > 0 && rx >= 0 && tx >= 0) {
                    double mb = ((double)rx + (double)tx) * (double)mps / (1024.0 * 1024.0);
                    SubUnit su;
                    su.owner = "GPU" + to_string(gidx);
                    su.name  = sfmt("pcie bandwidth <= %.0f MiB/s (last 1 s)", mb);
                    g.subs.push_back(su);
                }
            }
            {
                string lvl;
                if (rd_str(gc.dev_path + "/power_dpm_force_performance_level", lvl) && !lvl.empty()) {
                    SubUnit su;
                    su.owner = "GPU" + to_string(gidx);
                    su.name  = "performance level: " + lvl;
                    g.subs.push_back(su);
                }
            }
            // ---- more world-readable amdgpu detail (all 0444 / 0644) ----
            {
                auto add = [&](const string& name, Opt util = Opt(), Opt clk = Opt(), Opt pw = Opt()) {
                    SubUnit su; su.owner = "GPU" + to_string(gidx); su.name = name;
                    su.util_pct = util; su.clock_mhz = clk; su.power_w = pw;
                    g.subs.push_back(su);
                };
                string vb;
                if (rd_str(gc.dev_path + "/vbios_version", vb) && !vb.empty() && g.firmware_ver.empty())
                    g.firmware_ver = "VBIOS " + vb;
                // Video engine (VCN) busy: GC 11.5 (Strix Halo) and GC 12 (RDNA4).
                Opt vcn;
                if (rd_opt_ll(gc.dev_path + "/vcn_busy_percent", vcn) && vcn.v >= 0 && vcn.v <= 100)
                    add("engine vcn (video)", vcn);
                if (!gc.hwmon.empty()) {
                    // Memory clock (Hz) and core voltage (mV).
                    Opt mclk;
                    if (rd_opt_ll(gc.hwmon + "/freq2_input", mclk, 1e-6) && mclk.v > 0) {
                        string lbl = "memory clock";
                        rd_str(gc.hwmon + "/freq2_label", lbl);
                        add(lbl == "mclk" ? "memory clock" : lbl, Opt(), mclk);
                    }
                    Opt mv;
                    if (rd_opt_ll(gc.hwmon + "/in0_input", mv) && mv.v > 0 && mv.v < 2000)
                        add(sfmt("core voltage (vddgfx) %.0f mV", mv.v));
                    // Board power-limit range: the cap the user may set, default
                    // shown separately above.  Discrete boards only - on an APU
                    // the driver hides these (and power1 is the socket).
                    Opt cmin, cmax;
                    if (gc.discrete &&
                        rd_opt_ll(gc.hwmon + "/power1_cap_min", cmin, 1e-6) &&
                        rd_opt_ll(gc.hwmon + "/power1_cap_max", cmax, 1e-6) && cmax.v > 0)
                        add(sfmt("power limit range %.0f-%.0f W", cmin.v, cmax.v));
                }
                // Current PCIe link: the '*' line of pp_dpm_pcie (the PCI
                // current_link_speed file can describe the board's internal
                // switch, not the slot).
                if (gc.discrete) {
                    ifstream f(xr(gc.dev_path + "/pp_dpm_pcie"));
                    string line;
                    while (getline(f, line))
                        if (line.find('*') != string::npos) {
                            size_t c = line.find(':');
                            string t = trim(line.substr(c == string::npos ? 0 : c + 1));
                            if (!t.empty() && t.back() == '*') t = trim(t.substr(0, t.size() - 1));
                            // "32.0GT/s, x16 2250Mhz": speed and width only; the
                            // trailing figure is the link controller clock.
                            size_t comma = t.find(',');
                            if (comma != string::npos) {
                                string sp = trim(t.substr(0, comma)), rest = trim(t.substr(comma + 1));
                                size_t sp2 = rest.find(' ');
                                t = sp + " " + (sp2 == string::npos ? rest : rest.substr(0, sp2));
                            }
                            if (!t.empty()) add("pcie link " + t);
                            break;
                        }
                }
                string vendor;
                if (gc.discrete && rd_str(gc.dev_path + "/mem_info_vram_vendor", vendor) && !vendor.empty())
                    add("vram vendor: " + vendor);
            }
            s.devices.push_back(g);
            gidx++;
            continue;                      // skip the Intel GT / VRAM-ioctl path
        }

        // Per-engine busy from the DRM perf PMU - the intel_gpu_top view.
        for (auto& e : gc.engines) {
            e.sample();
            if (!e.busy_pct.has) continue;
            SubUnit su;
            su.owner    = "GPU" + to_string(gidx);
            su.name     = "engine " + e.label;
            su.util_pct = e.busy_pct;
            g.subs.push_back(su);
        }

        // xe engine events hold GT forcewake (see discover_xe_engines), so
        // while they are open C6 residency says nothing: each GT's figure is
        // then the busiest engine on it, and the card's the busiest overall.
        bool xeHeld = false;
        for (const auto& e : gc.engines) if (e.fd_total >= 0) { xeHeld = true; break; }
        if (xeHeld) {
            SubUnit su;
            su.owner = "GPU" + to_string(gidx);
            su.name  = "util: busiest engine (PMU keeps GT out of C6)";
            g.subs.push_back(su);
        }

        int64_t t = now_ns_mono();
        double bestUtil = -1, actSum = 0, maxSum = 0;
        int actCnt = 0, maxCnt = 0;
        for (auto& gt : gc.gts) {
            SubUnit su;
            su.owner = "GPU" + to_string(gidx);
            su.name  = gt.label;
            if (xeHeld) {
                size_t k = gt.label.rfind("gt");
                int id = k == string::npos ? -1 : atoi(gt.label.c_str() + k + 2);
                double m = -1;
                for (const auto& e : gc.engines)
                    if (e.gt == id && e.busy_pct.has && e.busy_pct.v > m) m = e.busy_pct.v;
                if (m >= 0) {
                    su.util_pct.set(m);
                    if (m > bestUtil) bestUtil = m;
                }
            }
            long long res;
            if (rd_ll(gt.residency_path, res)) {
                if (gt.prev_res_ms >= 0 && !xeHeld) {
                    double dwall = (t - gt.prev_t_ns) / 1e6;   // ms
                    double dres  = (double)(res - gt.prev_res_ms);
                    if (dwall > 0) {
                        double idle = 100.0 * dres / dwall;
                        if (idle < 0)   idle = 0;
                        if (idle > 100) idle = 100;
                        double busy = 100.0 - idle;
                        su.util_pct.set(busy);
                        if (busy > bestUtil) bestUtil = busy;
                    }
                }
                gt.prev_res_ms = res;
                gt.prev_t_ns   = t;
            }
            // act_freq is the measured clock and reads 0 while the GT is
            // gated.  cur_freq is only what GuC REQUESTED, so falling back to
            // it for a gated GT printed a clock nothing was running at - the
            // GPU twin of the stale idle-CPU clock.  Gated means N/A.
            Opt f;
            if (!gt.freq_act_path.empty() && rd_opt_ll(gt.freq_act_path, f) && f.v > 0)
                su.clock_mhz = f;
            Opt fm;
            if (!gt.freq_max_path.empty()) rd_opt_ll(gt.freq_max_path, fm);
            // The row describes the primary GT (gt0, the render/compute GT;
            // list order puts it first).  Averaging it with the media GT mixed
            // two unrelated clock domains into a number neither runs at.
            if (&gt == &gc.gts.front()) {
                if (su.clock_mhz.has) { actSum = su.clock_mhz.v; actCnt = 1; }
                if (fm.has)           { maxSum = fm.v;           maxCnt = 1; }
            }
            g.subs.push_back(su);
        }
        if (bestUtil >= 0) g.util_pct.set(bestUtil);
        if (actCnt) g.clock_cur_mhz.set(actSum);
        if (maxCnt) g.clock_max_mhz.set(maxSum);

        // ---- VRAM ----
        // Mainline exposes no sysfs path for Intel VRAM, so this is a query
        // ioctl on the render node.  Total needs no privileges; "used" is
        // gated on CAP_PERFMON in both xe and i915.
        {
            VramInfo vi;
            if (gc.driver == "xe" || gc.driver == "i915") vi = query_vram(gc.render_node, gc.driver);
            if (vi.total_mib.has) g.mem_total_mib = vi.total_mib;
            if (vi.used_mib.has)  g.mem_used_mib  = vi.used_mib;
            if (!vi.total_mib.has && !gc.vram_total_path.empty()) {
                Opt vt, vu;   // non-Intel drivers that do publish sysfs
                if (rd_opt_ll(gc.vram_total_path, vt, 1.0 / (1024.0 * 1024.0))) g.mem_total_mib = vt;
                if (!gc.vram_used_path.empty() &&
                    rd_opt_ll(gc.vram_used_path, vu, 1.0 / (1024.0 * 1024.0)))  g.mem_used_mib = vu;
            }
            if (vi.total_mib.has && !vi.used_privileged) {
                SubUnit su;
                su.owner = "GPU" + to_string(gidx);
                su.name  = "VRAM used needs CAP_PERFMON - run as root";
                g.subs.push_back(su);
            }
        }

        // power / temp from the card's own hwmon (dGPU), else RAPL "uncore" (iGPU)
        bool gotPower = false;
        if (!gc.hwmon.empty()) {
            Opt p;
            if (rd_opt_ll(gc.hwmon + "/power1_average", p, 1e-6)) { g.power_w = p; gotPower = true; }
            // Both attributes are MICROwatts per the hwmon ABI - power1_input is
            // not milliwatts, and treating it as such reported a 220 W card at
            // 220000 W on any driver that implements _input but not _average.
            else if (rd_opt_ll(gc.hwmon + "/power1_input", p, 1e-6)) { g.power_w = p; gotPower = true; }
            else if (!gc.energy_path.empty()) {
                // xe registers no power*_input at all - energy is its power
                // source: energy1 = card (Battlemage), energy2 = package (the
                // only channel on DG2 under xe).  The sub-unit says which.
                long long uj;
                if (rd_ll(gc.energy_path, uj)) {
                    int64_t tn = now_ns_mono();
                    if (gc.prev_energy_uj >= 0) {
                        double dt = (tn - gc.prev_energy_t) / 1e9;
                        long long du = uj - gc.prev_energy_uj;
                        double w = dt > 0 ? (du / 1e6) / dt : -1;
                        // xe returns 0 when its telemetry read fails, and keeps a
                        // 32-bit accumulator with no reset handling: a 0 after a
                        // non-zero reading, or an implausible jump, is not power.
                        bool glitch = (uj == 0 && gc.prev_energy_uj > 0) || w > 1500.0;
                        if (dt > 0 && du >= 0 && !glitch) { g.power_w.set(w); gotPower = true; }
                        // A glitch must not become the baseline either, or the
                        // next delta spans the whole accumulated counter.
                        if (glitch) uj = -1;
                    }
                    gc.prev_energy_uj = uj;
                    gc.prev_energy_t  = tn;
                }
                if (gotPower && gc.energy_path.find("energy2") != string::npos) {
                    SubUnit su;
                    su.owner = "GPU" + to_string(gidx);
                    su.name  = "power: package channel (no card channel)";
                    g.subs.push_back(su);
                }
            }
            // hwmon semantics (drivers/gpu/drm/xe/xe_hwmon.c):
            //   power1_max        card sustained PL1  <- this is the TBP "Cap"
            //                     a read of 0 means PL1 is DISABLED, not 0 W
            //   power1_cap        card burst PL2
            //   power1_rated_max  nameplate TDP (hidden on Battlemage)
            //   power1_crit       I1 overcurrent protection point - an unrelated
            //                     quantity, often ~2x PL1.  Never use it as the cap.
            Opt lim;
            if      (rd_opt_ll(gc.hwmon + "/power1_max",       lim, 1e-6) && lim.v > 0) g.power_limit_w = lim;
            else if (rd_opt_ll(gc.hwmon + "/power1_rated_max", lim, 1e-6) && lim.v > 0) g.power_limit_w = lim;
            else if (rd_opt_ll(gc.hwmon + "/power1_cap",       lim, 1e-6) && lim.v > 0) g.power_limit_w = lim;
            // xe 6.17 - 7.4-rc5 (fixed by 6126421f7b24): when the boot-time
            // power-unit read fails, Battlemage / Crescent Island report every
            // power limit 8x too high.  A limit above the board's rated max -
            // or above 1 kW where that file is hidden - is that bug, not a
            // setting, and is dropped.
            Opt rated;
            rd_opt_ll(gc.hwmon + "/power1_rated_max", rated, 1e-6);
            auto implausible = [&](double w) {
                return (rated.has && rated.v > 0) ? (w > rated.v * 1.5) : (w > 1000.0);
            };
            if (g.power_limit_w.has && implausible(g.power_limit_w.v)) {
                g.power_limit_w = Opt();
                SubUnit su;
                su.owner = "GPU" + to_string(gidx);
                su.name  = "power limit: implausible (xe unit bug before 7.4) - not shown";
                g.subs.push_back(su);
            }
            for (auto& kv : { make_pair("power1_rated_max", string("board rated max")),
                              make_pair("power1_cap",        string("PL2 burst limit")),
                              make_pair("power1_crit",       string("I1 critical protection")) }) {
                Opt v;
                if (!rd_opt_ll(gc.hwmon + "/" + kv.first, v, 1e-6) || v.v <= 0) continue;
                if (kv.first != string("power1_rated_max") && implausible(kv.first == string("power1_crit") ? v.v / 2 : v.v)) continue;
                SubUnit su;
                su.owner   = "GPU" + to_string(gidx);
                su.name    = kv.second;
                su.power_w = v;
                g.subs.push_back(su);
            }
            // Match temperatures by label.  Battlemage on xe has no temp1 at
            // all: temp2 is "pkg", temp3 "vram" (6.15+), temp4+ per-channel
            // memory sensors (7.0+).  "pkg" is the row value; the rest are
            // listed.  Unlabelled drivers fall back to the first sensor.
            {
                Opt first, pkg;
                for (int i = 1; i <= 24; i++) {        // xe: 1 + 4 + 16 vram channels
                    Opt tc;
                    string ti = gc.hwmon + "/temp" + to_string(i);
                    if (!rd_opt_ll(ti + "_input", tc, 1e-3)) continue;
                    string lbl;
                    rd_str(ti + "_label", lbl);
                    // A sensor that reads 0 C or below is invalid (BMG reports
                    // 0 for absent channels).  The memory-controller sensor is
                    // only trustworthy from 7.4 (four decode fixes in -rc3).
                    if (tc.v <= 0) continue;
                    if (!first.has) first = tc;
                    if (lbl == "pkg" || lbl == "package") { if (!pkg.has) pkg = tc; continue; }
                    if (lbl == "mctrl" && !kernel_at_least(7, 4)) continue;
                    if (!lbl.empty()) {
                        SubUnit su;
                        su.owner = "GPU" + to_string(gidx);
                        su.name  = "temp " + lbl + sfmt(" %.0fC", tc.v);
                        g.subs.push_back(su);
                    }
                }
                g.temp_c = pkg.has ? pkg : first;
            }
            for (int i = 1; i <= 3; i++) {            // BMG boards: up to 3 fans (6.16+)
                Opt fan;
                if (!rd_opt_ll(gc.hwmon + "/fan" + to_string(i) + "_input", fan) || fan.v <= 0) continue;
                SubUnit su;
                su.owner = "GPU" + to_string(gidx);
                su.name  = sfmt("fan%d %.0f RPM", i, fan.v);
                g.subs.push_back(su);
            }
        }
        // Some builds register the GT sensor as a top-level hwmon named after
        // the driver rather than hanging it off the PCI device.
        // Guarded hard: on a Panther Lake + Arc machine both cards are "xe",
        // and a name-only match would hand the iGPU the dGPU's temperature and
        // power.  i915/xe register hwmon for discrete cards only, and a hwmon
        // whose device link names another card is never borrowed.
        if (!g.temp_c.has && gc.discrete) {
            string hw = hwmon_by_name({ gc.driver, "i915", "xe" });
            string owner = hw.empty() ? string() : read_link_base(hw + "/device");
            if (!owner.empty() && owner != gc.bus_id) hw.clear();
            if (!hw.empty()) {
                Opt tc;
                for (int i = 1; i <= 4 && !g.temp_c.has; i++)
                    if (rd_opt_ll(hw + "/temp" + to_string(i) + "_input", tc, 1e-3)) g.temp_c = tc;
                Opt p;
                if (!gotPower && rd_opt_ll(hw + "/power1_average", p, 1e-6)) { g.power_w = p; gotPower = true; }
            }
        }
        if (!gotPower && !gc.discrete) {
            // Integrated GPUs only: RAPL uncore is the iGPU's power plane, so a
            // dGPU whose own reading failed must stay N/A, not take the iGPU's.
            // i915/xe hwmon is dGPU-only (both drivers return early for !IS_DGFX),
            // so an integrated GPU's power comes from the RAPL "uncore" domain
            // (PP1), which is exactly the graphics power plane.  Its own PL1
            // constraint is world-readable even when energy_uj is not.
            for (auto& d : st.rapl) {
                if (d.name != "uncore") continue;
                if (d.watts.has)   g.power_w       = d.watts;
                if (d.limit_w.has) g.power_limit_w = d.limit_w;
                gotPower = g.power_w.has;
                break;
            }
            if (!g.power_w.has && st.perf_gpu.watts.has) {
                g.power_w = st.perf_gpu.watts;      // perf PMU, no root needed
                gotPower  = true;
            }
        }
        // Explain, rather than silently N/A, why an iGPU has no sensors.
        if (!gc.discrete) {
            if (!g.temp_c.has) {
                SubUnit su;
                su.owner = "GPU" + to_string(gidx);
                su.name  = "no temp sensor (integrated GPU; see CPU temp)";
                g.subs.push_back(su);
            }
            if (!g.power_w.has) {
                SubUnit su;
                su.owner = "GPU" + to_string(gidx);
                su.name  = g_rapl_blocked
                         ? "power: RAPL uncore domain needs root"
                         : "power: no RAPL uncore domain on this CPU";
                g.subs.push_back(su);
            }
        }

        s.devices.push_back(g);
        gidx++;
    }

    // ---- NVIDIA, via NVML: GeForce / RTX / datacenter / DGX Spark / Jetson Thor ----
    for (auto& ng : st.nvml.gpus) {
        Device g;
        nvml_fill_device(st.nvml, ng, g, gidx);
        // Jetson Thor: NVML on JetPack 7 reports power, temperature and clocks
        // as "Not supported for Jetson" (Thor developer guide r39.2.1).  The
        // same quantities exist in sysfs: GPC devfreq (Hz) and the module's
        // INA3221 channel VDD_GPU, documented as "power consumed by GPU".
        // Used only where NVML left the field empty.
        unsigned did = ng.pci_dev_id >> 16;
        if ((did == 0x2b00 || did == 0x3400) && tegra_is_thor()) {
            const string df = "/sys/class/devfreq/gpu-gpc-0";
            if (!g.clock_cur_mhz.has) rd_opt_ll(df + "/cur_freq", g.clock_cur_mhz, 1e-6);
            if (!g.clock_max_mhz.has) rd_opt_ll(df + "/max_freq", g.clock_max_mhz, 1e-6);
            if (!g.power_w.has && st.have_ina) {
                vector<PowerRail> rails;
                read_ina_rails(rails);
                for (const auto& r : rails)
                    if (r.label == "VDD_GPU") {
                        g.power_w.set(r.watts);
                        SubUnit su;
                        su.owner   = "GPU" + to_string(gidx);
                        su.name    = "power: VDD_GPU rail (NVML has none on Jetson)";
                        su.power_w = g.power_w;
                        g.subs.push_back(su);
                        break;
                    }
            }
        }
        s.devices.push_back(g);
        gidx++;
    }

    // ---- Jetson Orin: nvgpu on host1x, no NVML, no DRM ----
    if (st.tegra.present) {
        Device g;
        g.index    = gidx;
        g.type     = "GPU";
        g.name     = st.tegra.name;
        g.driver   = "nvgpu";
        g.bus_id   = NA;
        g.mem_kind = "Shared";              // Tegra shares the LPDDR pool with the CPU
        {
            long long permille;
            // NVIDIA confirmed this node is 10 x percentage, not a percentage.
            if (!st.tegra.load_path.empty() && rd_ll(st.tegra.load_path, permille)) {
                double p = permille / 10.0;
                g.util_pct.set(p < 0 ? 0 : (p > 100 ? 100 : p));
            }
        }
        rd_opt_ll(st.tegra.devfreq + "/cur_freq", g.clock_cur_mhz, 1e-6);   // Hz -> MHz
        rd_opt_ll(st.tegra.devfreq + "/max_freq", g.clock_max_mhz, 1e-6);
        // Tegra has no VRAM: the GPU and the CPU share one LPDDR pool, so this
        // row reports the same figures the CPU row does, from the same read.
        {
            Opt total, used;
            system_mem_mib(total, used);
            g.mem_total_mib = total;
            g.mem_used_mib  = used;
            SubUnit su;
            su.owner = "GPU" + to_string(gidx);
            su.name  = "unified memory: shared with the CPU";
            g.subs.push_back(su);
        }
        {
            string gov;
            if (rd_str(st.tegra.devfreq + "/governor", gov) && !gov.empty()) {
                SubUnit su;
                su.owner = "GPU" + to_string(gidx);
                su.name  = "devfreq governor: " + gov;
                g.subs.push_back(su);
            }
        }
        // GPU-rail power, when the carrier board has a monitor for it.
        if (st.have_ina) {
            vector<PowerRail> rails;
            read_ina_rails(rails);
            for (const auto& r : rails) {
                RailDomain dom = rail_domain(r.label);
                bool shared = dom == RAIL_OTHER && rail_mentions(r.label, "GPU");
                if (dom != RAIL_GPU && !shared) continue;
                SubUnit su;
                su.owner   = "GPU" + to_string(gidx);
                su.name    = "rail " + r.label + rail_note(r.label);
                su.power_w = Opt(r.watts);
                g.subs.push_back(su);
                // First GPU-only rail wins; a rail shared with the CPU is shown
                // but never claimed as the GPU's draw.
                if (dom == RAIL_GPU && !g.power_w.has) g.power_w.set(r.watts);
            }
        }
        // GPU-therm, if the platform names a zone that way.
        for (auto& z : list_dir("/sys/class/thermal")) {
            if (z.rfind("thermal_zone", 0) != 0) continue;
            string type;
            string zp = "/sys/class/thermal/" + z;
            if (!rd_str(zp + "/type", type)) continue;
            if (type.find("GPU") == string::npos && type.find("gpu") == string::npos) continue;
            long long milli;
            if (rd_ll(zp + "/temp", milli) && milli > -200000) g.temp_c.set(milli / 1000.0);
            break;
        }
        s.devices.push_back(g);
        gidx++;
    }

    // ------------------------------------------------------------- NPU -----
    int nidx = 0;
    for (auto& nd : st.npus) {
        Device n;
        n.index    = nidx;
        n.type     = "NPU";
        n.name     = nd.name;
        n.driver       = nd.driver;
        n.driver_ver   = nd.driver_ver;
        n.firmware_ver = nd.firmware_ver;
        n.bus_id       = nd.bus_id;
        n.mem_kind     = "Shared";
        if (nd.core_clock_mhz.has) n.clock_max_mhz = nd.core_clock_mhz;

        if (!nd.busy_path.empty()) {
            long long busy;
            if (rd_ll(nd.busy_path, busy)) {
                int64_t t = now_ns_mono();
                if (nd.prev_busy_us >= 0) {
                    double dwall_us = (t - nd.prev_t_ns) / 1e3;
                    double dbusy    = (double)(busy - nd.prev_busy_us);
                    if (dwall_us > 0) {
                        double p = 100.0 * dbusy / dwall_us;
                        if (p < 0) p = 0;
                        if (p > 100) p = 100;
                        n.util_pct.set(p);
                    }
                }
                nd.prev_busy_us = busy;
                nd.prev_t_ns    = t;
            }
        }
        // Fallback for kernels without npu_busy_time_us (< 6.11): runtime-PM
        // active time, in milliseconds.  Coarser - it counts "device resumed",
        // not "jobs executing" - so it is only used when the precise counter
        // is missing, and the sub-unit row says which source was used.
        bool used_rt = false;
        if (!n.util_pct.has && !nd.rt_active_path.empty()) {
            long long ms;
            if (rd_ll(nd.rt_active_path, ms)) {
                int64_t t = now_ns_mono();
                if (nd.prev_rt_ms >= 0) {
                    double dwall_ms = (t - nd.prev_rt_t_ns) / 1e6;
                    double dactive  = (double)(ms - nd.prev_rt_ms);
                    if (dwall_ms > 0) {
                        double p = 100.0 * dactive / dwall_ms;
                        if (p < 0) p = 0;
                        if (p > 100) p = 100;
                        n.util_pct.set(p);
                        used_rt = true;
                    }
                }
                nd.prev_rt_ms   = ms;
                nd.prev_rt_t_ns = t;
            }
        }
        {   // runtime power state, e.g. "active" / "suspended"
            string rs;
            if (rd_str(nd.dev_path + "/power/runtime_status", rs) && !rs.empty()) {
                SubUnit ps;
                ps.owner = "NPU" + to_string(nidx);
                ps.name  = "runtime_status: " + rs;
                n.subs.push_back(ps);
            }
        }
        // ---- frequency (ivpu_sysfs.c) ----
        //   (7.2 moved the hw_* attributes and current_freq under device/freq/)
        //   npu_current_frequency_mhz / current_freq : MHz, reads 0 while idle
        //   npu_max_frequency_mhz / hw_max_freq      : MHz
        //   hw_min_freq, hw_efficient_freq           : MHz, informational
        {
            auto rd_any = [&](std::initializer_list<const char*> names, Opt& out) {
                for (const char* c : names)
                    if (rd_opt_ll(nd.path + "/" + c, out) || rd_opt_ll(nd.dev_path + "/" + c, out))
                        return true;
                return false;
            };
            Opt f;
            if (rd_any({"npu_current_frequency_mhz", "freq/current_freq", "current_freq"}, f)) n.clock_cur_mhz = f;
            Opt fmax;
            if (rd_any({"npu_max_frequency_mhz", "freq/hw_max_freq", "hw_max_freq"}, fmax) && fmax.v > 0) n.clock_max_mhz = fmax;
            Opt fmin, feff;
            if (rd_any({"freq/hw_min_freq", "hw_min_freq"}, fmin) && fmin.v > 0) {
                SubUnit su; su.owner = "NPU" + to_string(nidx);
                su.name = "hw min frequency"; su.clock_mhz = fmin; n.subs.push_back(su);
            }
            if (rd_any({"freq/hw_efficient_freq", "hw_efficient_freq"}, feff) && feff.v > 0) {
                SubUnit su; su.owner = "NPU" + to_string(nidx);
                su.name = "hw efficient frequency"; su.clock_mhz = feff; n.subs.push_back(su);
            }
        }
        // ---- memory: npu_memory_utilization is bytes resident in NPU BOs ----
        {
            Opt mem;
            if (rd_opt_ll(nd.path + "/npu_memory_utilization", mem, 1.0 / (1024.0 * 1024.0)) ||
                rd_opt_ll(nd.dev_path + "/npu_memory_utilization", mem, 1.0 / (1024.0 * 1024.0))) {
                n.mem_used_mib = mem;      // total stays N/A: the NPU shares system RAM
            }
        }
        {
            string sm;
            if (rd_str(nd.path + "/sched_mode", sm) || rd_str(nd.dev_path + "/sched_mode", sm)) {
                SubUnit su; su.owner = "NPU" + to_string(nidx);
                su.name = "scheduler: " + sm + (sm == "HW" ? " (firmware)" : " (kernel)");
                n.subs.push_back(su);
            }
        }
        if (!nd.hwmon.empty()) {
            Opt p;
            if (rd_opt_ll(nd.hwmon + "/power1_average", p, 1e-6)) n.power_w = p;
            Opt lim;
            if (rd_opt_ll(nd.hwmon + "/power1_max", lim, 1e-6) && lim.v > 0) n.power_limit_w = lim;
            Opt tc;
            if (rd_opt_ll(nd.hwmon + "/temp1_input", tc, 1e-3)) n.temp_c = tc;
            Opt fr;
            if (!n.clock_cur_mhz.has && rd_opt_ll(nd.hwmon + "/freq1_input", fr, 1e-6)) n.clock_cur_mhz = fr;
        }
        bool from_metrics = false;
        Opt  npu_target_mhz;
        if (nd.driver == "amdxdna") {
            // The APU's SMU table carries the NPU's per-column activity, its
            // power and its clock, readable without waking the NPU (the
            // amdxdna sensor ioctl resumes it on every call).
            if (apu.ok) {
                // Beats the runtime-PM proxy, which only says "resumed".
                if (apu.npu_util_pct.has && (!n.util_pct.has || used_rt)) {
                    n.util_pct = apu.npu_util_pct; from_metrics = true; used_rt = false;
                }
                if (!n.power_w.has  && apu.ipu_w.has)        n.power_w  = apu.ipu_w;
                // A time-filtered TARGET clock, not a measurement: it goes on
                // the sub-unit line with that label, never in the row's
                // "Clk Cur" column.
                if (apu.ipu_clk_mhz.has && from_metrics && n.util_pct.v > 0)
                    npu_target_mhz = apu.ipu_clk_mhz;
            }
            // gpu_metrics 3.0 exists on Ryzen AI 300 and later; SMU 15 parts
            // publish the table but leave the NPU fields unfilled.
            const char* why = apu.ok ? "not in this APU's gpu_metrics"
                                     : "needs APU gpu_metrics 3.0 (Ryzen AI 300+)";
            if (!n.util_pct.has) {
                SubUnit su;
                su.owner = "NPU" + to_string(nidx);
                su.name  = string("utilization: ") + why;
                n.subs.push_back(su);
            }
            if (!n.power_w.has) {
                SubUnit su;
                su.owner = "NPU" + to_string(nidx);
                su.name  = string("power: ") + why;
                n.subs.push_back(su);
            }
        }
        if (!n.power_w.has && nd.driver != "amdxdna") {
            // Verified against drivers/accel/ivpu (v6.12..master): the driver
            // registers no hwmon and exposes no energy attribute, and RAPL has
            // no NPU domain - its enum is package/core/uncore/dram/psys only.
            // package and psys do include the NPU but cannot be decomposed.
            SubUnit su;
            su.owner = "NPU" + to_string(nidx);
            su.name  = "power: no NPU energy counter, in driver or RAPL";
            n.subs.push_back(su);
        }
        SubUnit su;
        su.owner = "NPU" + to_string(nidx);
        su.name  = nd.node + (from_metrics ? (npu_target_mhz.has ? " (APU gpu_metrics; target clock)"
                                                                 : " (APU gpu_metrics)")
                            : used_rt ? " (via runtime_active_time)"
                            : nd.driver == "amdxdna" ? string()
                            : nd.busy_path.empty() ? " (no busy counter; needs kernel 6.11+)"
                            : " (npu_busy_time_us)");
        su.util_pct  = n.util_pct;
        su.clock_mhz = npu_target_mhz.has ? npu_target_mhz : n.clock_cur_mhz;
        su.power_w   = n.power_w;
        n.subs.insert(n.subs.begin(), su);

        s.devices.push_back(n);
        nidx++;
    }
}
#endif // Linux backend

// ============================================================================
// ============================================================================
//                             WINDOWS BACKEND
// ============================================================================
// ============================================================================
#if IS_WINDOWS

// CallNtPowerInformation(SystemBatteryState) - Rate is the battery drain in mW,
// which is whole-system power draw while running on battery.  The only public
// Windows API that returns actual watts without a kernel driver.
typedef struct _XPU_SYSTEM_BATTERY_STATE {
    BYTE  AcOnLine, BatteryPresent, Charging, Discharging, Spare1[3], Tag;
    ULONG MaxCapacity, RemainingCapacity;
    LONG  Rate;                 // mW; 0x80000000 means "unknown"
    ULONG EstimatedTime, DefaultAlert1, DefaultAlert2;
} XPU_SYSTEM_BATTERY_STATE;
#define XPU_POWER_INFO_SYSTEM_BATTERY_STATE 5

typedef struct _XPU_PROCESSOR_POWER_INFORMATION {
    ULONG Number, MaxMhz, CurrentMhz, MhzLimit, MaxIdleState, CurrentIdleState;
} XPU_PROCESSOR_POWER_INFORMATION;

extern "C" LONG WINAPI CallNtPowerInformation(int, PVOID, ULONG, PVOID, ULONG);

static string w2u(const wchar_t* w) {
    if (!w) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "";
    string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    s.resize((size_t)n - 1);
    return s;
}

// RRF_SUBKEY_WOW6464KEY keeps a 32-bit build reading the real 64-bit hive
// instead of the Wow6432Node redirection.
static string reg_sz(HKEY root, const char* sub, const char* val) {
    char buf[512]; DWORD sz = sizeof(buf); DWORD type = 0;
    if (RegGetValueA(root, sub, val, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY,
                     &type, buf, &sz) == ERROR_SUCCESS)
        return trim(string(buf));
    return "";
}

static DWORD reg_dword(HKEY root, const char* sub, const char* val, DWORD def) {
    DWORD v = def, sz = sizeof(v), type = 0;
    if (RegGetValueA(root, sub, val, RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY,
                     &type, &v, &sz) == ERROR_SUCCESS) return v;
    return def;
}

static string lower_ascii(string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// ============================================================
// D3DKMT (gdi32.dll) - the only public Windows source for per-adapter
// clocks, temperature, fan and vendor driver version.  Structures are
// restated here because MinGW-w64 ships no d3dkmthk.h; every entry point is
// resolved with GetProcAddress so the tool still runs if they are missing.
// ============================================================
typedef UINT XPU_KMT_HANDLE;

typedef struct { LUID AdapterLuid; XPU_KMT_HANDLE hAdapter; } XPU_OPENADAPTERFROMLUID;
typedef struct { XPU_KMT_HANDLE hAdapter; } XPU_CLOSEADAPTER;
typedef struct {
    XPU_KMT_HANDLE hAdapter;
    int            Type;
    void*          pPrivateDriverData;
    UINT           PrivateDriverDataSize;
} XPU_QUERYADAPTERINFO;

typedef struct { LARGE_INTEGER DriverVersion; } XPU_UMD_DRIVER_VERSION;
typedef struct { UINT BusNumber, DeviceNumber, FunctionNumber; } XPU_ADAPTERADDRESS;

// D3DKMT_NODE_PERFDATA - GPU engine clock and voltage
typedef struct {
    UINT32    NodeOrdinal;
    UINT32    PhysicalAdapterIndex;
    ULONGLONG Frequency;            // Hz
    ULONGLONG MaxFrequency;         // Hz
    ULONGLONG MaxFrequencyOC;       // Hz
    ULONG     Voltage;              // mV
    ULONG     VoltageMax;
    ULONG     VoltageMaxOC;
    ULONGLONG MaxTransitionLatency;
} XPU_NODE_PERFDATA;

// D3DKMT_ADAPTER_PERFDATA - temperature, fan, memory clock, power
typedef struct {
    UINT32    PhysicalAdapterIndex;
    ULONGLONG MemoryFrequency;          // Hz
    ULONGLONG MaxMemoryFrequency;       // Hz
    ULONGLONG MaxMemoryFrequencyOC;     // Hz
    ULONGLONG MemoryBandwidth;          // bytes this interval
    ULONGLONG PCIEBandwidth;            // bytes this interval
    ULONG     FanRPM;
    ULONG     Power;                    // tenths of a percent of TDP (NOT watts)
    ULONG     Temperature;              // tenths of a degree C
    UCHAR     PowerStateOverride;
} XPU_ADAPTER_PERFDATA;

typedef struct {
    UINT32    PhysicalAdapterIndex;
    ULONGLONG MaxMemoryBandwidth;
    ULONGLONG MaxPCIEBandwidth;
    ULONG     MaxFanRPM;
    ULONG     TemperatureMax;           // tenths of a degree C
    ULONG     TemperatureWarning;
} XPU_ADAPTER_PERFDATACAPS;

#define XPU_KMTQAITYPE_ADAPTERADDRESS       6
#define XPU_KMTQAITYPE_ADAPTERREGISTRYINFO  8    // D3DKMT_ADAPTERREGISTRYINFO
#define XPU_KMTQAITYPE_ADAPTERTYPE          15   // D3DKMT_ADAPTERTYPE bitfield (UINT)
#define XPU_ADAPTERTYPE_COMPUTEONLY         (1u << 11)
#define XPU_ADAPTERTYPE_HYBRID_INTEGRATED   (1u << 5)
#define XPU_KMTQAITYPE_PHYSICALADAPTERDEVICEIDS 31  // D3DKMT_QUERY_DEVICE_IDS
#define XPU_KMTQAITYPE_DRIVERVERSION        13   // WDDM model level (e.g. 3200)
#define XPU_KMTQAITYPE_UMD_DRIVER_VERSION   18   // vendor version, 4 x WORD
#define XPU_KMTQAITYPE_NODEPERFDATA         61
#define XPU_KMTQAITYPE_ADAPTERPERFDATA      62
#define XPU_KMTQAITYPE_ADAPTERPERFDATA_CAPS 63

struct D3dkmt {
    typedef LONG (WINAPI *OpenFn)(XPU_OPENADAPTERFROMLUID*);
    typedef LONG (WINAPI *QueryFn)(const XPU_QUERYADAPTERINFO*);
    typedef LONG (WINAPI *CloseFn)(const XPU_CLOSEADAPTER*);
    OpenFn  open  = nullptr;
    QueryFn query = nullptr;
    CloseFn close = nullptr;
    bool    ok    = false;

    void init() {
        HMODULE g = GetModuleHandleA("gdi32.dll");
        if (!g) g = LoadLibraryA("gdi32.dll");
        if (!g) return;
        open  = (OpenFn)(void*)GetProcAddress(g, "D3DKMTOpenAdapterFromLuid");
        query = (QueryFn)(void*)GetProcAddress(g, "D3DKMTQueryAdapterInfo");
        close = (CloseFn)(void*)GetProcAddress(g, "D3DKMTCloseAdapter");
        ok = open && query && close;
    }
    // Runs fn with an open adapter handle for the given LUID.
    template <typename F> bool with(const LUID& luid, F fn) {
        if (!ok) return false;
        XPU_OPENADAPTERFROMLUID oa;
        memset(&oa, 0, sizeof(oa));
        oa.AdapterLuid = luid;
        if (open(&oa) != 0) return false;
        try { fn(oa.hAdapter); }
        catch (...) {
            XPU_CLOSEADAPTER ca; ca.hAdapter = oa.hAdapter;
            close(&ca);
            throw;
        }
        XPU_CLOSEADAPTER ca; ca.hAdapter = oa.hAdapter;
        close(&ca);
        return true;
    }
    bool info(XPU_KMT_HANDLE h, int type, void* data, UINT size) {
        XPU_QUERYADAPTERINFO q;
        memset(&q, 0, sizeof(q));
        q.hAdapter = h;
        q.Type = type;
        q.pPrivateDriverData = data;
        q.PrivateDriverDataSize = size;
        return query(&q) == 0;
    }
};

// The familiar "32.0.101.5768" packing used by both D3DKMT and DXGI.
static string fmt_umd_version(LARGE_INTEGER v) {
    return sfmt("%u.%u.%u.%u", (unsigned)HIWORD(v.HighPart), (unsigned)LOWORD(v.HighPart),
                               (unsigned)HIWORD(v.LowPart),  (unsigned)LOWORD(v.LowPart));
}

// ---- driver version / date from the SetupAPI device class key --------------
// Matched on MatchingDeviceId, which holds "pci\ven_8086&dev_7d55...".
struct DevClassInfo { string version, date, desc, provider; };

static DevClassInfo devclass_lookup(const char* classGuid, unsigned vendorId, unsigned deviceId) {
    DevClassInfo out;
    string base = string("SYSTEM\\CurrentControlSet\\Control\\Class\\") + classGuid;
    string want = lower_ascii(sfmt("ven_%04x&dev_%04x", vendorId, deviceId));
    DevClassInfo firstAny;
    for (int i = 0; i < 32; i++) {
        string sub  = sfmt("%s\\%04d", base.c_str(), i);
        string desc = reg_sz(HKEY_LOCAL_MACHINE, sub.c_str(), "DriverDesc");
        if (desc.empty()) continue;
        DevClassInfo di;
        di.desc     = desc;
        di.version  = reg_sz(HKEY_LOCAL_MACHINE, sub.c_str(), "DriverVersion");
        di.date     = reg_sz(HKEY_LOCAL_MACHINE, sub.c_str(), "DriverDate");
        di.provider = reg_sz(HKEY_LOCAL_MACHINE, sub.c_str(), "ProviderName");
        if (firstAny.version.empty()) firstAny = di;
        string mid = lower_ascii(reg_sz(HKEY_LOCAL_MACHINE, sub.c_str(), "MatchingDeviceId"));
        if (!want.empty() && mid.find(want) != string::npos) return di;
    }
    return firstAny;   // single-adapter systems: the only subkey is the right one
}

// ---- ze_loader.dll version from its VERSIONINFO resource -------------------
static string level_zero_loader_version() {
    // Restricted search path: never execute a ze_loader.dll planted next to the
    // executable or in the working directory.
    HMODULE h = LoadLibraryExA("ze_loader.dll", nullptr,
                               LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!h) return "";
    string result = "installed";
    char path[MAX_PATH] = {0};
    if (GetModuleFileNameA(h, path, MAX_PATH)) {
        DWORD dummy = 0;
        DWORD sz = GetFileVersionInfoSizeA(path, &dummy);
        if (sz) {
            vector<char> buf(sz);
            VS_FIXEDFILEINFO* ffi = nullptr;
            UINT len = 0;
            if (GetFileVersionInfoA(path, 0, sz, buf.data()) &&
                VerQueryValueA(buf.data(), "\\", (LPVOID*)&ffi, &len) && ffi && len)
                result = sfmt("%u.%u.%u", HIWORD(ffi->dwFileVersionMS),
                                          LOWORD(ffi->dwFileVersionMS),
                                          HIWORD(ffi->dwFileVersionLS));
        }
    }
    FreeLibrary(h);
    return result;
}

// Per-adapter Level Zero availability: the loader itself finds backends through
// this REG_SZ value on the device's software key.
static bool devclass_has_level_zero(const char* classGuid) {
    string base = string("SYSTEM\\CurrentControlSet\\Control\\Class\\") + classGuid;
    for (int i = 0; i < 32; i++) {
        string sub = sfmt("%s\\%04d", base.c_str(), i);
        if (!reg_sz(HKEY_LOCAL_MACHINE, sub.c_str(), "LevelZeroDriverPath").empty()) return true;
    }
    return false;
}

#define XPU_GUID_DISPLAY  "{4d36e968-e325-11ce-bfc1-08002be10318}"
#define XPU_GUID_COMPUTE  "{f01a9d53-3ff6-48d2-9f97-c8a7004be10c}"

// ---- a PDH wildcard counter that is re-expanded automatically each sample ---
struct WildCounter {
    PDH_HCOUNTER h = nullptr;
    bool        ok = false;
    PDH_HQUERY  q  = nullptr;
    string      path;
    int         retries = 0;
    map<string, double> values;     // instance name -> value

    // A wildcard counter whose object has no instances yet (an idle GPU, a
    // machine with no Power Meter, an NPU driver that enumerates late) fails
    // to add.  Remember the path so collect() can retry later.
    void add(PDH_HQUERY query, const char* p) {
        q = query; path = p;
        if (PdhAddEnglishCounterA(q, path.c_str(), 0, &h) == ERROR_SUCCESS) ok = true;
    }
    void collect() {
        values.clear();
        if (!ok) {
            if (!q || path.empty() || retries > 3600) return;
            retries++;
            if (PdhAddEnglishCounterA(q, path.c_str(), 0, &h) != ERROR_SUCCESS) return;
            ok = true;      // values arrive on the next sample, once it has a baseline
            return;
        }
        DWORD sz = 0, cnt = 0;
        PDH_STATUS st = PdhGetFormattedCounterArrayA(h, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &sz, &cnt, nullptr);
        if (st != (PDH_STATUS)PDH_MORE_DATA || sz == 0) return;
        vector<char> buf(sz);
        PDH_FMT_COUNTERVALUE_ITEM_A* items = (PDH_FMT_COUNTERVALUE_ITEM_A*)buf.data();
        if (PdhGetFormattedCounterArrayA(h, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &sz, &cnt, items) != ERROR_SUCCESS)
            return;
        for (DWORD i = 0; i < cnt; i++) {
            if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
                items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            values[items[i].szName] += items[i].FmtValue.doubleValue;
        }
    }
};

// AMD APU iGPUs.  Their "dedicated" memory is a BIOS carveout - up to 96 GB on
// Strix Halo - so the >1 GiB rule would call them discrete.
static bool amd_apu_device(UINT dev) {
    static const UINT IDS[] = { 0x1586,  // Strix Halo (8050S / 8060S)
                                0x150e,  // Strix Point (880M / 890M)
                                0x1114, 0x1902,                  // Krackan
                                0x15bf, 0x15c8, 0x1900, 0x1901, // Phoenix / Hawk Point
                                0x1681,                          // Rembrandt
                                0x164e, 0x13c0,                  // Raphael / Granite Ridge
                                0x15e7, 0x1636, 0x1638, 0x164c, 0x15d8, 0x15dd, 0x163f, 0x1435 };
    for (UINT i : IDS) if (i == dev) return true;
    return false;
}

struct WinAdapter {
    string name;
    string luid;              // luid_0xHHHHHHHH_0xLLLLLLLL
    string bus_id;            // "0000:03:00.0" when D3DKMT reports it, else "8086:7D55"
    string driver_ver;
    string driver_date;
    double dedicated_mib = 0;
    double shared_mib    = 0;
    bool   integrated    = false;   // known iGPU: never "Dedicated", whatever its carveout
    LUID   raw_luid      = {};
    UINT   vendor_id     = 0;
    UINT   device_id     = 0;
};

struct WinState {
    PDH_HQUERY   query = nullptr;
    WildCounter  cpuUtil, cpuPerf, gpuEngine, gpuMemDed, gpuMemShr, thermal, powerMeter;
    bool         cpuUtilIsUtility = true;
    string       cpu_name = "CPU";
    ULONG        cpu_max_mhz = 0;
    ULONG        cpu_count = 0;
    string       os_note;
    string       os_name;      // "Windows 11 Pro"
    string       os_build;     // "build 26100"
    vector<ULONG> cpu_max_mhz_per;                 // per logical processor, in enumeration order
    map<pair<int, int>, string> core_types;        // (group, cpu) -> "P" / "E" / "LP-E"
    D3dkmt       kmt;
    vector<WinAdapter> adapters;
    NvmlState    nvml;             // NVIDIA sensors: watts, temperature, clocks
    set<string>  software_luids;   // WARP / Basic Render Driver - not an NPU
    string       npu_name;
    StackVersions versions;
};

// PDH writes LUIDs in lower-case hex on some builds and upper-case on others,
// so every LUID key is normalised to lower case before it is compared.
static string luid_key(const LUID& l) {
    return lower_ascii(sfmt("luid_0x%08X_0x%08X", (unsigned)l.HighPart, (unsigned)l.LowPart));
}

// GPU Engine instance:  pid_1234_luid_0x00000000_0x0000C1D3_phys_0_eng_2_engtype_3D
static bool parse_engine_instance(const string& inst, string& luid, string& engtype) {
    size_t lp = inst.find("luid_");
    if (lp == string::npos) return false;
    size_t pp = inst.find("_phys_", lp);
    if (pp == string::npos) return false;
    luid = lower_ascii(inst.substr(lp, pp - lp));
    size_t ep = inst.find("engtype_");
    engtype = (ep == string::npos) ? "Unknown" : inst.substr(ep + 8);
    if (engtype.empty()) engtype = "Unknown";
    return true;
}

// GPU Adapter Memory instance:  luid_0x00000000_0x0000C1D3_phys_0
static string parse_adapter_instance(const string& inst) {
    size_t lp = inst.find("luid_");
    if (lp == string::npos) return "";
    size_t pp = inst.find("_phys_", lp);
    return lower_ascii((pp == string::npos) ? inst.substr(lp) : inst.substr(lp, pp - lp));
}

static void win_enum_dxgi(WinState& st) {
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_IDXGIFactory1, (void**)&factory)) || !factory) return;
    IDXGIAdapter1* ad = nullptr;
    // EnumAdapters1 nulls the out pointer on *any* failure, not just
    // DXGI_ERROR_NOT_FOUND, so the loop condition must test for success.
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, &ad)) && ad; i++) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(ad->GetDesc1(&d))) {
            if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
                // WARP still produces \GPU Engine instances; remember its LUID
                // so it is not mistaken for a compute-only NPU later.
                st.software_luids.insert(luid_key(d.AdapterLuid));
            } else {
                WinAdapter a;
                a.name          = tidy_name(w2u(d.Description));
                a.luid          = luid_key(d.AdapterLuid);
                a.raw_luid      = d.AdapterLuid;
                a.bus_id        = sfmt("%04X:%04X", d.VendorId, d.DeviceId);
                a.vendor_id     = d.VendorId;
                if (d.VendorId == 0x1002 && amd_apu_device(d.DeviceId)) a.integrated = true;
                a.device_id     = d.DeviceId;
                a.dedicated_mib = (double)d.DedicatedVideoMemory / (1024.0 * 1024.0);
                a.shared_mib    = (double)d.SharedSystemMemory   / (1024.0 * 1024.0);

                // Vendor driver version: D3DKMT first, DXGI's UMD version as
                // the fallback, then the device class registry key (which is
                // also the only source of the driver date).
                st.kmt.with(d.AdapterLuid, [&](XPU_KMT_HANDLE h) {
                    XPU_UMD_DRIVER_VERSION uv;
                    memset(&uv, 0, sizeof(uv));
                    if (st.kmt.info(h, XPU_KMTQAITYPE_UMD_DRIVER_VERSION, &uv, sizeof(uv)) &&
                        uv.DriverVersion.QuadPart)
                        a.driver_ver = fmt_umd_version(uv.DriverVersion);
                    XPU_ADAPTERADDRESS ad;
                    memset(&ad, 0, sizeof(ad));
                    // An all-zero address on a non-PCI (ACPI) iGPU such as
                    // Adreno is not a real bus location.
                    if (st.kmt.info(h, XPU_KMTQAITYPE_ADAPTERADDRESS, &ad, sizeof(ad)) &&
                        (ad.BusNumber || ad.DeviceNumber || ad.FunctionNumber || a.vendor_id == 0x8086))
                        a.bus_id = sfmt("0000:%02X:%02X.%X", ad.BusNumber, ad.DeviceNumber,
                                        ad.FunctionNumber);
                    UINT at = 0;
                    if (st.kmt.info(h, XPU_KMTQAITYPE_ADAPTERTYPE, &at, sizeof(at)) &&
                        (at & XPU_ADAPTERTYPE_HYBRID_INTEGRATED))
                        a.integrated = true;
                    UINT wddm = 0;
                    if (st.versions.wddm.empty() &&
                        st.kmt.info(h, XPU_KMTQAITYPE_DRIVERVERSION, &wddm, sizeof(wddm)) && wddm)
                        st.versions.wddm = sfmt("%u.%u", wddm / 1000, (wddm % 1000) / 100);
                });
                if (a.driver_ver.empty()) {
                    LARGE_INTEGER umd;
                    memset(&umd, 0, sizeof(umd));
                    if (SUCCEEDED(ad->CheckInterfaceSupport(IID_IDXGIDevice, &umd)) && umd.QuadPart)
                        a.driver_ver = fmt_umd_version(umd);
                }
                {
                    DevClassInfo di = devclass_lookup(XPU_GUID_DISPLAY, d.VendorId, d.DeviceId);
                    if (a.driver_ver.empty()) a.driver_ver = di.version;
                    a.driver_date = di.date;
                }
                st.adapters.push_back(a);
            }
        }
        ad->Release();
        ad = nullptr;
    }
    factory->Release();
}

// ---- hybrid core classes from GetLogicalProcessorInformationEx -------------
// PROCESSOR_RELATIONSHIP::EfficiencyClass ranks a core's performance: higher is
// faster.  On Alder Lake and newer, the highest class is the P-cores.  Meteor
// Lake and later can report three classes; the lowest is the Low-Power island.
// Returns (group, cpu) -> "P" / "E" / "LP-E", empty when the part is not hybrid.
// Some MinGW-w64 header versions still declare Reserved[21] instead of the
// EfficiencyClass byte that Windows 10 added, so the layout is restated here
// rather than relying on the SDK struct.
typedef struct _XPU_PROCESSOR_RELATIONSHIP {
    BYTE           Flags;
    BYTE           EfficiencyClass;
    BYTE           Reserved[20];
    WORD           GroupCount;
    GROUP_AFFINITY GroupMask[1];
} XPU_PROCESSOR_RELATIONSHIP;

typedef struct _XPU_LPI_EX {
    LOGICAL_PROCESSOR_RELATIONSHIP Relationship;
    DWORD                          Size;
    XPU_PROCESSOR_RELATIONSHIP     Processor;
} XPU_LPI_EX;

static map<pair<int, int>, string> win_detect_core_types() {
    map<pair<int, int>, string> result;
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    if (len == 0 || GetLastError() != ERROR_INSUFFICIENT_BUFFER) return result;
    vector<char> buf(len);
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore,
            (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf.data(), &len)) return result;

    map<pair<int, int>, int> effOf;
    set<int> classes;
    for (DWORD off = 0; off + 8 <= len; ) {
        auto* e = (XPU_LPI_EX*)(buf.data() + off);
        if (e->Size < 8 || off + e->Size > len) break;
        if (e->Relationship == RelationProcessorCore) {
            int eff = (int)e->Processor.EfficiencyClass;
            WORD gc = e->Processor.GroupCount ? e->Processor.GroupCount : 1;
            for (WORD g = 0; g < gc; g++) {
                const GROUP_AFFINITY& ga = e->Processor.GroupMask[g];
                for (int bit = 0; bit < (int)(sizeof(KAFFINITY) * 8); bit++) {
                    if (ga.Mask & ((KAFFINITY)1 << bit)) {
                        effOf[{ (int)ga.Group, bit }] = eff;
                        classes.insert(eff);
                    }
                }
            }
        }
        off += e->Size;
    }
    if (classes.size() < 2) {
        // EfficiencyClass is vendor-neutral but OEM firmware does not always
        // populate it on AMD hybrid parts.  Fall back to the architectural
        // source: CPUID leaf 0x80000026, the same thing Linux reads.
        result.clear();
        int ncpu = (int)effOf.size();
        vector<string> amd = detect_core_types_amd(ncpu);
        if (!amd.empty()) {
            int i = 0;
            for (auto& kv : effOf) {
                if ((size_t)i < amd.size() && !amd[(size_t)i].empty()) result[kv.first] = amd[(size_t)i];
                i++;
            }
        }
        return result;
    }

    // Rank descending: highest efficiency class = P.
    vector<int> ranked(classes.rbegin(), classes.rend());
    map<int, string> label;
    for (size_t i = 0; i < ranked.size(); i++)
        label[ranked[i]] = (i == 0) ? "P" : (i + 1 == ranked.size() && ranked.size() > 2 ? "LP-E" : "E");

    for (auto& kv : effOf) result[kv.first] = label[kv.second];
    return result;
}

// Friendly NPU name from the "Compute Accelerator" setup class.
static string win_npu_name_from_registry() {
    const char* base = "SYSTEM\\CurrentControlSet\\Control\\Class\\"
                       "{f01a9d53-3ff6-48d2-9f97-c8a7004be10c}";
    for (int i = 0; i < 10; i++) {
        string sub = sfmt("%s\\%04d", base, i);
        string desc = reg_sz(HKEY_LOCAL_MACHINE, sub.c_str(), "DriverDesc");
        if (!desc.empty()) return desc;
    }
    return "";
}

static void win_init(WinState& st) {
    st.cpu_name = reg_sz(HKEY_LOCAL_MACHINE,
                         "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                         "ProcessorNameString");
    st.cpu_name = tidy_cpu_name(st.cpu_name);
    if (st.cpu_name.empty()) st.cpu_name = "CPU";

    // GetSystemInfo only reports the current processor group (<= 64 CPUs);
    // ProcessorInformation returns one record per logical processor system-wide.
    st.cpu_count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (st.cpu_count == 0) {
        SYSTEM_INFO si; GetSystemInfo(&si);
        st.cpu_count = si.dwNumberOfProcessors;
    }
    {
        vector<XPU_PROCESSOR_POWER_INFORMATION> info(st.cpu_count ? st.cpu_count : 1);
        if (CallNtPowerInformation(11 /*ProcessorInformation*/, nullptr, 0,
                                   info.data(), (ULONG)(info.size() * sizeof(info[0]))) == 0) {
            for (auto& p : info) {
                st.cpu_max_mhz = max<ULONG>(st.cpu_max_mhz, p.MaxMhz);
                st.cpu_max_mhz_per.push_back(p.MaxMhz);   // P and E cores differ here
            }
        }
        if (st.cpu_max_mhz == 0)
            st.cpu_max_mhz = reg_dword(HKEY_LOCAL_MACHINE,
                                       "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "~MHz", 0);
    }
    {
        DWORD build = reg_dword(HKEY_LOCAL_MACHINE,
                                "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "CurrentBuildNumber", 0);
        string prod = reg_sz(HKEY_LOCAL_MACHINE,
                             "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "ProductName");
        if (build == 0) {
            string bs = reg_sz(HKEY_LOCAL_MACHINE,
                               "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "CurrentBuildNumber");
            if (!bs.empty()) build = (DWORD)atoi(bs.c_str());
        }
        // ProductName still reads "Windows 10 ..." on Windows 11 by design.
        if (build >= 22000) {
            size_t p = prod.find("Windows 10");
            if (p != string::npos) prod.replace(p, 10, "Windows 11");
        }
        st.os_name  = prod.empty() ? string("Windows") : prod;
        st.os_build = build ? sfmt("build %lu", build) : string();
        st.os_note  = st.os_name + (st.os_build.empty() ? "" : " " + st.os_build);
    }

    PdhOpenQueryA(nullptr, 0, &st.query);
    st.cpuUtil.add(st.query, "\\Processor Information(*)\\% Processor Utility");
    if (!st.cpuUtil.ok) {
        st.cpuUtilIsUtility = false;
        st.cpuUtil.add(st.query, "\\Processor(*)\\% Processor Time");
    }
    st.cpuPerf.add(st.query,    "\\Processor Information(*)\\% Processor Performance");
    st.gpuEngine.add(st.query,  "\\GPU Engine(*)\\Utilization Percentage");
    st.gpuMemDed.add(st.query,  "\\GPU Adapter Memory(*)\\Dedicated Usage");
    st.gpuMemShr.add(st.query,  "\\GPU Adapter Memory(*)\\Shared Usage");
    st.thermal.add(st.query,    "\\Thermal Zone Information(*)\\Temperature");
    st.powerMeter.add(st.query, "\\Power Meter(*)\\Power");
    PdhCollectQueryData(st.query);

    st.core_types = win_detect_core_types();
    st.kmt.init();
    win_enum_dxgi(st);
    // NVML supplies everything WDDM has no interface for: watts, the power cap,
    // die temperature, board clocks.  It is optional - absent on a machine with
    // no NVIDIA driver, in which case those fields simply stay N/A.
    nvml_init(st.nvml);
    st.npu_name = tidy_name(win_npu_name_from_registry());

    // ---- software stack inventory ----
    {
        StackVersions& v = st.versions;
        // os_note is "Windows 11 Pro build 26100"; split it so the OS name and
        // the build are not printed twice.
        v.os     = st.os_name;      // already corrected for the Windows 11 rename
        v.kernel = st.os_build;     // "build 26100"
        {   // CPU microcode revision: REG_BINARY "Update Revision", 8 bytes,
            // the meaningful revision lives in the high DWORD.
            BYTE b[16]; DWORD sz = sizeof(b), type = 0;
            if (RegGetValueA(HKEY_LOCAL_MACHINE,
                             "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                             "Update Revision", RRF_RT_REG_BINARY | RRF_SUBKEY_WOW6464KEY,
                             &type, b, &sz) == ERROR_SUCCESS && sz >= 8) {
                unsigned rev = (unsigned)b[4] | ((unsigned)b[5] << 8)
                             | ((unsigned)b[6] << 16) | ((unsigned)b[7] << 24);
                if (rev) v.cpu_microcode = sfmt("0x%x", rev);
            }
        }
        // Same rule as Linux: the header describes the discrete adapter when
        // there is one.  DXGI enumeration order is not a ranking, and it
        // commonly puts the iGPU first.  Dedicated video memory is the
        // discriminator DXGI actually gives us; 1 GiB separates every real
        // discrete card from every integrated one.
        {
            const WinAdapter* primary = nullptr;
            for (const auto& a : st.adapters) {
                if (!primary) primary = &a;
                if (!a.integrated && a.dedicated_mib > 1024.0) { primary = &a; break; }
            }
            if (primary) {
                v.gpu_driver      = primary->driver_ver;
                v.gpu_driver_date = primary->driver_date;
                v.gpu_driver_desc = primary->name;
                switch (primary->vendor_id) {
                    case 0x8086: v.gpu_vendor = "intel";  break;
                    case 0x1002: v.gpu_vendor = "amd";    break;
                    case 0x10DE: v.gpu_vendor = "nvidia"; break;
                    default: break;
                }
            }
        }
        if (!st.nvml.gpus.empty()) v.gpu_vendor = "nvidia";
        {
            DevClassInfo npu = devclass_lookup(XPU_GUID_COMPUTE, 0, 0);
            v.npu_driver      = npu.version;
            v.npu_driver_date = npu.date;
        }
        v.level_zero = level_zero_loader_version();
        if (devclass_has_level_zero(XPU_GUID_DISPLAY)) v.level_zero_gpu = "present";
        if (devclass_has_level_zero(XPU_GUID_COMPUTE)) v.level_zero_npu = "present";
        v.cuda = st.nvml.cuda_ver;
        v.nvml = st.nvml.nvml_ver;
    }
}

static void win_collect(WinState& st) {
    PdhCollectQueryData(st.query);
    st.cpuUtil.collect();
    st.cpuPerf.collect();
    st.gpuEngine.collect();
    st.gpuMemDed.collect();
    st.gpuMemShr.collect();
    st.thermal.collect();
    st.powerMeter.collect();
}

static void win_sample(WinState& st, Sample& s) {
    s.platform  = "Windows";
    s.host_note = st.os_note;
    s.versions  = st.versions;

    win_collect(st);

    // ------------------------------------------------------------- CPU -----
    Device cpu;
    cpu.index    = 0;
    cpu.type     = "CPU";
    cpu.name     = st.cpu_name;
    cpu.driver       = "windows-pdh";
    cpu.driver_ver   = st.os_note;
    cpu.firmware_ver = st.versions.cpu_microcode;
    cpu.bus_id       = NA;
    cpu.mem_kind = "System";

    // \Processor Information instances are "<group>,<cpu>"; \Processor
    // instances are plain "<cpu>".  Keying on the group-stripped number would
    // collide across processor groups, so the full instance name is the key
    // and the sort order is (group, cpu).
    double totalUtil = -1;
    struct CoreEntry { int group; int cpu; string inst; double util; };
    vector<CoreEntry> cores;
    for (auto& kv : st.cpuUtil.values) {
        const string& inst = kv.first;
        if (inst == "_Total") { totalUtil = kv.second; continue; }
        if (inst.find("_Total") != string::npos) continue;    // per-group totals ("0,_Total")
        size_t comma = inst.find(',');
        CoreEntry e;
        e.inst  = inst;
        e.group = (comma == string::npos) ? 0 : atoi(inst.c_str());
        e.cpu   = atoi((comma == string::npos) ? inst.c_str() : inst.c_str() + comma + 1);
        e.util  = kv.second;
        cores.push_back(e);
    }
    if (totalUtil >= 0) cpu.util_pct.set(min(100.0, max(0.0, totalUtil)));
    sort(cores.begin(), cores.end(), [](const CoreEntry& a, const CoreEntry& b) {
        return (a.group != b.group) ? (a.group < b.group) : (a.cpu < b.cpu);
    });
    vector<string> coreInst;
    int ci = 0;
    for (auto& c : cores) {
        SubUnit su;
        su.owner = "CPU";
        su.name  = "core" + to_string(ci);
        su.util_pct.set(min(100.0, max(0.0, c.util)));
        auto tit = st.core_types.find({ c.group, c.cpu });
        if (tit != st.core_types.end()) su.core_type = tit->second;
        // PROCESSOR_POWER_INFORMATION.MaxMhz is the NOMINAL (base) clock -
        // Task Manager's "Base speed" - not the turbo maximum, so it is never
        // shown as "Clk Max".  It is only the base the current clock is scaled
        // from.  Windows has no public max-turbo interface: Clk Max is N/A.
        cpu.subs.push_back(su);
        coreInst.push_back(c.inst);
        ci++;
    }

    {
        auto it = st.cpuPerf.values.find("_Total");
        if (it != st.cpuPerf.values.end() && st.cpu_max_mhz > 0)
            cpu.clock_cur_mhz.set((double)st.cpu_max_mhz * it->second / 100.0);
        // per-core clock, matched on the exact instance name
        if (st.cpu_max_mhz > 0) {
            for (size_t k = 0; k < cpu.subs.size() && k < coreInst.size(); k++) {
                auto pit = st.cpuPerf.values.find(coreInst[k]);
                if (pit == st.cpuPerf.values.end()) continue;
                // % Processor Performance is relative to that core's own nominal
                // clock, so a P-core and an E-core scale off different bases.
                // The ProcessorInformation array is in the same (group, cpu) order.
                double base = (k < st.cpu_max_mhz_per.size() && st.cpu_max_mhz_per[k] > 0)
                            ? (double)st.cpu_max_mhz_per[k] : (double)st.cpu_max_mhz;
                cpu.subs[k].clock_mhz.set(base * pit->second / 100.0);
            }
        }
        if (st.cpu_max_mhz > 0) {
            SubUnit su;
            su.owner = "CPU";
            su.name  = sfmt("base clock %lu MHz (Windows exposes no max turbo)", (unsigned long)st.cpu_max_mhz);
            cpu.subs.push_back(su);
        }
    }

    system_mem_mib(cpu.mem_total_mib, cpu.mem_used_mib);

    // ACPI thermal zones (Kelvin).  A _TZ zone is whatever the firmware
    // vendor wired up - often a fixed value (27.8 C is common), a skin or a
    // chassis sensor - not the CPU die, so it is listed by name and never
    // used as the CPU temperature.  Windows has no public die-temperature API.
    for (auto& kv : st.thermal.values)
        if (kv.second > 200.0 && kv.second < 500.0) {
            SubUnit su;
            su.owner = "CPU";
            su.name  = sfmt("ACPI thermal zone %s: %.1f C (not the die)", kv.first.c_str(), kv.second - 273.15);
            cpu.subs.push_back(su);
        }

    // ---- system power ----
    // First choice: an EMI power meter, if the OEM shipped one.
    {
        // Whole-system meter: never the CPU row.  A "_Total" instance, when
        // present, already contains the others and is used alone.
        double mw = 0; bool any = false;
        auto t = st.powerMeter.values.find("_Total");
        if (t != st.powerMeter.values.end()) { mw = t->second; any = true; }
        else for (auto& kv : st.powerMeter.values) { mw += kv.second; any = true; }
        if (any && mw > 0) {
            s.system_power_w.set(mw / 1000.0);
            SubUnit su;
            su.owner = "CPU"; su.name = "system power meter (whole machine)";
            su.power_w.set(mw / 1000.0);
            cpu.subs.push_back(su);
        }
    }
    // Fallback: battery discharge rate.  Only meaningful while on battery, and
    // it is whole-system draw, so it is never attributed to the CPU row.
    if (!s.system_power_w.has) {
        XPU_SYSTEM_BATTERY_STATE bs;
        memset(&bs, 0, sizeof(bs));
        if (CallNtPowerInformation(XPU_POWER_INFO_SYSTEM_BATTERY_STATE, nullptr, 0,
                                   &bs, sizeof(bs)) == 0 &&
            bs.BatteryPresent && bs.Discharging &&
            bs.Rate != (LONG)0x80000000 && bs.Rate != 0) {
            s.system_power_w.set(fabs((double)bs.Rate) / 1000.0);
        }
    }

    build_core_classes(cpu);
    s.devices.push_back(cpu);

    // -------------------------------------------------- GPU engines by LUID -
    // luid -> engtype -> util
    // Task Manager's arithmetic: sum the processes on each PHYSICAL engine
    // ("..._phys_0_eng_3_engtype_..."), then take the busiest engine of each
    // type.  Summing engines of one type (two NVDEC / VideoDecode units, the
    // several Copy engines) made two half-busy decoders read 100 %.
    map<string, map<string, double>> engines;
    {
        map<string, map<string, double>> perEng;     // luid -> engine id -> util
        map<string, map<string, string>> typeOf;     // luid -> engine id -> engtype
        for (auto& kv : st.gpuEngine.values) {
            string luid, eng;
            if (!parse_engine_instance(kv.first, luid, eng)) continue;
            size_t a = kv.first.find("_phys_"), b = kv.first.find("_engtype_");
            string id = (a != string::npos && b != string::npos && b > a) ? kv.first.substr(a, b - a) : eng;
            perEng[luid][id] += kv.second;
            typeOf[luid][id] = eng;
        }
        for (auto& L : perEng)
            for (auto& E : L.second) {
                double& d = engines[L.first][typeOf[L.first][E.first]];
                d = max(d, min(100.0, E.second));
            }
    }
    map<string, double> memDed, memShr;
    for (auto& kv : st.gpuMemDed.values) { string l = parse_adapter_instance(kv.first); if (!l.empty()) memDed[l] += kv.second; }
    for (auto& kv : st.gpuMemShr.values) { string l = parse_adapter_instance(kv.first); if (!l.empty()) memShr[l] += kv.second; }

    set<string> knownLuids;
    for (auto& a : st.adapters) knownLuids.insert(a.luid);

    auto is_neural = [](const string& engtype) {
        string l = lower_ascii(engtype);
        return l.find("neural") != string::npos || l.find("npu") != string::npos;
    };

    // onlyNeural: build the device from the neural engine types alone.
    // dedicatedOnly: a discrete card's "used" must not include shared memory,
    // otherwise used can exceed the dedicated VRAM total.
    auto fill_engine_device = [&](Device& d, const string& luid,
                                  bool onlyNeural, bool dedicatedOnly) {
        auto it = engines.find(luid);
        double best = -1;
        if (it != engines.end()) {
            for (auto& e : it->second) {
                if (onlyNeural && !is_neural(e.first)) continue;
                double v = min(100.0, max(0.0, e.second));
                SubUnit su;
                su.owner = d.type + to_string(d.index);
                su.name  = "engtype_" + e.first;
                su.util_pct.set(v);
                d.subs.push_back(su);
                best = max(best, v);
            }
        }
        auto dit = memDed.find(luid), sit = memShr.find(luid);
        double used = 0; bool anyMem = false;
        if (dit != memDed.end()) { used += dit->second; anyMem = true; }
        if (sit != memShr.end() && !dedicatedOnly) { used += sit->second; anyMem = true; }
        else if (sit != memShr.end()) anyMem = true;
        if (anyMem) d.mem_used_mib.set(used / (1024.0 * 1024.0));

        // \GPU Engine instances exist only while a process holds the device.
        // An adapter that is present (it has a memory instance) but has no
        // engine instance is genuinely idle, not unmeasurable.
        if (best < 0 && anyMem && !onlyNeural) best = 0.0;
        if (best >= 0) d.util_pct.set(best);
    };

    // D3DKMT perf data: the only public Windows source for GPU clock,
    // temperature, fan and memory clock.  Vendors implement these DDIs
    // optionally, so a zero or a failed call simply leaves the field N/A.
    auto fill_kmt_perf = [&](Device& d, const LUID& luid) {
        st.kmt.with(luid, [&](XPU_KMT_HANDLE h) {
            double best = 0, bestMax = 0;
            // A driver may reject one specific ordinal while supporting others,
            // so keep going instead of breaking out on the first failure.
            for (UINT32 node = 0; node < 16; node++) {
                XPU_NODE_PERFDATA np;
                memset(&np, 0, sizeof(np));
                np.NodeOrdinal = node;
                if (!st.kmt.info(h, XPU_KMTQAITYPE_NODEPERFDATA, &np, sizeof(np))) continue;
                if (np.Frequency)    best    = max(best,    (double)np.Frequency / 1e6);
                if (np.MaxFrequency) bestMax = max(bestMax, (double)np.MaxFrequency / 1e6);
            }
            if (best > 0)    d.clock_cur_mhz.set(best);
            if (bestMax > 0) d.clock_max_mhz.set(bestMax);

            XPU_ADAPTER_PERFDATA ap;
            memset(&ap, 0, sizeof(ap));
            if (st.kmt.info(h, XPU_KMTQAITYPE_ADAPTERPERFDATA, &ap, sizeof(ap))) {
                if (ap.Temperature) d.temp_c.set(ap.Temperature / 10.0);
                if (ap.MemoryFrequency) {
                    SubUnit su;
                    su.owner = d.type + to_string(d.index);
                    su.name  = "memory clock";
                    su.clock_mhz.set((double)ap.MemoryFrequency / 1e6);
                    d.subs.push_back(su);
                }
                if (ap.FanRPM) {
                    SubUnit su;
                    su.owner = d.type + to_string(d.index);
                    su.name  = sfmt("fan %lu RPM", (unsigned long)ap.FanRPM);
                    d.subs.push_back(su);
                }
                // Power is tenths of a percent of TDP, never watts, so it is
                // surfaced as a sub-unit rather than faked into power_w.
                if (ap.Power) {
                    SubUnit su;
                    su.owner = d.type + to_string(d.index);
                    su.name  = sfmt("power %.1f%% of TDP (Windows has no watt API)",
                                    ap.Power / 10.0);
                    d.subs.push_back(su);
                }
            }
        });
    };

    // The NVML<->DXGI pairing is recomputed every sample, so the claim flags
    // have to be cleared every sample too; leaving them set made the NVIDIA
    // sensors appear in the first frame and then vanish for the rest of the run.
    for (auto& ng : st.nvml.gpus) ng.claimed = false;
    int nvidiaAdapters = 0;
    for (auto& a : st.adapters) if (a.vendor_id == 0x10DE) nvidiaAdapters++;

    int gidx = 0;
    for (auto& a : st.adapters) {
        Device g;
        g.index      = gidx;
        g.type       = "GPU";
        g.name       = a.name;
        g.driver     = "wddm";
        g.driver_ver = a.driver_ver;
        g.bus_id     = a.bus_id;
        // Integrated GPUs report little or no dedicated video memory; discrete
        // cards report the real VRAM size.  1 GiB is a safe discriminator.
        bool discrete = !a.integrated && a.dedicated_mib > 1024.0;
        g.mem_kind = discrete ? "Dedicated" : "Shared";
        double tot = discrete ? a.dedicated_mib : (a.dedicated_mib + a.shared_mib);
        if (tot > 0) g.mem_total_mib.set(tot);
        fill_engine_device(g, a.luid, false, discrete);
        fill_kmt_perf(g, a.raw_luid);

        // ---- NVIDIA: overlay the NVML sensors on top of the DXGI identity ----
        // DXGI stays authoritative for the adapter name and LUID (it works with
        // no NVIDIA software installed at all); NVML supplies the numbers WDDM
        // has no interface for.
        //
        // Correlate on the PCI bus address first.  Two identical cards share a
        // device ID, and DXGI's enumeration order is independent of NVML's, so
        // matching on the device ID alone can attribute one card's watts and
        // temperature to the other - plausible numbers on the wrong GPU.
        if (a.vendor_id == 0x10DE && st.nvml.lib.ok) {
            NvGpu* match = nullptr;
            // A real address is "0000:01:00.0"; the DXGI fallback is "10DE:2684",
            // which has a colon but no function suffix.
            if (a.bus_id.find('.') != string::npos)
                for (auto& ng : st.nvml.gpus) {
                    if (ng.claimed || ng.bus_id.empty()) continue;
                    if (lower_ascii(ng.bus_id) == lower_ascii(a.bus_id)) { match = &ng; break; }
                }
            // Device-ID pairing only when it is unambiguous: exactly one DXGI
            // adapter and exactly one unclaimed NVML device carry this ID.
            // Two identical cards must never swap readings.
            if (!match) {
                int nAd = 0, nNv = 0;
                NvGpu* cand = nullptr;
                for (auto& b : st.adapters)
                    if (b.vendor_id == 0x10DE && b.device_id == a.device_id) nAd++;
                for (auto& ng : st.nvml.gpus)
                    if (!ng.claimed && (ng.pci_dev_id >> 16) == a.device_id) { nNv++; cand = &ng; }
                if (nAd == 1 && nNv == 1) match = cand;
            }
            // One NVIDIA adapter and one NVML device can only be the same GPU,
            // so accept that pairing even if neither key lined up.  With more
            // than one of either, an unmatched adapter stays unmatched.
            if (!match && nvidiaAdapters == 1 && st.nvml.gpus.size() == 1 &&
                !st.nvml.gpus[0].claimed)
                match = &st.nvml.gpus[0];
            if (match) {
                match->claimed = true;
                nvml_fill_device(st.nvml, *match, g, gidx, /*overlay=*/true);
                g.driver = "wddm / nvidia";
                if (!st.nvml.driver_ver.empty() && g.driver_ver.empty())
                    g.driver_ver = st.nvml.driver_ver;
            }
        }

        s.devices.push_back(g);
        gidx++;
    }
    // NVIDIA GPUs that NVML sees but DXGI does not - TCC or MCDM compute-only
    // mode (datacenter cards, a GPU set to compute) - get their own rows rather
    // than vanishing or being mistaken for an NPU below.
    for (auto& ng : st.nvml.gpus) {
        if (ng.claimed) continue;
        ng.claimed = true;
        Device g;
        nvml_fill_device(st.nvml, ng, g, gidx);
        g.driver = "nvidia (tcc/mcdm)";
        s.devices.push_back(g);
        gidx++;
    }

    // ------------------------------------------------------------- NPU -----
    // An MCDM compute-only device (the NPU) is an adapter DXGI does not list.
    // Its LUID shows up in \GPU Engine only while some process holds the
    // device, but in \GPU Adapter Memory permanently - so both are scanned,
    // and the row does not come and go with the workload.  WARP / Basic Render
    // Driver is excluded, and so is any NVIDIA LUID (a compute-mode GPU,
    // handled above through NVML).  Each LUID is named from its own D3DKMT
    // registry info, so two accelerators do not share one name.
    set<string> npuLuids;
    for (auto& e : engines) npuLuids.insert(e.first);
    for (auto& e : memDed)  npuLuids.insert(e.first);
    for (auto& e : memShr)  npuLuids.insert(e.first);
    int nidx = 0;
    for (const string& lk : npuLuids) {
        if (knownLuids.count(lk) || st.software_luids.count(lk)) continue;
        unsigned hi = 0, lo = 0;
        string name;
        unsigned vendor = 0;
        bool computeOnly = false;
        if (sscanf(lk.c_str(), "luid_0x%x_0x%x", &hi, &lo) == 2) {
            LUID l; l.HighPart = (LONG)hi; l.LowPart = lo;
            st.kmt.with(l, [&](XPU_KMT_HANDLE h) {
                struct { WCHAR Adapter[MAX_PATH], Bios[MAX_PATH], Dac[MAX_PATH], Chip[MAX_PATH]; } ri;
                memset(&ri, 0, sizeof(ri));
                if (st.kmt.info(h, XPU_KMTQAITYPE_ADAPTERREGISTRYINFO, &ri, sizeof(ri))) {
                    ri.Adapter[MAX_PATH - 1] = 0;
                    name = trim(w2u(ri.Adapter));
                }
                struct { UINT PhysicalAdapterIndex; UINT VendorID, DeviceID, SubVendorID, SubSystemID,
                         RevisionID, BusType; } ids;
                memset(&ids, 0, sizeof(ids));
                if (st.kmt.info(h, XPU_KMTQAITYPE_PHYSICALADAPTERDEVICEIDS, &ids, sizeof(ids)))
                    vendor = ids.VendorID;
                UINT at = 0;
                if (st.kmt.info(h, XPU_KMTQAITYPE_ADAPTERTYPE, &at, sizeof(at)))
                    computeOnly = (at & XPU_ADAPTERTYPE_COMPUTEONLY) != 0;
            });
        }
        if (vendor == 0x10DE) continue;              // a GPU in compute mode, not an NPU
        bool active = engines.count(lk) > 0;
        // A LUID seen only in Adapter Memory must prove it is a compute-only
        // (MCDM) device; otherwise it could be a virtual or indirect display.
        if (!active && (name.empty() || !computeOnly)) continue;
        Device n;
        n.index    = nidx;
        n.type     = "NPU";
        n.name     = !name.empty() ? tidy_name(name)
                   : st.npu_name.empty() ? ("Compute Accelerator (" + lk + ")") : st.npu_name;
        n.driver     = "mcdm";
        n.driver_ver = st.versions.npu_driver;
        n.bus_id     = lk;
        n.mem_kind   = "Shared";
        fill_engine_device(n, lk, false, false);
        if (!active) n.util_pct.set(0.0);        // no engine instance: nothing is running on it
        s.devices.push_back(n);
        nidx++;
    }
    // Fallback: some drivers expose the NPU as a "Neural" engine type on an
    // existing display adapter's LUID.  Only the neural engines are used, so
    // the row never duplicates the GPU's 3D / video counters.
    if (nidx == 0) {
        for (auto& e : engines) {
            if (!knownLuids.count(e.first)) continue;
            bool neural = false;
            for (auto& t : e.second) if (is_neural(t.first)) neural = true;
            if (!neural) continue;
            Device n;
            n.index    = nidx;
            n.type     = "NPU";
            n.name     = st.npu_name.empty() ? string("Neural Compute Engine") : st.npu_name;
            n.driver     = "wddm";
            n.driver_ver = st.versions.npu_driver;
            n.bus_id     = e.first;
            n.mem_kind   = "Shared";
            fill_engine_device(n, e.first, true, false);
            n.mem_used_mib.clear();          // memory belongs to the GPU row
            s.devices.push_back(n);
            nidx++;
        }
    }
}
#endif // Windows backend

// ============================================================================
//                              RENDERERS
// ============================================================================
static bool  g_color = false;

static const char* col_for(double pct) {
    if (!g_color) return "";
    if (pct >= 80) return "\x1b[31m";
    if (pct >= 50) return "\x1b[33m";
    return "\x1b[32m";
}
static const char* col_off() { return g_color ? "\x1b[0m" : ""; }

// [##########----------]  -> exactly inner+2 characters
static string util_bar(const Opt& u, int inner = 18) {
    if (!u.has) {
        int left  = (inner - 3) / 2;
        int right = inner - 3 - left;
        return "[" + string(left, ' ') + "N/A" + string(right, ' ') + "]";
    }
    double p = u.v < 0 ? 0 : (u.v > 100 ? 100 : u.v);
    int filled = (int)(inner * p / 100.0 + 0.5);
    string s = "[";
    for (int i = 0; i < inner; i++) s += (i < filled ? '#' : '-');
    return s + "]";
}

// ---- frame geometry --------------------------------------------------------
// Three columns separated by '|'.  Total line width = 1 + C1 + 1 + C2 + 1 + C3 + 1.
//
// The frame is 95 columns by default - the width every sample in docs/ was
// captured at, and the width a redirected file or a pipe always gets, so saved
// output stays diffable.  On a terminal wider than that, the surplus goes to
// the Name column and nothing else, because the name is the only field that
// ever needs more room.  Widen the window and a long name stops being elided;
// narrow it and the frame returns to 95.  Re-measured every frame, so a live
// resize takes effect on the next refresh.
static const int C1_MIN   = 45;                  // Idx + Name + Type
static const int C2       = 23;                  // clocks / utilization bar
static const int C3       = 23;                  // memory / util% + driver
static const int W_MIN    = C1_MIN + C2 + C3 + 2;   // 93 inner, 95 with the borders
static const int NAME_EXTRA_MAX = 60;            // past this a wide name is just hard to scan

static int C1     = C1_MIN;
static int W      = W_MIN;
static int NAME_W = C1_MIN - 11;                 // chars available for the device name
static int UNIT_W = W_MIN - 43;                  // sub-unit table's Unit column

// Terminal width in columns, or 0 when the output is not a terminal (a file, a
// pipe) or the size is unknown.
static int term_cols(FILE* o) {
#if IS_WINDOWS
    HANDLE h = (HANDLE)_get_osfhandle(_fileno(o));
    if (h == INVALID_HANDLE_VALUE) return 0;
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (!GetConsoleScreenBufferInfo(h, &csbi)) return 0;
    int cols = csbi.srWindow.Right - csbi.srWindow.Left + 1;
    return cols > 0 ? cols : 0;
#else
    if (!isatty(fileno(o))) return 0;
    struct winsize ws;
    if (ioctl(fileno(o), TIOCGWINSZ, &ws) != 0) return 0;
    return (int)ws.ws_col;
#endif
}

static int g_force_width = 0;     // --width, 0 = follow the terminal

static void update_geometry(FILE* o) {
    int cols = g_force_width > 0 ? g_force_width : term_cols(o);
    int extra = 0;
    // cols is the whole line including the two '|' borders.
    if (cols > W_MIN + 2) extra = min(cols - (W_MIN + 2), NAME_EXTRA_MAX);
    C1     = C1_MIN + extra;
    W      = C1 + C2 + C3 + 2;
    NAME_W = C1 - 11;
    UNIT_W = W - 43;    // 43 = 1 lead + 9 Device + 8 Util + 12 Clock + 12 Power + 1 trail
}

static void hr_plain(FILE* o, char fill = '-') {
    char edge = (fill == '=') ? '|' : '+';
    fputc(edge, o);
    for (int i = 0; i < W; i++) fputc(fill, o);
    fputc(edge, o);
    fputc('\n', o);
}
static void hr_cols(FILE* o, char fill, char edgeL = '|', char edgeR = '|') {
    fputc(edgeL, o);
    for (int i = 0; i < C1; i++) fputc(fill, o);
    fputc('+', o);
    for (int i = 0; i < C2; i++) fputc(fill, o);
    fputc('+', o);
    for (int i = 0; i < C3; i++) fputc(fill, o);
    fputc(edgeR, o);
    fputc('\n', o);
}
static void line1(FILE* o, const string& s) {
    fprintf(o, "|%s|\n", padTo(s, W).c_str());
}
static void line3(FILE* o, const string& a, const string& b, const string& c) {
    fprintf(o, "|%s|%s|%s|\n", padTo(a, C1).c_str(), padTo(b, C2).c_str(), padTo(c, C3).c_str());
}

// Fit a device name into the Name column.
//
// The overflow is cut from the END and marked with "...", which is what a name
// that is too long looks like everywhere else.  The Name column takes every
// column the terminal has past 95, so widening the window is what reveals the
// rest - there is no second copy of the name printed above the row.
static string fit_name(const string& name, size_t w) {
    if (name.size() <= w) return name;
    if (w <= 3) return name.substr(0, w);
    return name.substr(0, w - 3) + "...";
}

static void render_table(FILE* o, const Sample& s, bool show_subs, VersionsMode versions_mode) {
    update_geometry(o);
    const StackVersions& v = s.versions;
    auto val = [](const string& x) { return x.empty() ? string(NA) : x; };

    // Warnings go ABOVE the frame so the table itself stays clean.
    if (!s.power_hint.empty() && versions_mode != VersionsMode::Off)
        fprintf(o, "  WARN: %s\n", s.power_hint.c_str());

    // ------- identity, two lines --------------------------------------------
    hr_plain(o, '-');
    if (versions_mode == VersionsMode::Off) {
        line1(o, " " + padTo(sfmt("%s %s", XPU_TOP_NAME, XPU_TOP_VERSION), 30)
                + padL(XPU_TOP_COPYRIGHT, (size_t)(W - 32)) + " ");
    } else {
        // Two lines, five slots:
        //
        //   XPU-TOP 0.6.5        Linux - nvidia 580.95.05             CUDA 13.3
        //   5 devices / Ubuntu 24.04.3 LTS - kernel 6.14.0-32   Copyright 2026 ...
        //
        // Line 1 is what the tool is and what it is talking to: our version, the
        // platform and its GPU driver, and the compute runtime.  Line 2 is what
        // it found and what it is running on.
        string ident = sfmt("%s %s", XPU_TOP_NAME, XPU_TOP_VERSION);

        string driverline = s.platform;
        if (!v.gpu_driver.empty()) driverline += " - " + v.gpu_driver;

        // Each vendor has its own compute runtime, and only one of them is
        // meaningful on any given box: CUDA on NVIDIA, ROCm on AMD, Level Zero
        // on Intel.  The VENDOR chooses the label; the version only fills in the
        // value.  Selecting by "whichever version string is non-empty" would
        // label an NVIDIA workstation that happens to have a rocm-core package
        // installed as "ROCm", right beside a driver field reading "nvidia".
        // A vendor's own runtime reading N/A is real information: it means the
        // SDK is not installed, the normal state of a consumer Ryzen.
        string runtime;
        if      (v.gpu_vendor == "nvidia") runtime = "CUDA "       + val(v.cuda);
        else if (v.gpu_vendor == "amd")    runtime = "ROCm "       + val(v.rocm);
        else if (v.gpu_vendor == "intel")  runtime = "Level Zero " + val(v.level_zero);
        else if (!v.cuda.empty())          runtime = "CUDA "       + v.cuda;
        else if (!v.rocm.empty())          runtime = "ROCm "       + v.rocm;
        else                               runtime = "Level Zero " + val(v.level_zero);

        // "5 devices / Ubuntu 25.10 - kernel 6.17.0-41-generic"
        // "3 devices / Windows 11 Pro - build 26100"
        const size_t nd = s.devices.size();
        string found = to_string(nd) + (nd == 1 ? " device" : " devices");
        if (!v.os.empty())     found += " / " + v.os;
        if (!v.kernel.empty()) found += " - " + v.kernel;

        // Fixed left and right slots; the surplus from a widened frame goes to
        // the middle one, which holds the longest-running string.
        const size_t L = 26, R = 26;
        line1(o, " " + padTo(ident, L) + padTo(driverline, (size_t)W - 2 - L - R)
                + padL(runtime, R) + " ");
        line1(o, " " + padTo(found, (size_t)W - 2 - 28) + padL(XPU_TOP_COPYRIGHT, 28) + " ");
    }

    // ------- optional full stack inventory (-d) -------------------------------
    if (versions_mode == VersionsMode::Full) {
        hr_plain(o, '-');
        if (v.any_gpu()) {
            string l = " " + padTo("GPU Driver: " + val(v.gpu_driver), 40);
            // No cap: a Windows adapter name like "NVIDIA GeForce RTX 4090 Laptop
            // GPU" is 34 characters and a 30-column pad cut it mid-word, leaving
            // an unclosed parenthesis.  The line is ~71 columns in a frame of at
            // least 93, so there is room.
            if (!v.gpu_driver_desc.empty()) l += "(" + v.gpu_driver_desc + ") ";
            if (!v.gpu_driver_date.empty()) l += "date " + v.gpu_driver_date;
            line1(o, l);
            if (!v.gpu_firmware.empty()) line1(o, "   GPU Firmware: " + v.gpu_firmware);
        }
        if (v.any_npu()) {
            string l = " " + padTo("NPU Driver: " + val(v.npu_driver), 40);
            if (!v.npu_firmware.empty()) l += "FW: " + v.npu_firmware;
            else if (!v.npu_driver_date.empty()) l += "date " + v.npu_driver_date;
            line1(o, l);
        }
        if (v.any_ze())
            line1(o, " " + padTo("Level Zero: loader " + val(v.level_zero), 36)
                    + padTo("GPU " + val(v.level_zero_gpu), 28)
                    + "NPU " + val(v.level_zero_npu));
        if (!v.cuda.empty() || !v.nvml.empty())
            line1(o, " " + padTo("CUDA Driver: " + val(v.cuda), 36)
                    + "NVML " + val(v.nvml));
        if (!v.rocm.empty()) line1(o, " ROCm: " + v.rocm);
        if (!v.cpu_microcode.empty()) line1(o, " CPU Microcode: " + v.cpu_microcode);
        if (!v.wddm.empty())          line1(o, " WDDM: " + v.wddm);
    }
    hr_cols(o, '-');
    // Header cells use the same field widths as the data rows below, so every
    // label sits directly above the value it describes.
    line3(o, padTo(" Idx", 6) + padTo("Name", (size_t)NAME_W + 1) + padTo("Type", 4),
             padL("Clk Cur", 7) + " / " + padL("Clk Max", 8) + " MHz ",
             padL("Mem Use", 7) + " / " + padL("Mem Tot", 8) + " MiB ");
    line3(o, padL("Temp", 10) + "     " + padL("Power:Use", 12) + " / " + padL("Cap", 12) + "   ",
             "      Utilization      ",
             padL("Util%", 5) + "  " + padTo("Driver", 15) + " ");
    hr_cols(o, '=');

    if (s.devices.empty()) {
        line3(o, "  No supported device found", "", "");
    }

    for (const auto& d : s.devices) {
        // row 1
        string c1 = sfmt("%4d  ", d.index) + padTo(fit_name(d.name, NAME_W), NAME_W)
                  + " " + padTo(d.type, 4);
        string c2 = padL(fnum(d.clock_cur_mhz, "%.0f"), 7) + " / "
                  + padL(fnum(d.clock_max_mhz, "%.0f"), 8) + " MHz ";
        string c3 = padL(fnum(d.mem_used_mib, "%.0f"), 7) + " / "
                  + padL(fnum(d.mem_total_mib, "%.0f"), 8) + " MiB ";
        line3(o, c1, c2, c3);

        // row 2
        string temp  = d.temp_c.has        ? sfmt("%.0fC", d.temp_c.v)        : string(NA);
        string pw    = d.power_w.has       ? sfmt("%.1fW", d.power_w.v)       : string(NA);
        string cap   = d.power_limit_w.has ? sfmt("%.1fW", d.power_limit_w.v) : string(NA);
        string r1    = "  " + padL(temp, 8) + "     " + padL(pw, 12) + " / " + padL(cap, 12) + "   ";
        string bar   = " " + util_bar(d.util_pct, 19) + " ";
        string utils = d.util_pct.has ? sfmt("%.0f%%", d.util_pct.v) : string(NA);
        string r3    = padL(utils, 5) + "  " + padTo(d.driver, 15) + " ";

        if (g_color && d.util_pct.has) {
            fprintf(o, "|%s|%s%s%s|%s|\n",
                    padTo(r1, C1).c_str(),
                    col_for(d.util_pct.v), padTo(bar, C2).c_str(), col_off(),
                    padTo(r3, C3).c_str());
        } else {
            line3(o, r1, bar, r3);
        }

        // hybrid CPU breakdown: one line per core class
        for (const auto& cc : d.core_classes) {
            string l = "   " + padTo(cc.label, 11) + "x" + padTo(to_string(cc.count), 5)
                     + "util " + padL(cc.util_pct.has ? sfmt("%.0f%%", cc.util_pct.v) : string(NA), 6)
                     + "    clock " + padL(fnum(cc.clock_cur_mhz, "%.0f"), 6)
                     + " / " + padL(fnum(cc.clock_max_mhz, "%.0f"), 6) + " MHz";
            line1(o, l);
        }
        hr_cols(o, '-', '+', '+');
    }

    if (!show_subs) return;

    // ------- per-core grid -------
    for (const auto& d : s.devices) {
        if (d.type != "CPU" || d.subs.empty()) continue;
        vector<const SubUnit*> cores;
        for (const auto& su : d.subs) if (su.name.rfind("core", 0) == 0) cores.push_back(&su);
        if (cores.empty()) continue;
        hr_plain(o, '-');
        {
            string hdr = sfmt(" CPU Core Utilization (%%)  -  %d logical processors", (int)cores.size());
            if (!d.core_classes.empty()) {
                hdr += "  (";
                for (size_t k = 0; k < d.core_classes.size(); k++)
                    hdr += (k ? ", " : "") + to_string(d.core_classes[k].count)
                         + " " + d.core_classes[k].label;
                hdr += ")";
            }
            line1(o, hdr);
        }
        hr_plain(o, '=');

        // Grouped by core class when the CPU is hybrid, one flat block otherwise.
        vector<string> groups;
        if (d.core_classes.empty()) groups.push_back("");
        else for (const auto& cc : d.core_classes) groups.push_back(cc.key);

        // Each entry is "%3d:%4s " = 9 columns; the class label takes 11.
        const int per_row = max(4, (W - 11) / 9);
        for (const auto& gkey : groups) {
            string label = " ";
            for (const auto& cc : d.core_classes) if (cc.key == gkey) label = " " + padTo(cc.label, 10);
            string row  = label;
            string cont = string(label.size(), ' ');
            int n = 0;
            for (size_t i = 0; i < cores.size(); i++) {
                if (cores[i]->core_type != gkey) continue;
                row += sfmt("%3d:%s ", (int)i,
                            padL(cores[i]->util_pct.has ? sfmt("%.0f", cores[i]->util_pct.v)
                                                        : string(NA), 4).c_str());
                if (++n % per_row == 0) { line1(o, row); row = cont; }
            }
            if (trim(row).size()) line1(o, row);
        }
        hr_plain(o, '-');
        break;
    }

    // ------- sub-unit table -------
    vector<pair<string, const SubUnit*>> rows;
    for (const auto& d : s.devices) {
        for (const auto& su : d.subs) {
            if (d.type == "CPU" && su.name.rfind("core", 0) == 0) continue;   // shown in the grid
            rows.push_back({ su.owner, &su });
        }
    }
    if (rows.empty()) return;

    hr_plain(o, '-');
    line1(o, " Sub-units (engines / power domains)");
    line1(o, " " + padTo("Device", 9) + padTo("Unit", (size_t)UNIT_W) + padL("Util%", 8)
             + padL("Clock", 12) + padL("Power", 12));
    hr_plain(o, '=');
    for (auto& r : rows) {
        const SubUnit* su = r.second;
        string line = " " + padTo(r.first, 9) + padTo(su->name, (size_t)UNIT_W)
                    + padL(su->util_pct.has  ? sfmt("%.1f", su->util_pct.v)  : string(NA), 8)
                    + padL(su->clock_mhz.has ? sfmt("%.0f MHz", su->clock_mhz.v) : string(NA), 12)
                    + padL(su->power_w.has   ? sfmt("%.2f W", su->power_w.v)  : string(NA), 12);
        line1(o, line);
    }
    hr_plain(o, '-');
}

// ---------------------------------------------------------------- CSV -------
static const char* CSV_HEADER =
    "timestamp,platform,index,type,name,driver,driver_version,firmware_version,"
    "bus_id,memory_kind,"
    "util_pct,clock_cur_mhz,clock_max_mhz,"
    "mem_used_mib,mem_total_mib,mem_util_pct,"
    "power_w,power_limit_w,temp_c,"
    "p_core_count,p_core_util_pct,p_core_clock_cur_mhz,p_core_clock_max_mhz,"
    "e_core_count,e_core_util_pct,e_core_clock_cur_mhz,e_core_clock_max_mhz,"
    "lpe_core_count,lpe_core_util_pct,lpe_core_clock_cur_mhz,lpe_core_clock_max_mhz";

// Emits the four columns of one hybrid core class, or N/A when it is absent.
static string csv_core_class(const Device& d, const char* key) {
    const CoreClass* c = d.core_class(key);
    if (!c) return string(",") + NA + "," + NA + "," + NA + "," + NA;
    return "," + to_string(c->count)
         + "," + fnum(c->util_pct,      "%.2f")
         + "," + fnum(c->clock_cur_mhz, "%.0f")
         + "," + fnum(c->clock_max_mhz, "%.0f");
}

static void render_csv(FILE* o, const Sample& s) {
    for (const auto& d : s.devices) {
        fprintf(o, "%s,%s,%d,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s%s%s%s\n",
                s.timestamp.c_str(),
                s.platform.c_str(),
                d.index,
                d.type.c_str(),
                csvField(d.name).c_str(),
                csvField(d.driver).c_str(),
                csvField(d.driver_ver.empty()   ? NA : d.driver_ver).c_str(),
                csvField(d.firmware_ver.empty() ? NA : d.firmware_ver).c_str(),
                csvField(d.bus_id.empty() ? NA : d.bus_id).c_str(),
                csvField(d.mem_kind.empty() ? NA : d.mem_kind).c_str(),
                fnum(d.util_pct,      "%.2f").c_str(),
                fnum(d.clock_cur_mhz, "%.0f").c_str(),
                fnum(d.clock_max_mhz, "%.0f").c_str(),
                fnum(d.mem_used_mib,  "%.1f").c_str(),
                fnum(d.mem_total_mib, "%.1f").c_str(),
                fnum(d.mem_util_pct(),"%.2f").c_str(),
                fnum(d.power_w,       "%.3f").c_str(),
                fnum(d.power_limit_w, "%.3f").c_str(),
                fnum(d.temp_c,        "%.1f").c_str(),
                csv_core_class(d, "P").c_str(),
                csv_core_class(d, "E").c_str(),
                csv_core_class(d, "LP-E").c_str());
    }
}

// --------------------------------------------------------------- JSON -------
static string versions_json(const StackVersions& v) {
    auto f = [](const char* k, const string& val) {
        return string("\"") + k + "\":" + (val.empty() ? "null" : jstr(val));
    };
    return "{" + f("os", v.os)
         + "," + f("kernel", v.kernel)
         + "," + f("cpu_microcode", v.cpu_microcode)
         + "," + f("gpu_driver", v.gpu_driver)
         + "," + f("gpu_driver_desc", v.gpu_driver_desc)
         + "," + f("gpu_driver_date", v.gpu_driver_date)
         + "," + f("gpu_firmware", v.gpu_firmware)
         + "," + f("npu_driver", v.npu_driver)
         + "," + f("npu_driver_date", v.npu_driver_date)
         + "," + f("npu_firmware", v.npu_firmware)
         + "," + f("level_zero_loader", v.level_zero)
         + "," + f("level_zero_gpu", v.level_zero_gpu)
         + "," + f("level_zero_npu", v.level_zero_npu)
         + "," + f("wddm", v.wddm)
         + "," + f("cuda", v.cuda)
         + "," + f("nvml", v.nvml)
         + "," + f("rocm", v.rocm) + "}";
}

static string core_classes_json(const Device& d) {
    string o;
    for (size_t i = 0; i < d.core_classes.size(); i++) {
        const CoreClass& c = d.core_classes[i];
        o += (i ? "," : "");
        o += "{\"type\":" + jstr(c.key) + ",\"label\":" + jstr(c.label)
           + ",\"count\":" + to_string(c.count)
           + ",\"util_pct\":" + jnum(c.util_pct, 2)
           + ",\"clock_cur_mhz\":" + jnum(c.clock_cur_mhz, 0)
           + ",\"clock_max_mhz\":" + jnum(c.clock_max_mhz, 0) + "}";
    }
    return o;
}

// One JSON object per sample, one line per sample (JSON Lines / NDJSON).
static void render_json(FILE* o, const Sample& s, bool pretty) {
    const char* nl = pretty ? "\n" : "";
    const char* i1 = pretty ? "  " : "";
    const char* i2 = pretty ? "    " : "";
    const char* i3 = pretty ? "      " : "";

    fprintf(o, "{%s", nl);
    fprintf(o, "%s\"timestamp\":%s,%s",     i1, jstr(s.timestamp).c_str(), nl);
    fprintf(o, "%s\"platform\":%s,%s",      i1, jstr(s.platform).c_str(), nl);
    fprintf(o, "%s\"host\":%s,%s",          i1, jstr(s.host_note).c_str(), nl);
    fprintf(o, "%s\"system_power_w\":%s,%s",i1, jnum(s.system_power_w, 3).c_str(), nl);
    fprintf(o, "%s\"versions\":%s,%s", i1, versions_json(s.versions).c_str(), nl);
    fprintf(o, "%s\"devices\":[%s", i1, nl);
    for (size_t k = 0; k < s.devices.size(); k++) {
        const Device& d = s.devices[k];
        fprintf(o,
            "%s{\"index\":%d,\"type\":%s,\"name\":%s,\"driver\":%s,"
            "\"driver_version\":%s,\"firmware_version\":%s,\"bus_id\":%s,"
            "\"memory_kind\":%s,\"util_pct\":%s,\"clock_cur_mhz\":%s,\"clock_max_mhz\":%s,"
            "\"mem_used_mib\":%s,\"mem_total_mib\":%s,\"mem_util_pct\":%s,"
            "\"power_w\":%s,\"power_limit_w\":%s,\"temp_c\":%s,\"core_classes\":[%s],\"subunits\":[",
            i2, d.index,
            jstr(d.type).c_str(), jstr(d.name).c_str(), jstr(d.driver).c_str(),
            jstr(d.driver_ver.empty()   ? NA : d.driver_ver).c_str(),
            jstr(d.firmware_ver.empty() ? NA : d.firmware_ver).c_str(),
            jstr(d.bus_id.empty() ? NA : d.bus_id).c_str(),
            jstr(d.mem_kind.empty() ? NA : d.mem_kind).c_str(),
            jnum(d.util_pct, 2).c_str(),
            jnum(d.clock_cur_mhz, 0).c_str(),
            jnum(d.clock_max_mhz, 0).c_str(),
            jnum(d.mem_used_mib, 1).c_str(),
            jnum(d.mem_total_mib, 1).c_str(),
            jnum(d.mem_util_pct(), 2).c_str(),
            jnum(d.power_w, 3).c_str(),
            jnum(d.power_limit_w, 3).c_str(),
            jnum(d.temp_c, 1).c_str(),
            core_classes_json(d).c_str());
        for (size_t j = 0; j < d.subs.size(); j++) {
            const SubUnit& su = d.subs[j];
            fprintf(o, "%s{\"name\":%s,\"core_type\":%s,\"util_pct\":%s,"
                       "\"clock_mhz\":%s,\"clock_max_mhz\":%s,\"power_w\":%s}",
                    j ? "," : "",
                    jstr(su.name).c_str(),
                    su.core_type.empty() ? "null" : jstr(su.core_type).c_str(),
                    jnum(su.util_pct, 2).c_str(),
                    jnum(su.clock_mhz, 0).c_str(),
                    jnum(su.clock_max_mhz, 0).c_str(),
                    jnum(su.power_w, 3).c_str());
        }
        (void)i3;
        fprintf(o, "]}%s%s", (k + 1 < s.devices.size()) ? "," : "", nl);
    }
    fprintf(o, "%s]%s}\n", i1, nl);
}

// ============================================================================
//                                  CLI
// ============================================================================
static void print_help(FILE* o) {
    fprintf(o,
"%s %s - unified CPU / GPU / NPU monitor for Intel, AMD and NVIDIA\n"
"%s\n"
"\n"
"USAGE\n"
"  xpu-top [OPTIONS]\n"
"\n"
"OPTIONS\n"
"  -i, --interval SEC     Sampling interval in seconds (default: 1.0, min: 0.1)\n"
"  -l, --loop             Refresh continuously until Ctrl+C (default: one\n"
"                         snapshot, then exit)\n"
"  -n, --count N          Take N samples, then exit.  0 = run until Ctrl+C\n"
"      --once             Shorthand for --count 1 (the default)\n"
"  -f, --format FMT       Output format: table (default) | csv | json\n"
"  -o, --output FILE      Write output to FILE instead of stdout (append mode)\n"
"      --no-header        CSV: suppress the header line\n"
"      --no-subunits      table: hide the per-core grid and sub-unit table\n"
"  -d, --versions         table: add the full driver / firmware / Level Zero\n"
"                         detail block under the header\n"
"      --no-versions      table: reduce the header to one line (no OS, power or\n"
"                         Level Zero fields)\n"
"      --pretty           json: pretty-print instead of one object per line\n"
"      --color            Colorize the utilization bars in table mode\n"
"      --no-clear         table: do not clear the screen between samples\n"
"  -w, --width COLS       table: force the frame width instead of following the\n"
"                         terminal (min 95).  A redirected file or a pipe always\n"
"                         gets 95 so saved output stays diffable.\n"
"      --engines          Linux xe (Battlemage, Lunar/Panther Lake): open the\n"
"                         per-engine counters.  Off by default: the xe PMU holds\n"
"                         the GT awake (out of C6) while they are open, which\n"
"                         raises the very power and temperature being measured,\n"
"                         and wakes / keeps awake a runtime-suspended dGPU.\n"
"  -L, --list             List detected devices once and exit\n"
"  -h, --help             Show this help and exit\n"
"  -V, --version          Show version and exit\n"
"\n"
"DRIVER / FIRMWARE VERSIONS  (shown in the table header, --no-versions hides it)\n"
"  The header is two lines: what the tool is and what it is talking to, then\n"
"  what it found and what it is running on.\n"
"    XPU-TOP 0.6.5        Linux - nvidia 580.95.05                    CUDA 13.0\n"
"    3 devices / Ubuntu 24.04.3 LTS - kernel 6.14.0-32   Copyright 2026 Circulus Inc\n"
"  The right-hand slot names the compute runtime that belongs to THIS machine's\n"
"  GPU - CUDA on NVIDIA, ROCm on AMD, Level Zero on Intel - so only the one that\n"
"  can be meaningful is shown.\n"
"  On a machine with both an integrated and a discrete GPU the header describes\n"
"  the DISCRETE one - its driver version and its compute runtime.  It is the card\n"
"  doing the work, and enumeration order is not a ranking: on an Intel-iGPU plus\n"
"  Radeon laptop, card0 is the iGPU.  Every GPU still gets its own row below.\n"
"  Linux   OS name        /etc/os-release PRETTY_NAME\n"
"          CPU microcode  /sys/devices/system/cpu/cpu0/microcode/version\n"
"          GPU driver     DRM_IOCTL_VERSION on /dev/dri/renderD* -> \"xe 1.1.0\"\n"
"                         (this is the DRM uAPI version; Linux has no vendor\n"
"                          build number for an in-tree kernel driver)\n"
"          GPU firmware   debugfs gt*/uc/guc_info + huc_info  (needs root)\n"
"          NPU driver     /sys/module/intel_vpu/version\n"
"          NPU firmware   debugfs accel/<BDF>/fw_version      (needs root)\n"
"          ROCm           /opt/rocm/.info/version  (AMD compute runtime)\n"
"          Level Zero     soname of libze_loader.so.1, libze_intel_gpu.so.1 and\n"
"                         libze_intel_npu.so.1 (libze_intel_vpu.so.1 before 1.16)\n"
"  Windows GPU driver     D3DKMT KMTQAITYPE_UMD_DRIVER_VERSION, then DXGI\n"
"                         CheckInterfaceSupport, then the display class registry\n"
"                         key -> \"32.0.101.5768\" plus the driver date\n"
"          NPU driver     Compute Accelerator class registry key\n"
"          Level Zero     ze_loader.dll VERSIONINFO; per-adapter availability\n"
"                         from the LevelZeroDriverPath value\n"
"          WDDM           D3DKMT KMTQAITYPE_DRIVERVERSION\n"
"          CPU microcode  HKLM CentralProcessor\\0 \"Update Revision\"\n"
"\n"
"AMD SUPPORT (Ryzen, Radeon, Ryzen AI)\n"
"  Ryzen CPU    util /proc/stat; clock cpufreq (see IDLE CORE CLOCKS below);\n"
"               temperature k10temp, preferring Tdie over Tctl (Zen 5 has only\n"
"               Tctl), else the hottest core in the APU's gpu_metrics table\n"
"               (upstream k10temp binds Strix Halo from 6.18); power RAPL\n"
"               package-0 (the powercap control type is still named intel-rapl\n"
"               on AMD) or the perf power/energy-pkg event.  The powercap \"core\"\n"
"               zone on AMD is ONE core's energy - the driver reads the per-core\n"
"               MSR on the package's lead CPU only - so it is labelled \"one core\n"
"               only\" and never used as CPU power.  AMD RAPL has no power limit;\n"
"               EPYC gets socket power and the cap from amd_hsmp_hwmon (6.16+,\n"
"               no root), otherwise the cap is N/A.  Zen 6 client parts (7.4+)\n"
"               get HSMP but no hwmon, so they stay on RAPL.  Zen 6 max clocks\n"
"               the kernel hardcodes for every SKU (5025 / 3524 / 2399 MHz) are\n"
"               shown as N/A rather than as the part's rating.\n"
"  Zen 5 / 5c   CPUID leaf 0x80000026, EAX bit 30 then EBX[31:28] read with the\n"
"               thread pinned to each core - the same source the kernel uses.\n"
"               Linux exposes it only through root-only debugfs.  Dense Zen*c\n"
"               cores are grouped under the E-core label.\n"
"  Radeon       util gpu_busy_percent and mem_busy_percent; pcie_bw for link\n"
"               throughput (a one-second window the driver measures inside the\n"
"               read, shown as an upper bound); memory mem_info_vram_*; clock\n"
"               hwmon freq1_input with the peak from pp_dpm_sclk; power hwmon\n"
"               power1_average (the only one RDNA4 has) or power1_input, and\n"
"               power1_cap; temperature by hwmon temp*_label (edge / junction /\n"
"               mem); fan1_input.  All world-readable - no root needed.  A\n"
"               runtime-suspended card is reported as such and not read.\n"
"  Radeon iGPU  An APU is recognised by its gpu_metrics format (2.x / 3.x),\n"
"               not by VRAM size - a Strix Halo can have a 96 GiB carveout.\n"
"               MI300A (1002:74a0) is an APU with the 1.x layout and is special-\n"
"               cased.  Its hwmon power1 is the SOCKET (CPU + GPU + NPU, plus a\n"
"               SmartShift dGPU where there is one), so it is\n"
"               shown as a socket line and never as GPU power; the GPU row takes\n"
"               the GFX-only figure from gpu_metrics 3.0 (Ryzen AI 300 and\n"
"               later), or N/A.  Memory: the larger of GTT and the VRAM carveout\n"
"               takes the row, the other is listed - the pools are never summed.\n"
"  APU watts    WITHOUT root: gpu_metrics is world-readable, so the CPU row\n"
"  (no root)    takes the APU package power (cores + GPU + NPU + SoC, the\n"
"               scope of Intel's RAPL package) on Ryzen AI 300 / Strix Halo /\n"
"               Krackan, with a cores-only estimate beside it.  Phoenix, Hawk\n"
"               Point and Rembrandt (gpu_metrics 2.1) give per-core power and\n"
"               temperature only.  Their socket power is a 16-bit mW field that\n"
"               wraps at 65.5 W (an 8700G at 80 W would read 14 W), so it is\n"
"               not shown.  Desktop Ryzen without an iGPU has no unprivileged\n"
"               power source at all: use CAP_PERFMON or root.\n"
"  Radeon       also, all world-readable: VBIOS (firmware column), memory clock,\n"
"  detail       core voltage, power-limit range, fan max, video engine busy,\n"
"               PCIe link (from pp_dpm_pcie), VRAM vendor; k10temp per-CCD\n"
"               temperatures on Ryzen 7000/9000, Threadripper and EPYC.\n"
"  ROCm         the AMD counterpart to CUDA and Level Zero, read from a FILE and\n"
"               never a dlopen: /opt/rocm/.info/version (rocm-core, mode 0644),\n"
"               then $ROCM_PATH, then the ROCm 10 per-release core-X.Y/ layout,\n"
"               then /opt/rocm-*/, then librocm-core.so.1.0.N for\n"
"               distro-native packages that ship no .info directory.  Versions\n"
"               compare numerically, so 10.0 ranks above 7.2.\n"
"               hipRuntimeGetVersion() is deliberately NOT used: every HIP entry\n"
"               point runs HIP_INIT, which brings up the whole runtime, opens\n"
"               /dev/kfd and every render node, and wakes a suspended dGPU.\n"
"               Asking for a version string must not do that.  Note also that\n"
"               the ROCm release (6.4.1) is not the HIP version (60441134),\n"
"               whose patch field is a build date stamp; only the release is\n"
"               shown.  No ROCm installed - the normal state of a consumer\n"
"               Ryzen - reports N/A, which is real information, not a gap.\n"
"  CPU names    /proc/cpuinfo gives AMD parts two suffixes Intel does not:\n"
"               \"AMD Ryzen 7 7840U w/ Radeon 780M Graphics\" names the iGPU, and\n"
"               \"AMD Ryzen 9 9950X 16-Core Processor\" the core count.  Both are\n"
"               already shown elsewhere in the table - the iGPU has its own GPU\n"
"               row, and the core grid states the processor count exactly - and\n"
"               both push the name past the name column, which then repeats it\n"
"               on a wrapped line above.  Both are dropped, so an AMD name reads\n"
"               like an Intel one and fits on a single row - a Threadripper PRO\n"
"               7995WX included.\n"
"  Long names   The frame follows the terminal: the Name column takes whatever\n"
"               width is available past 95 columns, so widening the window is\n"
"               what reveals a long name.  Anything that still does not fit is\n"
"               cut at the end and marked \"...\".\n"
"  Ryzen AI NPU amdxdna appears under /sys/class/accel like Intel's NPU.  It is\n"
"               PCI vendor 1022 (not 1002), and one device ID covers several\n"
"               dies that only the firmware can tell apart, so the name comes\n"
"               from the driver's sysfs vbnv (\"NPU Strix Halo\" -> Strix Halo\n"
"               NPU); without it, the family (Ryzen AI NPU (XDNA 2)).\n"
"               Utilization (mean of the per-column activity), power and clock\n"
"               come from the APU's gpu_metrics 3.0 table, which is world-\n"
"               readable and does not wake the NPU - the amdxdna sensor ioctl\n"
"               resumes it on every call and is not used.\n"
"\n"
"NVIDIA SUPPORT (GeForce, RTX PRO, datacenter, DGX Spark, Jetson)\n"
"  Interface    NVML, resolved at run time with dlopen(\"libnvidia-ml.so.1\") or\n"
"               LoadLibrary(\"nvml.dll\").  xpu-top never links against it, so the\n"
"               same binary runs unchanged on a machine with no NVIDIA driver.\n"
"               A GPU NVML returns no handle for (pre-Turing on driver 590+,\n"
"               which needs the 580 legacy branch; a card hidden by permissions\n"
"               or a container) is still listed, by name, with that reason.\n"
"               MIG: whole-GPU utilization is not reported by NVML, and a line\n"
"               says so.  NVML_MPS_DEVICE_ENUMERATION is cleared before NVML\n"
"               starts, so MPS locality domains are never listed as GPUs; two\n"
"               handles on one PCI address get N/A memory and utilization.\n"
"               The unsuffixed libnvidia-ml.so is deliberately NOT tried: on a\n"
"               CUDA-toolkit machine that name resolves to a stub.\n"
"  Metrics      util GetUtilizationRates; memory GetMemoryInfo_v2; temperature\n"
"               GetTemperatureV (GetTemperature is deprecated as of NVML 13);\n"
"               power GetPowerUsage with GetEnforcedPowerLimit as the cap - the\n"
"               same figure nvidia-smi prints after the slash; clocks\n"
"               GetClockInfo(SM/MEM); fan GetFanSpeed.  All unprivileged.\n"
"  Detail       also unprivileged, each shown only where the GPU supports it:\n"
"               VBIOS (firmware column); architecture, CUDA cores, bus width;\n"
"               P-state and why the clocks are limited (power cap, thermal,\n"
"               HW slowdown ...); interval-average power from the energy\n"
"               counter; power-limit default and range; slowdown / shutdown\n"
"               temperatures; memory temperature (HBM parts); PCIe link and\n"
"               traffic; encoder / decoder / JPEG / OFA busy; every fan; ECC and\n"
"               remapped rows; Grace module power (CPU+GPU+memory).\n"
"  Windows      DXGI stays authoritative for adapter identity and PDH for the\n"
"               per-engine breakdown; NVML supplies watts, the cap, die\n"
"               temperature and board clocks, which WDDM has no interface for.\n"
"               The two are paired by PCI bus address, not device ID, so two\n"
"               identical cards cannot swap readings.\n"
"  Unified      On an ARM SOC part - DGX Spark (GB10), Jetson Thor, Jetson Orin\n"
"  memory       - the GPU is integrated and shares ONE memory pool with the CPU.\n"
"               There is no framebuffer, which is why NVML answers\n"
"               NVML_ERROR_NOT_SUPPORTED to the memory query and why nvidia-smi\n"
"               itself prints \"Memory-Usage: Not Supported\" there.  That pool is\n"
"               the GPU's memory, so the GPU row reports exactly what the CPU row\n"
"               reports, read the same way (MemTotal, and MemTotal-MemAvailable\n"
"               for used).  The two rows showing the same figure is the correct\n"
"               answer, not a bug.\n"
"               Thor runs the open-RM driver on PCI and takes the NVML path like\n"
"               a desktop card; Orin has no NVML and takes the sysfs path below.\n"
"               On Thor, NVML reports clocks and power as unsupported, so they\n"
"               come from GPC devfreq and the VDD_GPU rail instead.\n"
"  Grace CPU    power is NOT available on GB10: NVIDIA has stated there is no\n"
"               method to monitor CPU power and no plan to expose the rails, so\n"
"               the field is N/A.  Server Grace (GH200/GB200) does have an ACPI\n"
"               power meter, read from hwmon power1_average (microwatts, not an\n"
"               energy counter), selected by power1_oem_info and summed across\n"
"               sockets.  \"Grace Power Socket N\" (socket total incl. DRAM) is\n"
"               preferred; \"CPU Power Socket N\" (CPU rail only) is used only\n"
"               without it - never both, as the rail is inside the total.  A\n"
"               meter labelled \"Module\" is rejected - it includes the GPU.\n"
"  Jetson Orin  has no NVML at all (NVIDIA: \"NVML is not supported on Jetson\"),\n"
"               and its GPU is nvgpu on host1x, not a DRM driver - the DRM card\n"
"               node is the Tegra display controller and is excluded.  Read from\n"
"               sysfs instead: devfreq cur/max_freq in Hz, load in PER-MILLE\n"
"               (the node is 10 x percentage), thermal zones in millidegrees,\n"
"               and INA3221 rails, which expose no power attribute at all - the\n"
"               watts are in<c>_input(mV) x curr<c>_input(mA) for channels 1-3\n"
"               (in4-in7 are shunt voltages, not rails).  An INA238 does have\n"
"               power1_input, in microwatts.  A rail that also feeds something\n"
"               else - VDD_CPU_GPU_CV, VDD_GPU_SOC - is shown, labelled, and\n"
"               never claimed as either device's power.  A VIN / VDD_IN /\n"
"               POM_5V_IN rail is the board input; otherwise the line is the\n"
"               sum of the monitored rails.  Rails are read on Tegra only.\n"
"\n"
"HYBRID CPUs (Alder Lake and newer)\n"
"  P-cores, E-cores and the Low-Power E-core island are detected and reported\n"
"  separately: a summary line per class in the table, a grouped core grid, and\n"
"  dedicated p_/e_/lpe_ columns in CSV plus a core_classes array in JSON.\n"
"  Linux  : /sys/devices/cpu_core, cpu_atom and cpu_lowpower (perf hybrid PMU;\n"
"           cpu_lowpower, kernel 6.13+, holds Arrow Lake-H's Crestmont LP-E\n"
"           island), or /sys/devices/system/cpu/types/*/cpumap.  Atom cores\n"
"           with no level-3 cache are the off-ring LP-E island (Meteor Lake,\n"
"           Lunar Lake, Panther Lake).  When the kernel predates the chip -\n"
"           Panther Lake before 6.15, Wildcat Lake before 6.18, Nova Lake\n"
"           before 7.0 - CPUID leaf 0x1A is read on each core instead.\n"
"  Windows: GetLogicalProcessorInformationEx EfficiencyClass - highest class is\n"
"           P, lowest is LP-E when three classes are reported.\n"
"  A non-hybrid CPU reports no core classes and every p_/e_/lpe_ column is N/A.\n"
"\n"
"IDLE CORE CLOCKS (x86 Linux)\n"
"  cpuinfo_avg_freq and scaling_cur_freq both end in arch_freq_get_on_cpu(),\n"
"  which measures APERF/MPERF over the last scheduler tick.  A core idle for\n"
"  more than 20 ms has no recent tick, and the kernel then returns the last\n"
"  requested clock or the base clock - a number that was never measured.  A\n"
"  core that was busy less than 2%% of the interval therefore shows N/A for its\n"
"  clock and is left out of the averages; a sub-unit line counts them.  On a\n"
"  fully idle machine the CPU clock is N/A, which is the honest answer.  This\n"
"  narrows the problem rather than closing it: a core busy a few percent can\n"
"  still have had no tick in the 20 ms before the read.\n"
"  Package temperature: from Linux 7.4 coretemp reports \"no data\" when the\n"
"  hardware marks the reading invalid; that is shown as N/A, not replaced by\n"
"  another thermal zone.\n"
"\n"
"TABLE WIDTH\n"
"  The frame is 95 columns by default and grows with the terminal, up to 155.\n"
"  Every extra column goes to the Name field, which is the only one that ever\n"
"  needs more room, so widening the window reveals names the narrow frame cut\n"
"  with \"...\".  A live resize takes effect on the next refresh.  Output that is NOT a\n"
"  terminal - a pipe, or -o FILE - is always 95 columns, so saved runs stay\n"
"  comparable and diffable.  -w COLS overrides all of this.\n"
"\n"
"OUTPUT FORMATS\n"
"  table   nvidia-smi style live view (default when stdout is a terminal)\n"
"  csv     one line per device per sample, streamed and flushed immediately\n"
"  json    one JSON object per sample (NDJSON), streamed and flushed\n"
"\n"
"CSV COLUMNS (identical on Linux and Windows; unavailable values are N/A)\n"
"  %s\n"
"\n"
"EXAMPLES\n"
"  xpu-top                          One snapshot, then exit\n"
"  xpu-top -l                       Live table, refreshed every second\n"
"  xpu-top -l -i 2                  Live table, 2 second refresh\n"
"  xpu-top -f csv -l -o log.csv     Stream CSV to a file until Ctrl+C\n"
"  xpu-top -f json -n 60 -i 1       60 JSON samples, one per second\n"
"  xpu-top -f json --pretty         One pretty-printed JSON snapshot\n"
"  xpu-top --no-subunits            Table without the per-core grid\n"
"  xpu-top -f csv -l | your_tool    Pipe the live stream into another program\n"
"\n"
"METRIC AVAILABILITY\n"
"  Every metric uses the same schema on both operating systems.  A value the\n"
"  platform cannot provide is reported as N/A (null in JSON).\n"
"\n"
"                       Linux (Ubuntu 24.04/26.04)    Windows 10/11\n"
"  CPU util             /proc/stat                    PDH Processor Information\n"
"  CPU core types       cpu_core / cpu_atom sysfs     EfficiencyClass (WinAPI)\n"
"  CPU clock cur/max    cpufreq sysfs                 base x PDH %% Perf / N/A\n"
"  CPU memory           /proc/meminfo                 GlobalMemoryStatusEx\n"
"  CPU power            RAPL energy_uj (needs root)   N/A (system Power Meter,\n"
"                                                     if any, is a sub-unit)\n"
"  CPU power cap        RAPL constraint_0 (no root);  N/A\n"
"                       EPYC: amd_hsmp_hwmon\n"
"  CPU temperature      hwmon coretemp / thermal zone N/A (ACPI zones listed\n"
"                                                     as sub-units, not the die)\n"
"  GPU util             xe/i915 idle residency        PDH GPU Engine\n"
"  GPU clock cur/max    xe/i915 freq sysfs            D3DKMT NODEPERFDATA\n"
"  GPU memory total     xe/i915 query ioctl (dGPU)     PDH GPU Adapter Memory + DXGI\n"
"  GPU memory used      same ioctl, needs CAP_PERFMON  PDH GPU Adapter Memory\n"
"  GPU temperature      card hwmon                    D3DKMT ADAPTERPERFDATA\n"
"  GPU power (watts)    card hwmon or RAPL uncore     N/A (no public API exists;\n"
"                                                     Windows reports %% of TDP,\n"
"                                                     shown as a sub-unit row)\n"
"  GPU fan / mem clock  hwmon fan1_input              D3DKMT ADAPTERPERFDATA\n"
"  NPU util             ivpu npu_busy_time_us, else   PDH GPU Engine (MCDM LUID)\n"
"                       power/runtime_active_time;\n"
"                       amdxdna: APU gpu_metrics\n"
"  NPU clock max        ivpu GET_PARAM CORE_CLOCK_RATE N/A\n"
"  NPU power            AMD: APU gpu_metrics (Intel:  N/A\n"
"                       no NPU energy counter)\n"
"\n"
"  NVIDIA GPUs are read through NVML on both operating systems, so util, memory,\n"
"  clocks, temperature, watts and the power cap are all available on Linux AND\n"
"  Windows - the one place where Windows is not missing the watt columns.\n"
"\n"
"NOTES\n"
"  * Linux power: watts come from the RAPL energy counter, which has been\n"
"    root-only since CVE-2020-8694.  Without root the power column is N/A while\n"
"    the power *limit* still shows, because the limit file is world-readable.\n"
"      sudo xpu-top                       # simplest\n"
"      sudo chmod a+r /sys/class/powercap/intel-rapl:*/energy_uj   # per boot\n"
"    xpu-top computes exactly what this shell one-liner does, per domain:\n"
"      E1=$(cat .../intel-rapl:0/energy_uj); sleep 1; E2=$(cat .../energy_uj)\n"
"      watts = (E2 - E1) / 1000000\n"
"    package-* domains are summed for the CPU; the \"uncore\" sub-domain is the\n"
"    integrated GPU's share and is shown on the GPU row.  Where both the MSR\n"
"    and MMIO backends export the same domain, only one is counted.\n"
"  * Device names: an NVIDIA GPU is named by NVML and a Windows adapter by DXGI;\n"
"    those are authoritative and no table overrides them.  For everything else\n"
"    xpu-top carries about 2,200 compiled-in Intel, AMD and NVIDIA graphics\n"
"    device IDs, generated from a current upstream pci.ids.  Resolution order:\n"
"    the built-in table, then the installed /usr/share/hwdata/pci.ids when it\n"
"    returns something model-specific, then \"Vendor Graphics [8086:xxxx]\".\n"
"    The built-in table comes first because the installed copy is of arbitrary\n"
"    vintage - a March 2025 copy has no entry at all for an Arc Pro B70, an\n"
"    R9700, an RTX 5090, a GB10 or a Jetson Thor - and because it is normalised\n"
"    (see below).  The installed file is still the fallback that covers silicon\n"
"    newer than the snapshot compiled in here.\n"
"  * Device name normalisation: pci.ids writes a marketing alias in brackets\n"
"    after the codename, and taking only the bracket throws away the useful\n"
"    half whenever the alias names no model:\n"
"        Panther Lake [Arc B390]        ->  Arc B390\n"
"        Panther Lake [Intel Graphics]  ->  Panther Lake Graphics\n"
"        Wildcat Lake [Intel Graphics]  ->  Wildcat Lake Graphics\n"
"    An alias with no digit in it names no part - \"Intel Graphics\" is shared by\n"
"    nine generations of silicon - so the codename in front of it is kept.  The\n"
"    boilerplate every vendor pads these strings with (\"Integrated Graphics\n"
"    Controller\", a \"Core Ultra NNN Series Processors\" prefix, a trailing\n"
"    \" GPU\") is dropped, which is how 8086:64a0 reads \"Arc Graphics 130V/140V\"\n"
"    rather than a 60-character sentence.  Both the compiled table and the\n"
"    runtime pci.ids parser apply the same rule, so they cannot disagree.\n"
"  * NPU names: pci.ids names an NPU after the marketing series (\"Core Ultra\n"
"    Processors (Series 3) NPU\") and never after the die.  The die name is in\n"
"    the file, though - on the GPU rows of the same device-ID family - so it is\n"
"    DERIVED rather than guessed, and only when every GPU sibling agrees:\n"
"        8086:b03e  b0xx is unanimously Panther Lake  ->  Panther Lake NPU\n"
"        8086:643e  64xx is unanimously Lunar Lake    ->  Lunar Lake NPU\n"
"        8086:7d1d  7dxx spans Meteor Lake and Arrow Lake, so the marketing\n"
"                   name stays  ->  Core Ultra 200H/200V NPU\n"
"    A family that does not speak with one voice keeps what upstream says.\n"
"    CPU names need no table: they come from /proc/cpuinfo or the registry.\n"
"  * Linux per-engine GPU busy: i915 and xe each register a perf PMU (rcs0,\n"
"    vcs0, vecs0, bcs0, ccs0 ...) - the source intel_gpu_top and gputop use.\n"
"    i915 counts busy nanoseconds (\"-busy\" events, .unit ns); xe counts\n"
"    engine-active-ticks against engine-total-ticks, with the engine chosen by\n"
"    the gt / engine_class / engine_instance fields its format/ directory\n"
"    publishes, and busy = d(active) / d(total).  An i915 event in any unit\n"
"    but ns is skipped rather than misread.  xe counters are OPT-IN (--engines):\n"
"    an open xe engine event holds GT forcewake, keeping the GT out of C6 -\n"
"    and its power and temperature up - while xpu-top runs.  With --engines\n"
"    the GT and card figures become the busiest engine, since idle residency\n"
"    is then meaningless.  Needs CAP_PERFMON or\n"
"    kernel.perf_event_paranoid <= 0; without it the aggregate GT figure from\n"
"    idle residency is still shown.  amdgpu has no engine PMU; its\n"
"    gpu_busy_percent and mem_busy_percent cover the same ground.\n"
"  * Linux VRAM: mainline exposes NO sysfs path for Intel VRAM, so xpu-top uses\n"
"    DRM_IOCTL_XE_DEVICE_QUERY / DRM_IOCTL_I915_QUERY on the render node.  The\n"
"    total needs no privileges.  \"used\" is gated on CAP_PERFMON in i915 and\n"
"    in xe up to kernel 6.17 (a zero is then \"not allowed\", shown as N/A);\n"
"    xe fills it for everyone from 6.18.  Integrated GPUs have no VRAM at\n"
"    all - their memory is the system RAM already reported on the CPU row.\n"
"  * Linux Intel NPU power: NOT AVAILABLE, on either OS, by design of the\n"
"    hardware interfaces.  The ivpu driver registers no hwmon and exposes no energy\n"
"    attribute (verified against drivers/accel/ivpu, v6.12..master), and RAPL\n"
"    has no NPU domain - its enum is package/core/uncore/dram/psys only.  The\n"
"    package and psys domains do include NPU activity but cannot be decomposed,\n"
"    so xpu-top reports N/A rather than attributing SoC power to the NPU.\n"
"    What the NPU does expose: busy time, memory in use, and current/max/min/\n"
"    efficient frequency.\n"
"  * Linux integrated GPU power: i915 and xe register hwmon only for discrete\n"
"    parts, so an iGPU's watts come from the RAPL \"uncore\" domain (PP1, the\n"
"    graphics power plane) and its cap from that domain's own PL1 constraint,\n"
"    which is world-readable even when energy_uj is not.\n"

"  * Linux power without root: the same RAPL counters are exposed on the perf\n"
"    \"power\" PMU (energy-pkg, energy-gpu), which needs only CAP_PERFMON or\n"
"    kernel.perf_event_paranoid <= 0.  xpu-top opens those automatically when\n"
"    the sysfs counters are closed.  Grant it once, to this binary only:\n"
"      sudo setcap cap_perfmon+ep \"$(command -v xpu-top)\"   # install.sh does this\n"
"    (re-run after every reinstall; ignored on nosuid mounts), or system-wide:\n"
"      sudo sysctl -w kernel.perf_event_paranoid=0\n"
"  * Linux GPU power cap: taken from hwmon power1_max (card sustained PL1).  A\n"
"    read of 0 means PL1 is disabled, not 0 W, so xpu-top falls back to\n"
"    power1_rated_max and then power1_cap.  power1_crit is the I1 overcurrent\n"
"    protection point - an unrelated quantity, often about twice PL1 - and is\n"
"    reported as a sub-unit row rather than used as the cap.\n"
"  * Linux temperature: the CPU package sensor comes from hwmon coretemp.  A\n"
"    discrete GPU has its own hwmon sensor, matched by label - Battlemage has\n"
"    no temp1 at all: temp2 is \"pkg\" (the row value), temp3 \"vram\".  An\n"
"    integrated Intel GPU has none, so its temperature is N/A by design rather\n"
"    than borrowing the CPU value - or another card's: on a Panther Lake +\n"
"    Arc machine both are \"xe\", and a hwmon is only ever read for the card\n"
"    it belongs to.  Battlemage power: xe has no power*_input, so watts come\n"
"    from energy1_input (card), or energy2_input (package) where that is the\n"
"    only channel.\n"
"  * Linux: NPU access may require membership in the 'render' group:\n"
"      sudo usermod -aG render $USER   (re-login required)\n"
"  * Linux: integrated GPUs have no dedicated VRAM, so GPU memory is N/A and\n"
"    the memory kind is reported as Shared.\n"
"  * Windows: GPU Engine / GPU Adapter Memory counters may return no data\n"
"    unless the program runs from an elevated command prompt.\n"
"  * Windows: the NPU is a compute-only (MCDM) device.  It is identified by the\n"
"    LUID that appears in GPU Engine counters but belongs to no DXGI adapter.\n"
"  * Sleeping GPUs: a runtime-suspended card (device/power/runtime_status) is\n"
"    shown as such and not read.  Opening an amdgpu node, any amdgpu sysfs\n"
"    read up to 6.12 and any xe ioctl wakes it, so polling would keep a\n"
"    hybrid laptop's dGPU awake and then report it as busy.\n"
"  * Deltas need two readings, so a snapshot samples, waits one interval and\n"
"    samples again before it prints.  -i shortens that wait.\n"
"\n"
"%s\n"
"\n", XPU_TOP_NAME, XPU_TOP_VERSION, XPU_TOP_COPYRIGHT, CSV_HEADER, XPU_TOP_COPYRIGHT);
}

enum class Fmt { Table, Csv, Json };

struct Config {
    double interval    = 1.0;
    // One snapshot and exit is the default: that is what a user running the
    // command for the first time almost always wants, and it makes xpu-top
    // behave like every other *-smi tool rather than like top.  -l/--loop asks
    // for the live view.
    long   count       = 1;          // 0 = unlimited
    Fmt    format      = Fmt::Table;
    string outfile;
    bool   csv_header  = true;
    bool   show_subs   = true;
    bool   pretty      = false;
    bool   clear         = true;
    bool   list_only     = false;
    VersionsMode versions = VersionsMode::Compact;
};

static bool arg_needs_value(const string& a, int i, int argc, const char* what) {
    if (i + 1 >= argc) {
        fprintf(stderr, "xpu-top: option %s requires a value (%s)\n", a.c_str(), what);
        return false;
    }
    return true;
}

// ============================================================================
//                                  MAIN
// ============================================================================
// Returns true when ANSI escape sequences are safe to emit.  Legacy conhost
// (Windows 10 pre-1511) does not support them and would print raw "<-[2J".
static bool enable_vt() {
#if IS_WINDOWS
    SetConsoleOutputCP(CP_UTF8);
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (!GetConsoleMode(h, &mode)) return true;   // redirected: not a console
    if (mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) return true;
    return SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
#else
    return true;
#endif
}

static bool stdout_is_tty() {
#if IS_WINDOWS
    return _isatty(_fileno(stdout)) != 0;
#else
    return isatty(fileno(stdout)) != 0;
#endif
}

int main(int argc, char** argv) {
    Config cfg;

    for (int i = 1; i < argc; i++) {
        string a = argv[i];
        if (a == "-h" || a == "--help")            { print_help(stdout); return 0; }
        else if (a == "-V" || a == "--version")    { printf("%s %s\n%s\n", XPU_TOP_NAME, XPU_TOP_VERSION, XPU_TOP_COPYRIGHT); return 0; }
        else if (a == "-i" || a == "--interval")   { if (!arg_needs_value(a,i,argc,"seconds")) return 2; cfg.interval = atof(argv[++i]); }
        else if (a == "-n" || a == "--count")      { if (!arg_needs_value(a,i,argc,"samples")) return 2; cfg.count = atol(argv[++i]); }
        else if (a == "--once")                    { cfg.count = 1; }
        else if (a == "-l" || a == "--loop")       { cfg.count = 0; }
        else if (a == "-f" || a == "--format")     {
            if (!arg_needs_value(a,i,argc,"table|csv|json")) return 2;
            string v = argv[++i];
            for (auto& c : v) c = (char)tolower((unsigned char)c);
            if      (v == "table") cfg.format = Fmt::Table;
            else if (v == "csv")   cfg.format = Fmt::Csv;
            else if (v == "json")  cfg.format = Fmt::Json;
            else { fprintf(stderr, "xpu-top: unknown format '%s' (use table, csv or json)\n", v.c_str()); return 2; }
        }
        else if (a == "-o" || a == "--output")     { if (!arg_needs_value(a,i,argc,"path")) return 2; cfg.outfile = argv[++i]; }
        else if (a == "--no-header")               { cfg.csv_header = false; }
        else if (a == "--no-subunits")             { cfg.show_subs  = false; }
        else if (a == "--engines")                 { g_xe_engines   = true; }
        else if (a == "--no-versions")             { cfg.versions = VersionsMode::Off; }
        else if (a == "-d" || a == "--versions")   { cfg.versions = VersionsMode::Full; }
        else if (a == "--pretty")                  { cfg.pretty     = true;  }
        else if (a == "--color")                   { g_color        = true;  }
        else if (a == "--no-clear")                { cfg.clear      = false; }
        else if ((a == "-w" || a == "--width") && i + 1 < argc) {
            // strtol, not atoi: atoi saturates an out-of-range string to
            // LONG_MIN/LONG_MAX and then narrows implementation-definedly, so
            // "-w -999999999999" came back positive and asked for the widest
            // possible frame.  Anything not a plain non-negative number means
            // "follow the terminal".
            char* end = nullptr;
            long v = strtol(argv[++i], &end, 10);
            g_force_width = (end && *end == 0 && v >= 0)
                          ? (int)min(v, (long)(W_MIN + 2 + NAME_EXTRA_MAX)) : 0;
        }
        else if (a == "-L" || a == "--list")       { cfg.list_only  = true;  }
        else if (!a.empty() && a[0] == '-') {
            fprintf(stderr, "xpu-top: unknown option '%s'  (try --help)\n", a.c_str());
            return 2;
        }
        else {
            // bare number = interval, for compatibility with the old tool
            char* end = nullptr;
            double v = strtod(a.c_str(), &end);
            if (end && *end == 0 && v > 0) cfg.interval = v;
            else { fprintf(stderr, "xpu-top: unexpected argument '%s'  (try --help)\n", a.c_str()); return 2; }
        }
    }
    if (cfg.interval < 0.1) cfg.interval = 0.1;
    if (cfg.list_only) cfg.count = 1;

    bool vt_ok = enable_vt();
    if (!vt_ok) g_color = false;          // no ANSI support: never emit escapes

    FILE* out = stdout;
    if (!cfg.outfile.empty()) {
        out = fopen(cfg.outfile.c_str(), "a");
        if (!out) {
            fprintf(stderr, "xpu-top: cannot open output file '%s'\n", cfg.outfile.c_str());
            return 1;
        }
    }
    bool interactive = (cfg.format == Fmt::Table) && cfg.clear && (out == stdout)
                       && stdout_is_tty() && vt_ok;

#if IS_WINDOWS
    WinState st;
    win_init(st);
#else
    LinuxState st;
    linux_init(st);
#endif

    if (cfg.csv_header && cfg.format == Fmt::Csv) {
        fprintf(out, "%s\n", CSV_HEADER);
        fflush(out);
    }

    long taken = 0;
    while (true) {
        // one full interval is needed before the first delta-based sample
        this_thread::sleep_for(chrono::milliseconds((long long)(cfg.interval * 1000)));

        Sample s;
        s.timestamp = iso_timestamp();
#if IS_WINDOWS
        win_sample(st, s);
#else
        linux_sample(st, s);
#endif

        if (cfg.list_only) {
            printf("Detected devices (%d)\n", (int)s.devices.size());
            for (auto& d : s.devices)
                printf("  %s %d: %-40s  driver=%-12s bus=%s\n",
                       d.type.c_str(), d.index, d.name.c_str(),
                       d.driver.c_str(), d.bus_id.empty() ? NA : d.bus_id.c_str());
            break;
        }

        if (interactive) fputs("\x1b[H\x1b[2J\x1b[3J", out);

        switch (cfg.format) {
            case Fmt::Table: render_table(out, s, cfg.show_subs, cfg.versions); break;
            case Fmt::Csv:   render_csv(out, s);                  break;
            case Fmt::Json:  render_json(out, s, cfg.pretty);     break;
        }
        if (cfg.format == Fmt::Table && interactive)
            fputs("  press Ctrl+C to exit\n", out);
        fflush(out);

        taken++;
        if (cfg.count > 0 && taken >= cfg.count) break;
    }

    if (out != stdout) fclose(out);
    return 0;
}
