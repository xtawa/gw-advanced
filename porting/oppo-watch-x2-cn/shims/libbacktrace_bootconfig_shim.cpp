/*
 * libbacktrace.so bootconfig-compatibility shim for China OPPO Watch X2 (OWW251, Android 11)
 * running on Samsung Galaxy Watch Ultra (SM-L705F, Android 16 / GKI 6.1.134).
 *
 * Root cause proven on real SM-L705F hardware:
 *   SM-L705F's Android 16 bootloader passes `androidboot.hardware=s5e5535` and ~178 other
 *   `androidboot.*` boot parameters exclusively via Linux bootconfig (`/proc/bootconfig`),
 *   NOT `/proc/cmdline`. OWW251's Android 11 `/system/bin/init` (and `ueventd` symlink -> init)
 *   predates Android 12's `ProcessBootconfig()`, so `ExportKernelBootProps()` fell back to
 *   `ro.hardware=unknown`, breaking `init.${ro.hardware}.rc`, `ueventd.${ro.hardware}.rc`,
 *   `fstab.${ro.hardware}`, and `ReadDefaultFstab()`.
 *
 * Mechanism (zero APEX/linker-namespace blast radius, preserves KernelSU & SELinux):
 *   `/system/lib/libbacktrace.so` is left 100% UNMODIFIED so isolated APEX namespaces
 *   such as `com.android.art` (`libart.so`) resolve every Backtrace/BacktraceMap symbol
 *   directly from stock `libbacktrace.so`. This shim is installed as `/system/lib/libbacktrac0.so`
 *   (`SONAME=libbacktrac0.so`, `DT_NEEDED: libbacktrace.so, libbase.so, ...`), and ONLY
 *   `/system/bin/init` (also invoked via `/system/bin/ueventd` symlink) has its single
 *   `DT_NEEDED[0]` string patched equal-length from `libbacktrace.so` -> `libbacktrac0.so`
 *   (1 byte in .dynstr, zero segment shifts). Bionic BFS binds `init`/`ueventd`/`libfs_mgr`
 *   to this shim's `android::base::ReadFileToString()`, which merges `androidboot.*` entries
 *   from `/proc/bootconfig` ONLY when `path == "/proc/cmdline"`.
 */

#include <atomic>
#include <cctype>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <string>
#include <unistd.h>

namespace {

using ReadFileToStringFn = bool (*)(const std::string&, std::string*, bool);

constexpr const char* kReadFileToStringSym =
    "_ZN7android4base16ReadFileToStringERKNSt3__112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEEPS7_b";

std::atomic<ReadFileToStringFn> g_real_read_file_to_string{nullptr};

std::string trimAscii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

bool cmdlineHasKey(const std::string& cmdline, const std::string& key) {
    const std::string needle = key + "=";
    size_t pos = 0;
    while ((pos = cmdline.find(needle, pos)) != std::string::npos) {
        if (pos == 0 || cmdline[pos - 1] == ' ' || cmdline[pos - 1] == '\t' ||
            cmdline[pos - 1] == '\n' || cmdline[pos - 1] == '\r') {
            return true;
        }
        pos += needle.size();
    }
    return false;
}

bool fallbackReadFile(const std::string& path, std::string* content, bool follow_symlinks) {
    if (!content) return false;
    content->clear();
    int flags = O_RDONLY | O_CLOEXEC | (follow_symlinks ? 0 : O_NOFOLLOW);
    int fd = open(path.c_str(), flags);
    if (fd < 0) return false;
    char buf[4096];
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        content->append(buf, static_cast<size_t>(n));
    }
    close(fd);
    return n == 0;
}

void mergeBootconfigIntoCmdline(const std::string& bootconfig, std::string* cmdline) {
    if (!cmdline || bootconfig.empty()) return;

    bool had_trailing_nl = (!cmdline->empty() && cmdline->back() == '\n');
    while (!cmdline->empty() &&
           (cmdline->back() == '\n' || cmdline->back() == '\r' || cmdline->back() == ' ')) {
        cmdline->pop_back();
    }

    size_t line_start = 0;
    while (line_start < bootconfig.size()) {
        size_t line_end = bootconfig.find('\n', line_start);
        if (line_end == std::string::npos) line_end = bootconfig.size();
        std::string line = bootconfig.substr(line_start, line_end - line_start);
        line_start = (line_end < bootconfig.size()) ? (line_end + 1) : bootconfig.size();

        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string key = trimAscii(line.substr(0, eq));
        if (key.rfind("androidboot.", 0) != 0) continue;
        if (cmdlineHasKey(*cmdline, key)) continue;

        std::string raw_val = trimAscii(line.substr(eq + 1));

        // Match AOSP ImportBootconfig: collapse `", "` list separator to `,`, strip all `"`.
        std::string val;
        val.reserve(raw_val.size());
        for (size_t i = 0; i < raw_val.size(); ) {
            if (i + 3 <= raw_val.size() &&
                raw_val[i] == '"' && raw_val[i + 1] == ',' && raw_val[i + 2] == ' ') {
                val.push_back(',');
                i += 3;
                if (i < raw_val.size() && raw_val[i] == '"') ++i;
            } else if (raw_val[i] == '"') {
                ++i;
            } else {
                val.push_back(raw_val[i]);
                ++i;
            }
        }
        val = trimAscii(val);

        if (!cmdline->empty()) cmdline->push_back(' ');
        cmdline->append(key);
        cmdline->push_back('=');
        bool needs_quote = (val.find(' ') != std::string::npos || val.find('\t') != std::string::npos);
        if (needs_quote) cmdline->push_back('"');
        cmdline->append(val);
        if (needs_quote) cmdline->push_back('"');
    }

    if (had_trailing_nl) cmdline->push_back('\n');
}

}  // namespace

namespace android {
namespace base {

__attribute__((visibility("default")))
bool ReadFileToString(const std::string& path, std::string* content, bool follow_symlinks) {
    ReadFileToStringFn fn = g_real_read_file_to_string.load(std::memory_order_acquire);
    if (!fn) {
        void* h = dlopen("libbase.so", RTLD_NOLOAD | RTLD_NOW);
        if (!h) h = dlopen("libbase.so", RTLD_NOW);
        if (h) {
            auto resolved = reinterpret_cast<ReadFileToStringFn>(dlsym(h, kReadFileToStringSym));
            if (resolved && resolved != &ReadFileToString) {
                g_real_read_file_to_string.store(resolved, std::memory_order_release);
                fn = resolved;
            }
        }
    }

    bool ok = fn ? fn(path, content, follow_symlinks)
                 : fallbackReadFile(path, content, follow_symlinks);
    if (ok && content && path == "/proc/cmdline") {
        std::string bc;
        bool bc_ok = fn ? fn("/proc/bootconfig", &bc, true)
                        : fallbackReadFile("/proc/bootconfig", &bc, true);
        if (bc_ok && !bc.empty()) {
            mergeBootconfigIntoCmdline(bc, content);
        }
    }
    return ok;
}

}  // namespace base
}  // namespace android
