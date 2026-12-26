#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "common/types.hpp"

namespace cl::storage_match {

inline wchar_t ascii_lower_w(wchar_t c) {
    return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + 32) : c;
}

inline uint64_t ascii_bit_for(wchar_t c) {
    wchar_t lc = ascii_lower_w(c);
    if (lc >= L'a' && lc <= L'z') return uint64_t{1} << (lc - L'a');
    if (lc >= L'0' && lc <= L'9') return uint64_t{1} << (26 + (lc - L'0'));
    switch (lc) {
        case L'.': return uint64_t{1} << 36;
        case L'_': return uint64_t{1} << 37;
        case L'-': return uint64_t{1} << 38;
        case L' ': return uint64_t{1} << 39;
        default: return 0;
    }
}

inline uint64_t compute_ascii_mask(std::wstring_view s) {
    uint64_t m = 0;
    for (wchar_t c : s) {
        m |= ascii_bit_for(c);
    }
    return m;
}

inline bool is_word_boundary_char(wchar_t c) {
    return c == L'\\' || c == L'/' || c == L'_' || c == L'-' || c == L'.' || c == L' ' || c == L'(';
}

inline bool eq_ci_w(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (ascii_lower_w(a[i]) != ascii_lower_w(b[i])) return false;
    }
    return true;
}

inline bool starts_with_ci_w(std::wstring_view s, std::wstring_view prefix) {
    if (s.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        if (ascii_lower_w(s[i]) != ascii_lower_w(prefix[i])) return false;
    }
    return true;
}

inline size_t find_ci_w(std::wstring_view hay, std::wstring_view needle) {
    if (needle.empty()) return 0;
    if (hay.size() < needle.size()) return std::wstring_view::npos;
    wchar_t first = ascii_lower_w(needle[0]);
    size_t limit = hay.size() - needle.size();
    for (size_t i = 0; i <= limit; ++i) {
        if (ascii_lower_w(hay[i]) != first) continue;
        bool ok = true;
        for (size_t j = 1; j < needle.size(); ++j) {
            if (ascii_lower_w(hay[i + j]) != ascii_lower_w(needle[j])) {
                ok = false;
                break;
            }
        }
        if (ok) return i;
    }
    return std::wstring_view::npos;
}

// Iterative case-insensitive wildcard matcher supporting '*' and '?'
inline bool glob_match_ci_w(std::wstring_view text, std::wstring_view pattern) {
    size_t ti = 0, pi = 0;
    size_t star_p = std::wstring_view::npos;
    size_t star_t = 0;

    while (ti < text.size()) {
        if (pi < pattern.size() && (pattern[pi] == L'?' || ascii_lower_w(pattern[pi]) == ascii_lower_w(text[ti]))) {
            ++ti;
            ++pi;
        } else if (pi < pattern.size() && pattern[pi] == L'*') {
            star_p = pi++;
            star_t = ti;
        } else if (star_p != std::wstring_view::npos) {
            pi = star_p + 1;
            ti = ++star_t;
        } else {
            return false;
        }
    }
    while (pi < pattern.size() && pattern[pi] == L'*') ++pi;
    return pi == pattern.size();
}

inline std::wstring_view basename_w(std::wstring_view path) {
    size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring_view::npos) ? path : path.substr(pos + 1);
}

inline std::wstring_view extension_lower_w(std::wstring_view basename) {
    size_t pos = basename.rfind(L'.');
    if (pos == std::wstring_view::npos || pos + 1 >= basename.size()) return {};
    return basename.substr(pos + 1);
}

inline bool is_under_windows_dir_w(std::wstring_view full_path, std::wstring_view name) {
    if (full_path.size() < name.size() + 8) return false;
    std::wstring_view parent = full_path.substr(0, full_path.size() - name.size());
    if (!parent.empty() && (parent.back() == L'\\' || parent.back() == L'/')) {
        parent.remove_suffix(1);
    }
    return eq_ci_w(basename_w(parent), L"Windows");
}

inline bool name_in_list_ci_w(std::wstring_view val, const std::wstring_view* items, size_t count) {
    if (val.empty()) return false;
    for (size_t i = 0; i < count; ++i) {
        if (eq_ci_w(val, items[i])) return true;
    }
    return false;
}

inline bool contains_path_segment_ci_w(std::wstring_view path, std::wstring_view segment) {
    if (path.size() < segment.size() + 2) return false;
    size_t limit = path.size() - (segment.size() + 2);
    for (size_t i = 0; i <= limit; ++i) {
        if (path[i] != L'\\' && path[i] != L'/') continue;
        wchar_t after = path[i + 1 + segment.size()];
        if (after != L'\\' && after != L'/') continue;
        bool ok = true;
        for (size_t j = 0; j < segment.size(); ++j) {
            if (ascii_lower_w(path[i + 1 + j]) != ascii_lower_w(segment[j])) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

inline bool should_prune_dir_w(std::wstring_view full_path, std::wstring_view name) {
    if (name.empty() || name == L"." || name == L"..") return true;
    if (eq_ci_w(name, L"$Recycle.Bin") ||
        eq_ci_w(name, L"System Volume Information") ||
        eq_ci_w(name, L".git")) {
        return true;
    }
    static constexpr std::wstring_view kWindowsPruned[] = {
        L"WinSxS", L"System32", L"SysWOW64", L"Installer", L"servicing", L"SystemApps"
    };
    if (name_in_list_ci_w(name, kWindowsPruned, std::size(kWindowsPruned)) &&
        is_under_windows_dir_w(full_path, name)) {
        return true;
    }
    return false;
}

inline bool should_prune_user_cleanup_dir_w(std::wstring_view full_path, std::wstring_view name) {
    if (should_prune_dir_w(full_path, name)) return true;
    static constexpr std::wstring_view kUserCleanupPruned[] = {
        L"Windows", L"Program Files", L"Program Files (x86)", L"ProgramData",
        L"Recovery", L"Boot", L"MSOCache", L"AppData", L"WindowsApps",
        L"node_modules", L".venv", L"venv", L"__pycache__",
        L".gradle", L".cargo", L".rustup", L".m2",
        L"steamapps", L"Epic Games", L"Riot Games",
        L"Ubisoft Game Launcher", L"EA Games", L"Battle.net"
    };
    return name_in_list_ci_w(name, kUserCleanupPruned, std::size(kUserCleanupPruned));
}

inline bool is_system_or_app_binary_ext_w(std::wstring_view ext) {
    static constexpr std::wstring_view kBinaryExts[] = {
        L"dll", L"exe", L"sys", L"drv", L"ocx", L"cpl", L"mui", L"cat",
        L"msi", L"msp", L"pak", L"ucas", L"utoc", L"vpk",
        L"vhdx", L"vhd", L"vmdk", L"vdi",
        L"dat", L"db", L"sqlite", L"sqlite3", L"ldb",
        L"lib", L"obj", L"pdb", L"winmd"
    };
    return name_in_list_ci_w(ext, kBinaryExts, std::size(kBinaryExts));
}

inline bool is_installer_or_archive_ext_w(std::wstring_view ext) {
    static constexpr std::wstring_view kInstallerExts[] = {
        L"exe", L"msi", L"msix", L"appx",
        L"zip", L"7z", L"rar", L"tar", L"gz", L"iso"
    };
    return name_in_list_ci_w(ext, kInstallerExts, std::size(kInstallerExts));
}

inline int duplicate_keeper_score_w(std::wstring_view path) {
    int score = 0;
    static constexpr std::wstring_view kPreferredDirs[] = {
        L"documents", L"pictures", L"videos", L"music", L"desktop"
    };
    for (std::wstring_view seg : kPreferredDirs) {
        if (contains_path_segment_ci_w(path, seg)) {
            score += 30;
            break;
        }
    }
    if (contains_path_segment_ci_w(path, L"downloads") ||
        contains_path_segment_ci_w(path, L"temp")) {
        score -= 25;
    }
    std::wstring_view base = basename_w(path);
    static constexpr std::wstring_view kCopyMarkers[] = {
        L" (1)", L" (2)", L" (3)", L" - copy", L"_copy", L" copy"
    };
    for (std::wstring_view marker : kCopyMarkers) {
        if (find_ci_w(base, marker) != std::wstring_view::npos) {
            score -= 20;
            break;
        }
    }
    size_t depth = 0;
    for (wchar_t c : path) {
        if (c == L'\\' || c == L'/') ++depth;
    }
    if (depth > 6) {
        score -= static_cast<int>(std::min<size_t>(depth - 6, 10));
    }
    return score;
}

struct ParsedToken {
    std::wstring text; // lowercase
    uint64_t required_mask = 0;
    bool is_glob = false;
};

struct ParsedSearchQuery {
    std::vector<ParsedToken> tokens;
    std::vector<std::wstring> extensions; // lowercase, without leading '.'
    uint64_t min_size_bytes = 0;
    uint64_t max_size_bytes = UINT64_MAX;
    int min_age_days = 0;
    int max_age_days = 1000000;
    int max_results = 200;
    uint64_t all_tokens_mask = 0;
};

inline std::wstring utf8_to_lower_wide_simple(std::string_view s) {
    std::wstring out;
    out.reserve(s.size());
    // Convert UTF-8 via simple MultiByteToWideChar if available, else ASCII fallback
    // Header kept self-contained for both cl_core and cl_elevated.
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            out.push_back(ascii_lower_w(static_cast<wchar_t>(c)));
        } else {
            // Decode UTF-8 sequence
            uint32_t cp = c;
            int extra = 0;
            if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
            else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
            else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
            for (int k = 0; k < extra && (i + 1) < s.size(); ++k) {
                ++i;
                cp = (cp << 6) | (static_cast<unsigned char>(s[i]) & 0x3F);
            }
            if (cp <= 0xFFFF) {
                out.push_back(static_cast<wchar_t>(cp));
            } else {
                cp -= 0x10000;
                out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
                out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
            }
        }
    }
    return out;
}

inline bool parse_size_bytes(std::string_view val, uint64_t& out_bytes) {
    if (val.empty()) return false;
    size_t idx = 0;
    while (idx < val.size() && ((val[idx] >= '0' && val[idx] <= '9') || val[idx] == '.')) ++idx;
    if (idx == 0) return false;
    double num = 0.0;
    try {
        num = std::stod(std::string(val.substr(0, idx)));
    } catch (...) {
        return false;
    }
    std::string unit;
    for (size_t i = idx; i < val.size(); ++i) {
        char c = val[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        unit.push_back(c);
    }
    double mult = 1.0;
    if (unit == "kb" || unit == "k") mult = 1024.0;
    else if (unit == "mb" || unit == "m" || unit.empty()) mult = 1024.0 * 1024.0;
    else if (unit == "gb" || unit == "g") mult = 1024.0 * 1024.0 * 1024.0;
    else if (unit == "b") mult = 1.0;
    else return false;

    if (num < 0.0) num = 0.0;
    out_bytes = static_cast<uint64_t>(num * mult);
    return true;
}

inline bool parse_days(std::string_view val, int& out_days) {
    if (val.empty()) return false;
    if (val.back() == 'd' || val.back() == 'D') val.remove_suffix(1);
    if (val.empty()) return false;
    try {
        out_days = std::max(0, std::stoi(std::string(val)));
        return true;
    } catch (...) {
        return false;
    }
}

inline void add_ext_list(std::vector<std::wstring>& out, std::string_view raw) {
    size_t start = 0;
    while (start < raw.size()) {
        size_t comma = raw.find(',', start);
        std::string_view part = (comma == std::string_view::npos) ? raw.substr(start) : raw.substr(start, comma - start);
        while (!part.empty() && (part.front() == ' ' || part.front() == '.' || part.front() == '*')) part.remove_prefix(1);
        while (!part.empty() && part.back() == ' ') part.remove_suffix(1);
        if (!part.empty()) {
            std::wstring w = utf8_to_lower_wide_simple(part);
            if (std::find(out.begin(), out.end(), w) == out.end()) {
                out.push_back(std::move(w));
            }
        }
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
}

inline ParsedSearchQuery parse_search_query(const StorageSearchRequest& req) {
    ParsedSearchQuery q;
    if (!req.ext_filter.empty()) {
        add_ext_list(q.extensions, req.ext_filter);
    }
    if (req.min_size_mb > 0.0) {
        q.min_size_bytes = static_cast<uint64_t>(req.min_size_mb * 1024.0 * 1024.0);
    }
    if (req.min_age_days > 0) {
        q.min_age_days = req.min_age_days;
    }
    q.max_results = std::clamp(req.max_results, 1, 200);

    std::string_view sv = req.query;
    size_t pos = 0;
    while (pos < sv.size()) {
        while (pos < sv.size() && (sv[pos] == ' ' || sv[pos] == '\t')) ++pos;
        if (pos >= sv.size()) break;
        size_t end = sv.find_first_of(" \t", pos);
        std::string_view tok = (end == std::string_view::npos) ? sv.substr(pos) : sv.substr(pos, end - pos);
        pos = (end == std::string_view::npos) ? sv.size() : end + 1;

        std::string low_ascii;
        low_ascii.reserve(tok.size());
        for (char c : tok) {
            low_ascii.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c);
        }

        if (low_ascii.rfind("ext:", 0) == 0) {
            add_ext_list(q.extensions, tok.substr(4));
            continue;
        }
        if (low_ascii.size() > 1 && low_ascii[0] == '>') {
            std::string_view rest = tok.substr(1);
            if (!rest.empty() && (rest.back() == 'd' || rest.back() == 'D')) {
                int d = 0;
                if (parse_days(rest, d)) q.min_age_days = std::max(q.min_age_days, d);
                continue;
            }
            uint64_t b = 0;
            if (parse_size_bytes(rest, b)) q.min_size_bytes = std::max(q.min_size_bytes, b);
            continue;
        }
        if (low_ascii.size() > 1 && low_ascii[0] == '<') {
            std::string_view rest = tok.substr(1);
            if (!rest.empty() && (rest.back() == 'd' || rest.back() == 'D')) {
                int d = 0;
                if (parse_days(rest, d)) q.max_age_days = std::min(q.max_age_days, d);
                continue;
            }
            uint64_t b = 0;
            if (parse_size_bytes(rest, b)) q.max_size_bytes = std::min(q.max_size_bytes, b);
            continue;
        }

        ParsedToken pt;
        pt.text = utf8_to_lower_wide_simple(tok);
        for (wchar_t c : pt.text) {
            if (c == L'*' || c == L'?') {
                pt.is_glob = true;
            } else {
                pt.required_mask |= ascii_bit_for(c);
            }
        }
        q.all_tokens_mask |= pt.required_mask;
        q.tokens.push_back(std::move(pt));
    }

    return q;
}

inline bool ext_matches(const ParsedSearchQuery& q, std::wstring_view basename) {
    if (q.extensions.empty()) return true;
    std::wstring_view ext = extension_lower_w(basename);
    if (ext.empty()) return false;
    for (const auto& allowed : q.extensions) {
        if (eq_ci_w(ext, allowed)) return true;
    }
    return false;
}

// Returns ranked score: 0 = no match, 100 exact basename, 80 prefix, 60 word-boundary, 40 basename substring, 20 path substring
inline int score_search_name(const ParsedSearchQuery& q,
                             std::wstring_view full_path,
                             std::wstring_view basename,
                             uint64_t precomputed_path_mask = 0) {
    if (!ext_matches(q, basename)) return 0;
    if (q.tokens.empty()) return 40;

    uint64_t path_mask = precomputed_path_mask != 0 ? precomputed_path_mask : compute_ascii_mask(full_path);
    if ((path_mask & q.all_tokens_mask) != q.all_tokens_mask) {
        return 0; // Fast bitmask rejection in nanoseconds
    }

    int min_token_score = 100;
    for (const auto& pt : q.tokens) {
        int ts = 0;
        if (pt.is_glob) {
            if (glob_match_ci_w(basename, pt.text)) {
                ts = 80;
            } else if (glob_match_ci_w(full_path, pt.text)) {
                ts = 20;
            } else {
                return 0;
            }
        } else {
            if (eq_ci_w(basename, pt.text)) {
                ts = 100;
            } else if (starts_with_ci_w(basename, pt.text)) {
                ts = 80;
            } else {
                size_t bpos = find_ci_w(basename, pt.text);
                if (bpos != std::wstring_view::npos) {
                    if (bpos == 0 || is_word_boundary_char(basename[bpos - 1])) {
                        ts = 60;
                    } else {
                        ts = 40;
                    }
                } else {
                    size_t ppos = find_ci_w(full_path, pt.text);
                    if (ppos != std::wstring_view::npos) {
                        ts = 20;
                    } else {
                        return 0;
                    }
                }
            }
        }
        if (ts < min_token_score) min_token_score = ts;
    }
    return min_token_score;
}

} // namespace cl::storage_match
