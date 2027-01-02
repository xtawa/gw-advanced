/*
 * Open-source VINTF 9.0 -> 8.0 Compatibility Interposer (`libvintfxml.so`) for
 * Android 15 (202404) `libvintf.so` running atop SM-L705F Android 16 (202504)
 * `/vendor` & `/odm`.
 *
 * Loaded directly via `DT_NEEDED` of `libvintf.so` (`libtinyxml2.so` ->
 * `libvintfxml.so`, exact 14-byte match; `libvintfxml.so` links `libtinyxml2.so`),
 * covering every system caller (`servicemanager`, `hwservicemanager`, `apexd`,
 * `system_server`/`libvintf_jni.so`, `vintf`, `lshal`, `dumpstate`) with ZERO
 * `LD_PRELOAD` and ZERO `noatsecure` SELinux relaxations.
 *
 * Intercepts `tinyxml2::XMLDocument::Parse(const char*, size_t)` to normalize
 * Android 16 VINTF XML metadata into Android 15 `libvintf` 8.0 syntax WITHOUT
 * touching `/vendor` or `/odm`:
 *   1. `<manifest version="9.0"` / `10.0` -> `version="8.0"`
 *   2. `<compatibility-matrix version="9.0"` / `10.0` -> `version="8.0"`
 *   3. `<sepolicy><version>202504</version>` -> `<version>202404</version>`
 *   4. `<system-sdk><version>36</version>` -> `<version>35</version>`
 *
 * Preserves all AIDL/HIDL HAL declarations, fqnames, and HAL versions intact.
 */

#include <dlfcn.h>
#include <cstddef>
#include <cstring>
#include <string>

namespace {

static void replace_all(std::string& s, const std::string& from, const std::string& to) {
    if (from.empty()) return;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
}

static bool needs_vintf_fixup(const char* xml, size_t len) {
    if (!xml || len < 16) return false;
    size_t probe = len < 2048 ? len : 2048;
    std::string view(xml, probe);
    return (view.find("<manifest ") != std::string::npos) ||
           (view.find("<compatibility-matrix ") != std::string::npos);
}

static void normalize_block(std::string& xml,
                            const char* open_tag,
                            const char* close_tag,
                            const char* from,
                            const char* to) {
    size_t start = xml.find(open_tag);
    while (start != std::string::npos) {
        size_t end = xml.find(close_tag, start);
        if (end == std::string::npos) break;
        std::string block = xml.substr(start, end - start);
        replace_all(block, from, to);
        xml.replace(start, end - start, block);
        start = xml.find(open_tag, start + block.size());
    }
}

static void normalize_vintf_xml(std::string& xml) {
    /* 1. Downgrade Android 16+ schema version="9.0"/"10.0" -> "8.0" */
    replace_all(xml, "version=\"9.0\"", "version=\"8.0\"");
    replace_all(xml, "version=\"10.0\"", "version=\"8.0\"");

    /* 2. Normalize device manifest <sepolicy><version>202504/202604</version> -> 202404 */
    normalize_block(xml, "<sepolicy>", "</sepolicy>",
                    "<version>202504</version>", "<version>202404</version>");
    normalize_block(xml, "<sepolicy>", "</sepolicy>",
                    "<version>202604</version>", "<version>202404</version>");

    /* 3. Normalize device compatibility matrix <system-sdk><version>36/37</version> -> 35 */
    normalize_block(xml, "<system-sdk>", "</system-sdk>",
                    "<version>36</version>", "<version>35</version>");
    normalize_block(xml, "<system-sdk>", "</system-sdk>",
                    "<version>37</version>", "<version>35</version>");
}

}  // namespace

extern "C" {

typedef int (*parse_fn_t)(void* doc, const char* xml, size_t nBytes);

__attribute__((visibility("default")))
int _ZN8tinyxml211XMLDocument5ParseEPKcj(void* doc, const char* xml, size_t nBytes) {
    static parse_fn_t real_parse = reinterpret_cast<parse_fn_t>(
        dlsym(RTLD_NEXT, "_ZN8tinyxml211XMLDocument5ParseEPKcj"));
    if (!real_parse) {
        return 1;
    }
    if (xml) {
        size_t actual_len = (nBytes == static_cast<size_t>(-1)) ? std::strlen(xml) : nBytes;
        if (needs_vintf_fixup(xml, actual_len)) {
            std::string patched(xml, actual_len);
            normalize_vintf_xml(patched);
            return real_parse(doc, patched.c_str(), patched.size());
        }
    }
    return real_parse(doc, xml, nBytes);
}

}  // extern "C"
