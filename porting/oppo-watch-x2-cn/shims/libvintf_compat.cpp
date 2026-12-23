/*
 * Open-source LD_PRELOAD Compatibility Interposer for Android 11 libvintf.so
 * (loaded by hwservicemanager.rc & servicemanager.rc via setenv LD_PRELOAD).
 *
 * Intercepts tinyxml2::XMLDocument::Parse(const char*, size_t) (an external
 * PLT call from libvintf.so -> libtinyxml2.so) to normalize Android 12-16
 * VINTF device manifest XML syntax into Android 11 libvintf 2.0:
 *   1. `<manifest version="9.0"` (or 3.0..10.0) -> `<manifest version="2.0"`
 *   2. Any single-integer `<version>N</version>` (e.g. `<sepolicy><version>202504</version>`
 *      and AIDL `<hal format="aidl"><version>4</version>`) -> `<version>N.0</version>`
 *   3. Merges duplicate `<hal format="aidl">` entries sharing the same `<name>`
 *      within a single manifest fragment (e.g., vibrator + VibratorManager,
 *      keymint + RemotelyProvisionedComponent), which Android 12+ permits
 *      but Android 11 libvintf rejects as "Duplicated manifest.hal entry".
 *
 * Leaves OWW251's /system/lib/libvintf.so and /system/lib/libtinyxml2.so
 * 100% unmodified and ABI-exact.
 */

#include <dlfcn.h>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <map>
#include <string>
#include <vector>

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
    std::string view(xml, len < 2048 ? len : 2048);
    return view.find("<manifest ") != std::string::npos;
}

static bool is_all_digits(const std::string& s) {
    if (s.empty()) return false;
    for (unsigned char c : s) {
        if (!std::isdigit(c)) return false;
    }
    return true;
}

static std::string extract_tag_text(const std::string& block, const char* open_tag, const char* close_tag) {
    size_t s = block.find(open_tag);
    if (s == std::string::npos) return "";
    s += std::strlen(open_tag);
    size_t e = block.find(close_tag, s);
    if (e == std::string::npos) return "";
    return block.substr(s, e - s);
}

static std::vector<std::string> extract_all_tags(const std::string& block, const char* open_tag, const char* close_tag) {
    std::vector<std::string> out;
    size_t pos = 0;
    size_t clen = std::strlen(close_tag);
    while ((pos = block.find(open_tag, pos)) != std::string::npos) {
        size_t e = block.find(close_tag, pos);
        if (e == std::string::npos) break;
        out.push_back(block.substr(pos, (e + clen) - pos));
        pos = e + clen;
    }
    return out;
}

/* Merge multiple <hal format="aidl"> blocks with identical <name> into one block */
static void merge_duplicate_aidl_hals(std::string& xml) {
    struct HalSpan {
        size_t start;
        size_t end;
        std::string name;
        bool is_aidl;
        std::string block;
    };
    std::vector<HalSpan> spans;
    size_t pos = 0;
    while ((pos = xml.find("<hal ", pos)) != std::string::npos) {
        size_t close = xml.find("</hal>", pos);
        if (close == std::string::npos) break;
        size_t end = close + 6;
        std::string blk = xml.substr(pos, end - pos);
        size_t tag_end = blk.find('>');
        std::string header = (tag_end != std::string::npos) ? blk.substr(0, tag_end + 1) : "";
        bool is_aidl = (header.find("format=\"aidl\"") != std::string::npos);
        std::string name = extract_tag_text(blk, "<name>", "</name>");
        spans.push_back({pos, end, name, is_aidl, blk});
        pos = end;
    }

    std::map<std::string, size_t> first_aidl_idx;
    std::vector<bool> drop(spans.size(), false);
    std::vector<std::string> extra_fqnames(spans.size());
    bool any_merged = false;

    for (size_t i = 0; i < spans.size(); i++) {
        if (!spans[i].is_aidl || spans[i].name.empty()) continue;
        auto it = first_aidl_idx.find(spans[i].name);
        if (it == first_aidl_idx.end()) {
            first_aidl_idx[spans[i].name] = i;
        } else {
            any_merged = true;
            drop[i] = true;
            for (const auto& fq : extract_all_tags(spans[i].block, "<fqname>", "</fqname>")) {
                extra_fqnames[it->second] += "\n        " + fq;
            }
        }
    }
    if (!any_merged) return;

    std::string rebuilt;
    rebuilt.reserve(xml.size() + 256);
    size_t cursor = 0;
    for (size_t i = 0; i < spans.size(); i++) {
        rebuilt.append(xml, cursor, spans[i].start - cursor);
        if (!drop[i]) {
            if (!extra_fqnames[i].empty()) {
                std::string blk = spans[i].block;
                size_t ins = blk.rfind("</hal>");
                if (ins != std::string::npos) {
                    blk.insert(ins, extra_fqnames[i] + "\n    ");
                }
                rebuilt.append(blk);
            } else {
                rebuilt.append(spans[i].block);
            }
        }
        cursor = spans[i].end;
    }
    rebuilt.append(xml, cursor, xml.size() - cursor);
    xml.swap(rebuilt);
}

static void normalize_vintf_xml(std::string& xml) {
    /* 1. Downgrade <manifest version="[3-9].0" / "10.0" to version="2.0" */
    for (char v = '3'; v <= '9'; v++) {
        std::string needle = std::string("version=\"") + v + ".0\"";
        replace_all(xml, needle, "version=\"2.0\"");
    }
    replace_all(xml, "version=\"10.0\"", "version=\"2.0\"");

    /* 2. Normalize every single-integer <version>N</version> -> <version>N.0</version> */
    size_t pos = 0;
    while ((pos = xml.find("<version>", pos)) != std::string::npos) {
        size_t body = pos + 9;
        size_t vend = xml.find("</version>", body);
        if (vend == std::string::npos) break;
        std::string ver = xml.substr(body, vend - body);
        if (is_all_digits(ver)) {
            xml.insert(vend, ".0");
            pos = vend + 12;
        } else {
            pos = vend + 10;
        }
    }

    /* 3. Merge duplicate <hal format="aidl"> entries with the same <name> */
    merge_duplicate_aidl_hals(xml);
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
        size_t actual_len = (nBytes == static_cast<size_t>(-1)) ? strlen(xml) : nBytes;
        if (needs_vintf_fixup(xml, actual_len)) {
            std::string patched(xml, actual_len);
            normalize_vintf_xml(patched);
            return real_parse(doc, patched.c_str(), patched.size());
        }
    }
    return real_parse(doc, xml, nBytes);
}

}  // extern "C"
