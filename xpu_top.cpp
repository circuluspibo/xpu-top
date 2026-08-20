// ============================================================================
//  xpu-top  -  Unified CPU / GPU / NPU monitor for Intel platforms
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
//  Linux (validated against Ubuntu 24.04, kernel 6.8 / 6.11 / 6.14):
//    CPU util      /proc/stat
//    CPU clock     /sys/devices/system/cpu/cpu*/cpufreq/scaling_cur_freq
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
//    GPU power     .../device/hwmon/hwmon*/power1_average | energy1_input   (dGPU)
//                  RAPL "uncore" domain                                     (iGPU)
//    GPU temp      .../device/hwmon/hwmon*/temp*_input
//    NPU           /sys/class/accel/accel*/  (ivpu driver, kernel 6.10+)
//                  util from npu_busy_time_us delta; clock/power via hwmon when present
//    Device names  /usr/share/hwdata/pci.ids  or  /usr/share/misc/pci.ids (optional)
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
//                  summed per engine type, device util = max over engine types
//    GPU memory    PDH  \GPU Adapter Memory(*)\Dedicated Usage / Shared Usage
//    GPU clock     N/A  - Windows exposes no public per-adapter clock counter
//    GPU power     N/A  - no public counter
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

#define XPU_TOP_VERSION   "0.2.0"
#define XPU_TOP_NAME      "XPU-TOP"
#define XPU_TOP_COPYRIGHT "Copyright 2026 Circulus Inc"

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
  #include <unistd.h>
  #include <time.h>
  #include <fcntl.h>
  #include <sys/ioctl.h>
  #include <sys/syscall.h>
  #include <linux/perf_event.h>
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
static bool dir_exists(const string& p) {
    DIR* d = opendir(p.c_str());
    if (d) { closedir(d); return true; }
    return false;
}
static bool file_exists(const string& p) {
    ifstream f(p);
    return (bool)f;
}
static bool rd_str(const string& path, string& out) {
    ifstream f(path);
    if (!f) return false;
    if (!getline(f, out)) return false;
    out = trim(out);
    return true;
}
static bool rd_ll(const string& path, long long& out) {
    ifstream f(path);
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
static vector<string> list_dir(const string& path) {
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
static string read_link_base(const string& path) {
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
static string prefer_bracketed(const string& s) {
    size_t a = s.find('[');
    size_t b = s.rfind(']');
    if (a != string::npos && b != string::npos && b > a + 1) {
        string inner = trim(s.substr(a + 1, b - a - 1));
        if (!inner.empty()) return inner;
    }
    return s;
}

static string vendor_pretty(const string& vendor4) {
    if (vendor4 == "8086") return "Intel";
    if (vendor4 == "10de") return "NVIDIA";
    if (vendor4 == "1002") return "AMD";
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
//   xe   - zeroes the field for unprivileged callers   (xe_query.c)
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
    if (anyUsed || (anyVram && geteuid() == 0)) {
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

// ------------------------------------------------- Intel GPU name table -----
// /usr/share/hwdata/pci.ids lags months behind for new silicon (Battlemage in
// particular), which is why two Arc Pro B70 cards both render as the generic
// "Intel Graphics".  This curated table fills the gap; pci.ids still wins when
// it has a specific name.
static string intel_gpu_name(const string& dev4) {
    static const struct { const char* id; const char* name; } T[] = {
        // Battlemage - BMG-G21
        {"e202","Arc Graphics (BMG-G21)"}, {"e209","Arc Graphics (BMG-G21)"},
        {"e20b","Arc B580"},               {"e20c","Arc B570"},
        {"e20d","Arc Graphics (BMG-G21)"}, {"e210","Arc Graphics (BMG-G21)"},
        {"e211","Arc Pro B60"},            {"e212","Arc Pro B50"},
        {"e215","Arc Graphics (BMG-G21)"}, {"e216","Arc Graphics (BMG-G21)"},
        // Battlemage - BMG-G31
        {"e220","Arc Graphics (BMG-G31)"}, {"e221","Arc Graphics (BMG-G31)"},
        {"e222","Arc Pro B65"},            {"e223","Arc Pro B70"},
        // Alchemist
        {"56a0","Arc A770"}, {"56a1","Arc A750"}, {"56a5","Arc A380"}, {"56a6","Arc A310"},
        {"5690","Arc A770M"},{"5691","Arc A730M"},{"5693","Arc A370M"},
        // Arrow Lake
        {"7d67","Arrow Lake-S Graphics"},  {"b640","Arrow Lake-H Graphics"},
        {"7d41","Arrow Lake-U Graphics"},  {"7d51","Arc Pro 130T/140T"},
        {"7dd1","Arrow Lake-P Graphics"},
        // Lunar Lake
        {"6420","Arc Graphics 130V/140V"}, {"64a0","Arc Graphics 130V/140V"},
        {"64b0","Arc Graphics 130V/140V"},
        // Meteor Lake
        {"7d55","Arc Graphics (Meteor Lake-P)"}, {"7dd5","Graphics (Meteor Lake-P)"},
        {"7d45","Graphics (Meteor Lake-U)"},     {"7d40","Graphics (Meteor Lake)"},
        {"7d60","Graphics (Meteor Lake)"},
    };
    for (auto& e : T) if (dev4 == e.id) return e.name;
    return "";
}

// "Intel Graphics" and friends carry no model information.
static bool is_generic_gpu_name(const string& n) {
    string l = n;
    for (auto& c : l) c = (char)tolower((unsigned char)c);
    return l.empty() || l == "graphics" || l == "intel graphics" ||
           l == "device" || l.find("integrated graphics controller") != string::npos;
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
        "/usr/lib/x86_64-linux-gnu", "/lib/x86_64-linux-gnu",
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
static vector<string> detect_core_types_linux(int ncpu) {
    vector<string> types((size_t)ncpu);
    vector<int> pcores, ecores;
    string s;

    if (rd_str("/sys/devices/cpu_core/cpus", s)) parse_cpu_list(s, pcores);
    if (rd_str("/sys/devices/cpu_atom/cpus", s)) parse_cpu_list(s, ecores);

    if (pcores.empty() && ecores.empty()) {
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
    if (pcores.empty() || ecores.empty()) return {};   // not a hybrid part

    for (int c : pcores) if (c >= 0 && c < ncpu) types[(size_t)c] = "P";
    // Split the Atom cores into on-ring E-cores and the off-ring LP-E island.
    bool anyL3 = false, anyNoL3 = false;
    for (int c : ecores) {
        if (c < 0 || c >= ncpu) continue;
        if (cpu_has_l3(c)) anyL3 = true; else anyNoL3 = true;
    }
    for (int c : ecores) {
        if (c < 0 || c >= ncpu) continue;
        types[(size_t)c] = (anyL3 && anyNoL3 && !cpu_has_l3(c)) ? "LP-E" : "E";
    }
    return types;
}

// ------------------------------------------------- RAPL via the perf PMU ----
// /sys/class/powercap/.../energy_uj is 0400 root-only, but the very same
// counters are also exposed as perf events on the "power" PMU, which only
// needs perf_event_paranoid <= 0 or CAP_PERFMON.  That gives unprivileged
// watts on machines where the sysfs path is closed.
//   power/energy-pkg/   package (CPU)
//   power/energy-gpu/   PP1 = the integrated GPU
//   power/energy-psys/  whole-SoC platform budget
struct RaplPerfEvent {
    int      fd      = -1;
    double   scale   = 0.0;     // joules per raw count
    uint64_t prev    = 0;
    int64_t  prev_ns = 0;
    bool     primed  = false;
    Opt      watts;

    bool open_event(const char* name) {
        long long type = 0;
        if (!rd_ll("/sys/bus/event_source/devices/power/type", type)) return false;
        string base = string("/sys/bus/event_source/devices/power/events/") + name;
        string cfg;
        if (!rd_str(base, cfg)) return false;            // event absent on this CPU
        size_t eq = cfg.find("event=");
        if (eq == string::npos) return false;
        uint64_t config = strtoull(cfg.c_str() + eq + 6, nullptr, 0);
        string sc;
        if (rd_str(base + ".scale", sc)) scale = atof(sc.c_str());
        if (scale <= 0) return false;

        struct perf_event_attr attr;
        memset(&attr, 0, sizeof(attr));
        attr.type           = (uint32_t)type;
        attr.size           = sizeof(attr);
        attr.config         = config;
        attr.sample_type    = 0;
        attr.inherit        = 0;
        // RAPL events are system-wide only: pid = -1, cpu = 0.
        fd = (int)syscall(__NR_perf_event_open, &attr, -1, 0, -1, 0);
        return fd >= 0;
    }
    void sample() {
        if (fd < 0) return;
        uint64_t v = 0;
        if (read(fd, &v, sizeof(v)) != (ssize_t)sizeof(v)) return;
        int64_t t = now_ns_mono();
        if (primed && t > prev_ns) {
            double dj = (double)(v - prev) * scale;
            double dt = (t - prev_ns) / 1e9;
            if (dt > 0 && dj >= 0) watts.set(dj / dt);
        }
        prev = v; prev_ns = t; primed = true;
    }
    ~RaplPerfEvent() { if (fd >= 0) close(fd); }
};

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

// ---------------------------------------------------------------- GPU -------
struct GtNode {
    string    label;             // tile0/gt0  |  i915  |  gt1
    string    residency_path;    // cumulative idle ms
    string    freq_act_path;     // frequency actually clocked (0 while parked in RC6)
    string    freq_cur_path;     // requested frequency - the fallback when act is 0
    string    freq_max_path;
    long long prev_res_ms = -1;
    int64_t   prev_t_ns   = 0;
};

struct GpuCard {
    string          card;          // card0
    string          dev_path;      // /sys/class/drm/card0/device
    string          driver;        // xe | i915 | <other>
    string          name;
    string          bus_id;
    string          hwmon;
    string          vram_total_path, vram_used_path;
    vector<GtNode>  gts;
    long long       prev_energy_uj = -1;   // hwmon energy1_input fallback
    int64_t         prev_energy_t  = 0;
    string          render_node;           // /dev/dri/renderD*
    bool            discrete = false;
    string          driver_ver;            // "xe 1.1.0"
    string          driver_desc;           // "Intel Xe2 Graphics"
    string          firmware_ver;          // "GuC 70.29.2  HuC 8.5.4"
};

static void discover_gpus(vector<GpuCard>& out) {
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
        gc.hwmon    = hwmon_under(dev, gc.driver);

        // ---- xe driver: device/tileN/gtM/gtidle/idle_residency_ms ----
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
        if (gc.gts.empty()) {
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

        if (gc.gts.empty()) continue;   // not a monitorable render device

        string v4, d4;
        pci_ids_of(dev, v4, d4);
        string pretty = prefer_bracketed(pci_name_lookup(v4, d4));
        string builtin = (v4 == "8086") ? intel_gpu_name(d4) : string();
        if (!pretty.empty() && !is_generic_gpu_name(pretty))
            gc.name = tidy_name(pretty);                       // pci.ids knows the model
        else if (!builtin.empty())
            gc.name = "Intel " + builtin;                      // curated fallback
        else if (!v4.empty())
            gc.name = vendor_pretty(v4) + " Graphics [" + v4 + ":" + d4 + "]";
        else
            gc.name = "Graphics Device";
        // ---- driver identity (DRM_IOCTL_VERSION on the render node) ----
        {
            string node = render_node_for_bus(gc.bus_id);
            gc.render_node = node;
            DrmIdent id = node.empty() ? DrmIdent() : drm_ident(node);
            if (!id.ok && file_exists("/dev/dri/" + n)) id = drm_ident("/dev/dri/" + n);
            if (id.ok) {
                gc.driver_ver  = sfmt("%s %d.%d.%d", id.name.c_str(), id.major, id.minor, id.patch);
                gc.driver_desc = id.desc;
                if (gc.driver.empty()) gc.driver = id.name;
            }
        }
        // ---- GuC / HuC firmware (debugfs, root only - best effort) ----
        {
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
        {
            VramInfo vi = query_vram(gc.render_node, gc.driver);
            gc.discrete = vi.total_mib.has && vi.total_mib.v > 0;
        }
        if (gc.bus_id.empty()) gc.bus_id = NA;

        out.push_back(gc);
    }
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
    string    busy_path;         // npu_busy_time_us (microseconds, kernel 6.10+)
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
        if      (file_exists(d.path + "/npu_busy_time_us"))          d.busy_path = d.path + "/npu_busy_time_us";
        else if (file_exists(d.dev_path + "/npu_busy_time_us"))      d.busy_path = d.dev_path + "/npu_busy_time_us";
        // Runtime-PM fallback for kernels older than 6.10, which have no
        // npu_busy_time_us.  Units are milliseconds, and it measures "device
        // resumed" rather than "jobs in flight", so it is only a coarse proxy.
        if (file_exists(d.dev_path + "/power/runtime_active_time"))
            d.rt_active_path = d.dev_path + "/power/runtime_active_time";
        else if (file_exists(d.path + "/power/runtime_active_time"))
            d.rt_active_path = d.path + "/power/runtime_active_time";

        d.devnode = "/dev/accel/" + n;
        if (!file_exists(d.devnode)) d.devnode.clear();
        rd_str("/sys/module/intel_vpu/version", d.driver_ver);
        if (d.driver_ver.empty()) rd_str("/sys/module/ivpu/version", d.driver_ver);

        // Firmware build string (debugfs, root only).
        if (!d.bus_id.empty()) {
            string dbg = "/sys/kernel/debug/accel/" + d.bus_id;
            if (!rd_str(dbg + "/fw_version", d.firmware_ver))
                rd_str(dbg + "/fw_name", d.firmware_ver);
        }

        // Nominal core clock via the ivpu GET_PARAM ioctl (no root needed).
        if (!d.devnode.empty()) {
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
        string pretty = pci_name_lookup(v4, d4);
        if (!pretty.empty())      d.name = tidy_name(prefer_bracketed(pretty));
        else if (!v4.empty())     d.name = vendor_pretty(v4) + " NPU [" + v4 + ":" + d4 + "]";
        else                      d.name = "Compute Accelerator";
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
        ifstream f("/proc/cpuinfo");
        string line;
        while (getline(f, line)) {
            if (line.rfind("model name", 0) == 0) {
                size_t c = line.find(':');
                if (c != string::npos) st.cpu_name = tidy_name(line.substr(c + 1));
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
    }

    discover_rapl(st.rapl);
    // Only worth opening when the sysfs counters are unreadable.
    if (g_rapl_blocked) {
        st.perf_pkg.open_event("energy-pkg");
        st.perf_gpu.open_event("energy-gpu");
        st.perf_pkg.sample();
        st.perf_gpu.sample();
    }
    discover_gpus(st.gpus);
    discover_npus(st.npus);

    // ---- software stack inventory ----
    {
        StackVersions& v = st.versions;
        v.os     = read_os_pretty_name();
        v.kernel = st.kernel.empty() ? string() : ("kernel " + st.kernel);
        rd_str("/sys/devices/system/cpu/cpu0/microcode/version", v.cpu_microcode);
        if (!st.gpus.empty()) {
            v.gpu_driver      = st.gpus[0].driver_ver;
            v.gpu_driver_desc = st.gpus[0].driver_desc;
            v.gpu_firmware    = st.gpus[0].firmware_ver;
        }
        if (!st.npus.empty()) {
            v.npu_driver   = st.npus[0].driver_ver;
            v.npu_firmware = st.npus[0].firmware_ver;
        }
        v.level_zero     = soname_version("libze_loader");
        v.level_zero_gpu = soname_version("libze_intel_gpu");
        v.level_zero_npu = soname_version("libze_intel_npu");
        if (v.level_zero_npu.empty())                       // renamed in NPU driver 1.16.0
            v.level_zero_npu = soname_version("libze_intel_vpu");
    }

    st.prev_cpu = read_proc_stat();
    rapl_sample(st.rapl);
    // prime GPU / NPU residency counters
    for (auto& g : st.gpus)
        for (auto& gt : g.gts) {
            long long v;
            if (rd_ll(gt.residency_path, v)) { gt.prev_res_ms = v; gt.prev_t_ns = now_ns_mono(); }
        }
    for (auto& n : st.npus) {
        long long v;
        if (!n.busy_path.empty() && rd_ll(n.busy_path, v)) { n.prev_busy_us = v; n.prev_t_ns = now_ns_mono(); }
        // Prime the runtime-PM fallback too, otherwise a pre-6.10 kernel would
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
    if (g_rapl_blocked && (st.perf_pkg.watts.has || st.perf_gpu.watts.has))
        s.power_hint.clear();          // the perf PMU is supplying watts: nothing to warn about
    else if (g_rapl_blocked)
        s.power_hint = "power needs root - RAPL energy_uj is 0400 (CVE-2020-8694).  "
                       "Run 'sudo xpu-top', or set kernel.perf_event_paranoid=0.";
    else if (!g_rapl_present)
        s.power_hint = "no RAPL domains under /sys/class/powercap "
                       "(load intel_rapl_msr / intel_rapl_common).";

    rapl_sample(st.rapl);
    st.perf_pkg.sample();
    st.perf_gpu.sample();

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
    for (int i = 0; ; i++) {
        string key = "cpu" + to_string(i);
        if (!cur.count(key)) break;
        SubUnit su;
        su.owner = "CPU";
        su.name  = "core" + to_string(i);
        if ((size_t)i < st.core_types.size()) su.core_type = st.core_types[(size_t)i];
        if ((size_t)i < st.core_max_mhz.size()) su.clock_max_mhz = st.core_max_mhz[(size_t)i];
        if (st.prev_cpu.count(key)) su.util_pct.set(cpu_delta_pct(st.prev_cpu[key], cur[key]));
        Opt f;
        if (rd_opt_ll("/sys/devices/system/cpu/" + key + "/cpufreq/scaling_cur_freq", f, 1.0 / 1000.0))
            su.clock_mhz = f;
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
        if (!cpu.clock_cur_mhz.has) {                   // fallback: /proc/cpuinfo "cpu MHz"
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

    // memory
    {
        ifstream mi("/proc/meminfo");
        string k; long long v; string u;
        double total = -1, avail = -1;
        while (mi >> k >> v >> u) {
            if      (k == "MemTotal:")     total = v / 1024.0;
            else if (k == "MemAvailable:") avail = v / 1024.0;
        }
        if (total > 0) cpu.mem_total_mib.set(total);
        if (total > 0 && avail >= 0) cpu.mem_used_mib.set(total - avail);
    }

    // temperature
    {
        string hw = hwmon_by_name({"coretemp", "k10temp", "zenpower"});
        bool got = false;
        if (!hw.empty()) {
            for (int i = 1; i <= 8 && !got; i++) {
                string lbl;
                rd_str(hw + "/temp" + to_string(i) + "_label", lbl);
                long long mv;
                if (!rd_ll(hw + "/temp" + to_string(i) + "_input", mv)) continue;
                if (i == 1 || lbl.find("Package") != string::npos || lbl.find("Tctl") != string::npos) {
                    cpu.temp_c.set(mv / 1000.0);
                    got = true;
                }
            }
        }
        if (!got) {
            for (int i = 0; i < 24; i++) {
                string base = "/sys/class/thermal/thermal_zone" + to_string(i);
                string type;
                if (!rd_str(base + "/type", type)) break;
                if (type.find("x86_pkg_temp") == string::npos &&
                    type.find("cpu")          == string::npos &&
                    type.find("soc")          == string::npos) continue;
                long long mv;
                if (rd_ll(base + "/temp", mv)) { cpu.temp_c.set(mv / 1000.0); break; }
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
            su.name    = "rapl:" + d.name + (d.readable ? "" : "  (energy_uj not readable - run as root)");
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
            su.name  = "pci " + gc.bus_id + (gc.discrete ? "  (discrete)" : "  (integrated)");
            g.subs.push_back(su);
        }
        int64_t t = now_ns_mono();
        double bestUtil = -1, actSum = 0, maxSum = 0;
        int actCnt = 0, maxCnt = 0;
        for (auto& gt : gc.gts) {
            SubUnit su;
            su.owner = "GPU" + to_string(gidx);
            su.name  = gt.label;
            long long res;
            if (rd_ll(gt.residency_path, res)) {
                if (gt.prev_res_ms >= 0) {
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
            // act_freq reads 0 while the GT is parked in RC6; the requested
            // frequency (cur_freq) is the meaningful number then.
            Opt f;
            bool haveF = !gt.freq_act_path.empty() && rd_opt_ll(gt.freq_act_path, f);
            if ((!haveF || f.v <= 0) && !gt.freq_cur_path.empty()) {
                Opt c;
                if (rd_opt_ll(gt.freq_cur_path, c) && c.v > 0) { f = c; haveF = true; }
            }
            if (haveF) {
                su.clock_mhz = f; actSum += f.v; actCnt++;
            }
            Opt fm;
            if (!gt.freq_max_path.empty() && rd_opt_ll(gt.freq_max_path, fm)) { maxSum = max(maxSum, fm.v); maxCnt++; }
            g.subs.push_back(su);
        }
        if (bestUtil >= 0) g.util_pct.set(bestUtil);
        if (actCnt) g.clock_cur_mhz.set(actSum / actCnt);
        if (maxCnt) g.clock_max_mhz.set(maxSum);

        // ---- VRAM ----
        // Mainline exposes no sysfs path for Intel VRAM, so this is a query
        // ioctl on the render node.  Total needs no privileges; "used" is
        // gated on CAP_PERFMON in both xe and i915.
        {
            VramInfo vi = query_vram(gc.render_node, gc.driver);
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
                su.name  = "VRAM used needs CAP_PERFMON - run: sudo xpu-top";
                g.subs.push_back(su);
            }
        }

        // power / temp from the card's own hwmon (dGPU), else RAPL "uncore" (iGPU)
        bool gotPower = false;
        if (!gc.hwmon.empty()) {
            Opt p;
            if (rd_opt_ll(gc.hwmon + "/power1_average", p, 1e-6)) { g.power_w = p; gotPower = true; }
            else if (rd_opt_ll(gc.hwmon + "/power1_input", p, 1e-3)) { g.power_w = p; gotPower = true; }
            else {
                long long uj;
                if (rd_ll(gc.hwmon + "/energy1_input", uj)) {
                    int64_t tn = now_ns_mono();
                    if (gc.prev_energy_uj >= 0) {
                        double dt = (tn - gc.prev_energy_t) / 1e9;
                        long long du = uj - gc.prev_energy_uj;
                        if (dt > 0 && du >= 0) { g.power_w.set((du / 1e6) / dt); gotPower = true; }
                    }
                    gc.prev_energy_uj = uj;
                    gc.prev_energy_t  = tn;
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
            for (auto& kv : { make_pair("power1_rated_max", string("board rated max")),
                              make_pair("power1_cap",        string("PL2 burst limit")),
                              make_pair("power1_crit",       string("I1 critical protection")) }) {
                Opt v;
                if (!rd_opt_ll(gc.hwmon + "/" + kv.first, v, 1e-6) || v.v <= 0) continue;
                SubUnit su;
                su.owner   = "GPU" + to_string(gidx);
                su.name    = kv.second;
                su.power_w = v;
                g.subs.push_back(su);
            }
            for (int i = 1; i <= 4; i++) {
                Opt tc;
                if (rd_opt_ll(gc.hwmon + "/temp" + to_string(i) + "_input", tc, 1e-3)) { g.temp_c = tc; break; }
            }
            Opt fan;
            if (rd_opt_ll(gc.hwmon + "/fan1_input", fan) && fan.v > 0) {
                SubUnit su;
                su.owner = "GPU" + to_string(gidx);
                su.name  = sfmt("fan %.0f RPM", fan.v);
                g.subs.push_back(su);
            }
        }
        // Some builds register the GT sensor as a top-level hwmon named after
        // the driver rather than hanging it off the PCI device.
        if (!g.temp_c.has) {
            string hw = hwmon_by_name({ gc.driver, "i915", "xe" });
            if (!hw.empty()) {
                Opt tc;
                for (int i = 1; i <= 4 && !g.temp_c.has; i++)
                    if (rd_opt_ll(hw + "/temp" + to_string(i) + "_input", tc, 1e-3)) g.temp_c = tc;
                Opt p;
                if (!gotPower && rd_opt_ll(hw + "/power1_average", p, 1e-6)) { g.power_w = p; gotPower = true; }
            }
        }
        if (!gotPower) {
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
                su.name  = "no dedicated temp sensor (integrated GPU; see the CPU package temp)";
                g.subs.push_back(su);
            }
            if (!g.power_w.has) {
                SubUnit su;
                su.owner = "GPU" + to_string(gidx);
                su.name  = g_rapl_blocked
                         ? "power: RAPL uncore domain needs root - run: sudo xpu-top"
                         : "power: no RAPL uncore domain on this CPU (integrated GPU)";
                g.subs.push_back(su);
            }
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
        // Fallback for kernels without npu_busy_time_us (< 6.10): runtime-PM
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
            if (rd_any({"npu_current_frequency_mhz", "current_freq"}, f)) n.clock_cur_mhz = f;
            Opt fmax;
            if (rd_any({"npu_max_frequency_mhz", "hw_max_freq"}, fmax) && fmax.v > 0) n.clock_max_mhz = fmax;
            Opt fmin, feff;
            if (rd_any({"hw_min_freq"}, fmin) && fmin.v > 0) {
                SubUnit su; su.owner = "NPU" + to_string(nidx);
                su.name = "hw min frequency"; su.clock_mhz = fmin; n.subs.push_back(su);
            }
            if (rd_any({"hw_efficient_freq"}, feff) && feff.v > 0) {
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
        if (!n.power_w.has) {
            // Verified against drivers/accel/ivpu (v6.12..master): the driver
            // registers no hwmon and exposes no energy attribute, and RAPL has
            // no NPU domain - its enum is package/core/uncore/dram/psys only.
            // package and psys do include the NPU but cannot be decomposed.
            SubUnit su;
            su.owner = "NPU" + to_string(nidx);
            su.name  = "power: no NPU energy counter exists in ivpu or RAPL";
            n.subs.push_back(su);
        }
        SubUnit su;
        su.owner = "NPU" + to_string(nidx);
        su.name  = nd.node + (used_rt ? " (via runtime_active_time)"
                            : nd.busy_path.empty() ? " (no busy counter; needs kernel 6.10+)"
                            : " (npu_busy_time_us)");
        su.util_pct  = n.util_pct;
        su.clock_mhz = n.clock_cur_mhz;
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

struct WinAdapter {
    string name;
    string luid;              // luid_0xHHHHHHHH_0xLLLLLLLL
    string bus_id;            // "0000:03:00.0" when D3DKMT reports it, else "8086:7D55"
    string driver_ver;
    string driver_date;
    double dedicated_mib = 0;
    double shared_mib    = 0;
    bool   is_npu        = false;
    LUID   raw_luid      = {};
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
                    if (st.kmt.info(h, XPU_KMTQAITYPE_ADAPTERADDRESS, &ad, sizeof(ad)))
                        a.bus_id = sfmt("0000:%02X:%02X.%X", ad.BusNumber, ad.DeviceNumber,
                                        ad.FunctionNumber);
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
                for (int bit = 0; bit < 64; bit++) {
                    if (ga.Mask & ((KAFFINITY)1 << bit)) {
                        effOf[{ (int)ga.Group, bit }] = eff;
                        classes.insert(eff);
                    }
                }
            }
        }
        off += e->Size;
    }
    if (classes.size() < 2) return result;   // homogeneous CPU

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
    st.cpu_name = tidy_name(st.cpu_name);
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
        if (!st.adapters.empty()) {
            v.gpu_driver      = st.adapters[0].driver_ver;
            v.gpu_driver_date = st.adapters[0].driver_date;
            v.gpu_driver_desc = st.adapters[0].name;
        }
        {
            DevClassInfo npu = devclass_lookup(XPU_GUID_COMPUTE, 0, 0);
            v.npu_driver      = npu.version;
            v.npu_driver_date = npu.date;
        }
        v.level_zero = level_zero_loader_version();
        if (devclass_has_level_zero(XPU_GUID_DISPLAY)) v.level_zero_gpu = "present";
        if (devclass_has_level_zero(XPU_GUID_COMPUTE)) v.level_zero_npu = "present";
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
        // The ProcessorInformation array is in the same (group, cpu) order.
        if ((size_t)ci < st.cpu_max_mhz_per.size() && st.cpu_max_mhz_per[(size_t)ci] > 0)
            su.clock_max_mhz.set((double)st.cpu_max_mhz_per[(size_t)ci]);
        else if (st.cpu_max_mhz > 0)
            su.clock_max_mhz.set((double)st.cpu_max_mhz);
        cpu.subs.push_back(su);
        coreInst.push_back(c.inst);
        ci++;
    }

    if (st.cpu_max_mhz > 0) cpu.clock_max_mhz.set((double)st.cpu_max_mhz);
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
                double base = cpu.subs[k].clock_max_mhz.has ? cpu.subs[k].clock_max_mhz.v
                                                            : (double)st.cpu_max_mhz;
                cpu.subs[k].clock_mhz.set(base * pit->second / 100.0);
            }
        }
        if (cpu.clock_cur_mhz.has && cpu.clock_max_mhz.has && cpu.clock_cur_mhz.v > cpu.clock_max_mhz.v)
            cpu.clock_max_mhz = cpu.clock_cur_mhz;   // turbo above the rated max
    }

    {
        MEMORYSTATUSEX m; m.dwLength = sizeof(m);
        if (GlobalMemoryStatusEx(&m)) {
            double tot = (double)m.ullTotalPhys / (1024.0 * 1024.0);
            double av  = (double)m.ullAvailPhys / (1024.0 * 1024.0);
            cpu.mem_total_mib.set(tot);
            cpu.mem_used_mib.set(tot - av);
        }
    }

    // temperature: ACPI thermal zones report Kelvin
    {
        double best = -1;
        for (auto& kv : st.thermal.values)
            if (kv.second > 200.0 && kv.second < 500.0) best = max(best, kv.second);
        if (best > 0) cpu.temp_c.set(best - 273.15);
    }

    // ---- system power ----
    // First choice: an EMI power meter, if the OEM shipped one.
    {
        double mw = 0; bool any = false;
        for (auto& kv : st.powerMeter.values) { mw += kv.second; any = true; }
        if (any && mw > 0) { s.system_power_w.set(mw / 1000.0); cpu.power_w.set(mw / 1000.0); }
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
    map<string, map<string, double>> engines;
    for (auto& kv : st.gpuEngine.values) {
        string luid, eng;
        if (!parse_engine_instance(kv.first, luid, eng)) continue;
        engines[luid][eng] += kv.second;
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
                    su.name  = sfmt("power %.1f%% of TDP (no watt counter on Windows)",
                                    ap.Power / 10.0);
                    d.subs.push_back(su);
                }
            }
        });
    };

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
        bool discrete = a.dedicated_mib > 1024.0;
        g.mem_kind = discrete ? "Dedicated" : "Shared";
        double tot = discrete ? a.dedicated_mib : (a.dedicated_mib + a.shared_mib);
        if (tot > 0) g.mem_total_mib.set(tot);
        fill_engine_device(g, a.luid, false, discrete);
        fill_kmt_perf(g, a.raw_luid);
        s.devices.push_back(g);
        gidx++;
    }

    // ------------------------------------------------------------- NPU -----
    // An MCDM compute-only device (the NPU) shows up in \GPU Engine under a
    // LUID that belongs to no DXGI adapter.  WARP / Basic Render Driver also
    // produces engine instances, so its LUID is excluded explicitly.
    int nidx = 0;
    for (auto& e : engines) {
        if (knownLuids.count(e.first) || st.software_luids.count(e.first)) continue;
        Device n;
        n.index    = nidx;
        n.type     = "NPU";
        n.name     = st.npu_name.empty() ? ("Compute Accelerator (" + e.first + ")") : st.npu_name;
        n.driver     = "mcdm";
        n.driver_ver = st.versions.npu_driver;
        n.bus_id     = e.first;
        n.mem_kind   = "Shared";
        fill_engine_device(n, e.first, false, false);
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
static const int C1 = 45;                        // Idx + Name + Type
static const int C2 = 23;                        // clocks / utilization bar
static const int C3 = 23;                        // memory / util% + driver
static const int W  = C1 + C2 + C3 + 2;          // inner width of a full-width line (93)
static const int NAME_W = C1 - 11;               // 34 chars available for the device name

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

// A name longer than the Name column is never cut off: it is printed in full on
// its own full-width line (wrapped if it is longer than the whole frame).
static void emit_full_name(FILE* o, const Device& d) {
    if ((int)d.name.size() <= NAME_W) return;
    string prefix = sfmt("  %s %d name: ", d.type.c_str(), d.index);
    string rest   = d.name;
    size_t room   = (size_t)W - prefix.size() - 1;
    while (!rest.empty()) {
        line1(o, prefix + rest.substr(0, room));
        rest = (rest.size() > room) ? rest.substr(room) : string();
        prefix = string(prefix.size(), ' ');
    }
}

static void render_table(FILE* o, const Sample& s, bool show_subs, VersionsMode versions_mode) {
    const StackVersions& v = s.versions;
    auto val = [](const string& x) { return x.empty() ? string(NA) : x; };

    // Warnings go ABOVE the frame so the table itself stays clean.
    if (!s.power_hint.empty() && versions_mode != VersionsMode::Off)
        fprintf(o, "  WARN: %s\n", s.power_hint.c_str());

    // ------- identity, two lines --------------------------------------------
    hr_plain(o, '-');
    if (versions_mode == VersionsMode::Off) {
        line1(o, " " + padTo(sfmt("%s %s", XPU_TOP_NAME, XPU_TOP_VERSION), 30)
                + padL(XPU_TOP_COPYRIGHT, 61) + " ");
    } else {
        line1(o, " " + padTo(sfmt("%s %s", XPU_TOP_NAME, XPU_TOP_VERSION), 22)
                + padTo("Devices : " + to_string(s.devices.size()), 30)
                + padL("Level Zero : " + val(v.level_zero), 39) + " ");
        // "Linux / Ubuntu 25.10 / kernel 6.17.0-41-generic"
        // "Windows / Windows 11 Pro / build 26100"
        string osline = s.platform;
        if (!v.os.empty())     osline += " / " + v.os;
        if (!v.kernel.empty()) osline += " / " + v.kernel;
        line1(o, " " + padTo(osline, 55) + padL(XPU_TOP_COPYRIGHT, 36) + " ");
    }

    // ------- optional full stack inventory (-d) -------------------------------
    if (versions_mode == VersionsMode::Full) {
        hr_plain(o, '-');
        if (v.any_gpu()) {
            string l = " " + padTo("GPU Driver: " + val(v.gpu_driver), 40);
            if (!v.gpu_driver_desc.empty()) l += padTo("(" + v.gpu_driver_desc + ")", 30);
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
        if (!v.cpu_microcode.empty()) line1(o, " CPU Microcode: " + v.cpu_microcode);
        if (!v.wddm.empty())          line1(o, " WDDM: " + v.wddm);
    }
    hr_cols(o, '-');
    // Header cells use the same field widths as the data rows below, so every
    // label sits directly above the value it describes.
    line3(o, padTo(" Idx", 6) + padTo("Name", 35) + padTo("Type", 4),
             padL("Clk Cur", 7) + " / " + padL("Clk Max", 8) + " MHz ",
             padL("Mem Use", 7) + " / " + padL("Mem Tot", 8) + " MiB ");
    line3(o, padL("Temp", 10) + "     " + padL("Power:Use", 12) + " / " + padL("Cap", 12) + "   ",
             "      Utilization      ",
             padL("Util%", 7) + "   " + padTo("Driver", 12) + " ");
    hr_cols(o, '=');

    if (s.devices.empty()) {
        line3(o, "  No supported device found", "", "");
    }

    for (const auto& d : s.devices) {
        emit_full_name(o, d);

        // row 1
        string c1 = sfmt("%4d  ", d.index) + padTo(d.name, NAME_W) + " " + padTo(d.type, 4);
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
        string r3    = padL(utils, 7) + "   " + padTo(d.driver, 12) + " ";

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
                if (++n % 9 == 0) { line1(o, row); row = cont; }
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
    line1(o, " " + padTo("Device", 9) + padTo("Unit", 42) + padL("Util%", 10)
             + padL("Clock", 15) + padL("Power", 15));
    hr_plain(o, '=');
    for (auto& r : rows) {
        const SubUnit* su = r.second;
        string line = " " + padTo(r.first, 9) + padTo(su->name, 42)
                    + padL(su->util_pct.has  ? sfmt("%.1f", su->util_pct.v)  : string(NA), 10)
                    + padL(su->clock_mhz.has ? sfmt("%.0f MHz", su->clock_mhz.v) : string(NA), 15)
                    + padL(su->power_w.has   ? sfmt("%.2f W", su->power_w.v)  : string(NA), 15);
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
         + "," + f("wddm", v.wddm) + "}";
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
"%s %s - unified CPU / GPU / NPU monitor for Intel platforms\n"
"%s\n"
"\n"
"USAGE\n"
"  xpu-top [OPTIONS]\n"
"\n"
"OPTIONS\n"
"  -i, --interval SEC     Sampling interval in seconds (default: 1.0, min: 0.1)\n"
"  -n, --count N          Take N samples, then exit (default: run until Ctrl+C)\n"
"      --once             Shorthand for --count 1\n"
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
"  -L, --list             List detected devices once and exit\n"
"  -h, --help             Show this help and exit\n"
"  -V, --version          Show version and exit\n"
"\n"
"DRIVER / FIRMWARE VERSIONS  (shown in the table header, --no-versions hides it)\n"
"  Linux   OS name        /etc/os-release PRETTY_NAME\n"
"          CPU microcode  /sys/devices/system/cpu/cpu0/microcode/version\n"
"          GPU driver     DRM_IOCTL_VERSION on /dev/dri/renderD* -> \"xe 1.1.0\"\n"
"                         (this is the DRM uAPI version; Linux has no vendor\n"
"                          build number for an in-tree kernel driver)\n"
"          GPU firmware   debugfs gt*/uc/guc_info + huc_info  (needs root)\n"
"          NPU driver     /sys/module/intel_vpu/version\n"
"          NPU firmware   debugfs accel/<BDF>/fw_version      (needs root)\n"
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
"HYBRID CPUs (Alder Lake and newer)\n"
"  P-cores, E-cores and the Low-Power E-core island are detected and reported\n"
"  separately: a summary line per class in the table, a grouped core grid, and\n"
"  dedicated p_/e_/lpe_ columns in CSV plus a core_classes array in JSON.\n"
"  Linux  : /sys/devices/cpu_core/cpus and /sys/devices/cpu_atom/cpus (perf\n"
"           hybrid PMU), or /sys/devices/system/cpu/types/*/cpumap.  Atom cores\n"
"           with no level-3 cache are the off-ring LP-E island.\n"
"  Windows: GetLogicalProcessorInformationEx EfficiencyClass - highest class is\n"
"           P, lowest is LP-E when three classes are reported.\n"
"  A non-hybrid CPU reports no core classes and every p_/e_/lpe_ column is N/A.\n"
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
"  xpu-top                          Live table, 1 second refresh\n"
"  xpu-top -i 2                     Live table, 2 second refresh\n"
"  xpu-top --once                   Print one table and exit\n"
"  xpu-top -f csv -i 1 > log.csv    Stream CSV to a file\n"
"  xpu-top -f csv -o log.csv        Same, using the built-in writer\n"
"  xpu-top -f json -n 60 -i 1       60 JSON samples, one per second\n"
"  xpu-top -f json --pretty --once  One pretty-printed JSON snapshot\n"
"  xpu-top --no-subunits            Table without the per-core grid\n"
"  xpu-top -f csv | your_tool       Pipe the live stream into another program\n"
"\n"
"METRIC AVAILABILITY\n"
"  Every metric uses the same schema on both operating systems.  A value the\n"
"  platform cannot provide is reported as N/A (null in JSON).\n"
"\n"
"                       Linux (Ubuntu 24.04)          Windows 10/11\n"
"  CPU util             /proc/stat                    PDH Processor Information\n"
"  CPU core types       cpu_core / cpu_atom sysfs     EfficiencyClass (WinAPI)\n"
"  CPU clock cur/max    cpufreq sysfs                 NtPowerInformation x PDH\n"
"  CPU memory           /proc/meminfo                 GlobalMemoryStatusEx\n"
"  CPU power            RAPL energy_uj (needs root)   Power Meter counter or N/A\n"
"  CPU power cap        RAPL constraint_0 (no root)   N/A\n"
"  CPU temperature      hwmon coretemp / thermal zone PDH Thermal Zone (Kelvin)\n"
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
"                       power/runtime_active_time\n"
"  NPU clock max        ivpu GET_PARAM CORE_CLOCK_RATE N/A\n"
"  NPU power            ivpu hwmon if present         N/A\n"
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
"  * Linux VRAM: mainline exposes NO sysfs path for Intel VRAM, so xpu-top uses\n"
"    DRM_IOCTL_XE_DEVICE_QUERY / DRM_IOCTL_I915_QUERY on the render node.  The\n"
"    total needs no privileges; \"used\" is gated on CAP_PERFMON in both drivers,\n"
"    so run as root to see it.  Integrated GPUs have no VRAM at all - their\n"
"    memory is the system RAM already reported on the CPU row.\n"
"  * Linux NPU power: NOT AVAILABLE, on either OS, by design of the hardware\n"
"    interfaces.  The ivpu driver registers no hwmon and exposes no energy\n"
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
"    the sysfs counters are closed:\n"
"      sudo sysctl -w kernel.perf_event_paranoid=0\n"
"  * Linux GPU power cap: taken from hwmon power1_max (card sustained PL1).  A\n"
"    read of 0 means PL1 is disabled, not 0 W, so xpu-top falls back to\n"
"    power1_rated_max and then power1_cap.  power1_crit is the I1 overcurrent\n"
"    protection point - an unrelated quantity, often about twice PL1 - and is\n"
"    reported as a sub-unit row rather than used as the cap.\n"
"  * Linux temperature: the CPU package sensor comes from hwmon coretemp.  A\n"
"    discrete GPU has its own hwmon sensor; an integrated GPU has none, so its\n"
"    temperature is N/A by design rather than borrowing the CPU value.\n"
"  * Linux: NPU access may require membership in the 'render' group:\n"
"      sudo usermod -aG render $USER   (re-login required)\n"
"  * Linux: integrated GPUs have no dedicated VRAM, so GPU memory is N/A and\n"
"    the memory kind is reported as Shared.\n"
"  * Windows: GPU Engine / GPU Adapter Memory counters may return no data\n"
"    unless the program runs from an elevated command prompt.\n"
"  * Windows: the NPU is a compute-only (MCDM) device.  It is identified by the\n"
"    LUID that appears in GPU Engine counters but belongs to no DXGI adapter.\n"
"  * The first sample of a run needs one full interval to compute deltas.\n"
"\n"
"%s\n"
"\n", XPU_TOP_NAME, XPU_TOP_VERSION, XPU_TOP_COPYRIGHT, CSV_HEADER, XPU_TOP_COPYRIGHT);
}

enum class Fmt { Table, Csv, Json };

struct Config {
    double interval    = 1.0;
    long   count       = -1;         // -1 = unlimited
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
        else if (a == "--no-versions")             { cfg.versions = VersionsMode::Off; }
        else if (a == "-d" || a == "--versions")   { cfg.versions = VersionsMode::Full; }
        else if (a == "--pretty")                  { cfg.pretty     = true;  }
        else if (a == "--color")                   { g_color        = true;  }
        else if (a == "--no-clear")                { cfg.clear      = false; }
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
