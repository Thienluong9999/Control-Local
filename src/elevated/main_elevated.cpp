#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <winioctl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "common/app_modes.hpp"
#include "common/config.hpp"
#include "common/storage_match.hpp"
#include "common/types.hpp"
#include "common/win_utils.hpp"
#include "daemon/fps_etw.hpp"

namespace {

using NtSetSystemInformationFn = LONG(NTAPI*)(INT, PVOID, ULONG);

constexpr INT kSystemMemoryListInformation = 80;
constexpr ULONG kMemoryPurgeStandbyList = 4;
constexpr uint64_t kTicksPerDay = 864000000000ULL;

uint64_t ft_to_u64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

uint64_t now_ft_u64() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    return ft_to_u64(ft);
}

int age_days_from_ft(uint64_t mtime, uint64_t now_ft) {
    if (mtime == 0 || mtime >= now_ft) return 0;
    return static_cast<int>((now_ft - mtime) / kTicksPerDay);
}

std::wstring normalize_drive_letter_w(std::string_view raw) {
    wchar_t drv = L'C';
    if (!raw.empty() && ((raw[0] >= 'A' && raw[0] <= 'Z') || (raw[0] >= 'a' && raw[0] <= 'z'))) {
        drv = static_cast<wchar_t>(raw[0] >= 'a' ? (raw[0] - 32) : raw[0]);
    }
    std::wstring out;
    out.push_back(drv);
    out.push_back(L':');
    return out;
}

std::wstring join_w(std::wstring_view dir, std::wstring_view name) {
    std::wstring out;
    out.reserve(dir.size() + 1 + name.size());
    out.append(dir);
    if (!out.empty() && out.back() != L'\\') out.push_back(L'\\');
    out.append(name);
    return out;
}

// STRICTLY READ-ONLY Storage Deep Scan & NTFS MFT Fast Search
// ZERO file deletion APIs are called anywhere in this section.

struct MftDirNode {
    uint64_t parent_frn = 0;
    std::wstring name;
};

struct MftHit {
    int score = 0;
    std::wstring path;
    bool operator>(const MftHit& o) const {
        if (score != o.score) return score > o.score;
        return path.size() < o.path.size();
    }
};

struct ElevRankedFile {
    uint64_t size_bytes = 0;
    int age_days = 0;
    int score = 0;
    std::wstring path;
    bool operator>(const ElevRankedFile& o) const {
        if (score != o.score) return score > o.score;
        return size_bytes > o.size_bytes;
    }
};

struct ElevWorkQueue {
    std::mutex mtx;
    std::condition_variable cv;
    std::deque<std::wstring> dirs;
    size_t active = 0;
    bool done = false;

    void push_batch(std::vector<std::wstring>& batch) {
        if (batch.empty()) return;
        {
            std::lock_guard<std::mutex> lk(mtx);
            for (auto& d : batch) dirs.push_back(std::move(d));
        }
        batch.clear();
        cv.notify_all();
    }

    bool pop(std::wstring& out) {
        std::unique_lock<std::mutex> lk(mtx);
        while (true) {
            if (!dirs.empty()) {
                out = std::move(dirs.front());
                dirs.pop_front();
                ++active;
                return true;
            }
            if (active == 0 || done) {
                done = true;
                cv.notify_all();
                return false;
            }
            cv.wait_for(lk, std::chrono::milliseconds(50));
        }
    }

    void finish_one() {
        std::lock_guard<std::mutex> lk(mtx);
        if (active > 0) --active;
        if (dirs.empty() && active == 0) {
            done = true;
            cv.notify_all();
        }
    }
};

bool is_ntfs_volume(const std::wstring& drv_colon) {
    std::wstring root = drv_colon + L"\\";
    wchar_t fs_name[64]{};
    if (!GetVolumeInformationW(root.c_str(), nullptr, 0, nullptr, nullptr, nullptr, fs_name, 64)) {
        return false;
    }
    return cl::storage_match::eq_ci_w(fs_name, L"NTFS");
}

bool reconstruct_mft_path(uint64_t parent_frn,
                          const std::wstring& name,
                          const std::wstring& drv_root,
                          const std::unordered_map<uint64_t, MftDirNode>& dirs,
                          std::wstring& out_path) {
    std::vector<std::wstring_view> parts;
    parts.push_back(name);
    uint64_t cur = parent_frn;
    for (int depth = 0; depth < 64; ++depth) {
        auto it = dirs.find(cur);
        if (it == dirs.end()) break;
        if (it->second.name.empty() || it->second.name == L".") break;
        parts.push_back(it->second.name);
        if (it->second.parent_frn == cur) break;
        cur = it->second.parent_frn;
    }
    out_path = drv_root;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
        if (!out_path.empty() && out_path.back() != L'\\') out_path.push_back(L'\\');
        out_path.append(*it);
    }
    return true;
}

std::pair<bool, std::string> do_elevated_mft_search(const std::wstring& drv_colon,
                                                    const cl::StorageSearchRequest& sreq,
                                                    std::vector<cl::StorageCandidate>& out_cands,
                                                    uint64_t& out_files,
                                                    uint64_t& out_dirs,
                                                    bool& out_used_mft) {
    out_used_mft = false;
    out_files = 0;
    out_dirs = 0;
    out_cands.clear();

    if (!is_ntfs_volume(drv_colon)) {
        return {false, "Volume is not NTFS"};
    }

    std::wstring vol_path = L"\\\\.\\" + drv_colon;
    // Strictly GENERIC_READ only!
    HANDLE hVol = CreateFileW(vol_path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, 0, nullptr);
    if (hVol == INVALID_HANDLE_VALUE) {
        return {false, "Open volume read-only failed err=" + std::to_string(GetLastError())};
    }

    USN_JOURNAL_DATA_V0 ujd{};
    DWORD bytes_ret = 0;
    DWORDLONG high_usn = 0;
    if (DeviceIoControl(hVol, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &ujd, sizeof(ujd), &bytes_ret, nullptr)) {
        high_usn = static_cast<DWORDLONG>(ujd.NextUsn);
    } else {
        high_usn = 0x7FFFFFFFFFFFFFFFULL;
    }

    auto parsed = cl::storage_match::parse_search_query(sreq);
    size_t max_hits = static_cast<size_t>(std::clamp(sreq.max_results, 1, 200));
    std::wstring drv_root = drv_colon + L"\\";

    std::unordered_map<uint64_t, MftDirNode> dir_map;
    dir_map.reserve(32768);

    struct PendingMftMatch {
        int score = 0;
        uint64_t parent_frn = 0;
        std::wstring name;
    };
    std::vector<PendingMftMatch> raw_matches;
    raw_matches.reserve(1024);

    // Compact 1 MB reusable buffer for FSCTL_ENUM_USN_DATA
    std::vector<uint8_t> buf(1024 * 1024);
    MFT_ENUM_DATA_V0 med{};
    med.StartFileReferenceNumber = 0;
    med.LowUsn = 0;
    med.HighUsn = static_cast<USN>(high_usn);

    uint64_t files_cnt = 0;
    uint64_t dirs_cnt = 0;

    while (DeviceIoControl(hVol, FSCTL_ENUM_USN_DATA, &med, sizeof(med),
                           buf.data(), static_cast<DWORD>(buf.size()), &bytes_ret, nullptr)) {
        if (bytes_ret <= sizeof(DWORDLONG)) break;
        DWORD offset = sizeof(DWORDLONG);
        while (offset + sizeof(USN_RECORD_V2) <= bytes_ret) {
            auto* rec = reinterpret_cast<USN_RECORD_V2*>(buf.data() + offset);
            if (rec->RecordLength == 0 || offset + rec->RecordLength > bytes_ret) break;
            std::wstring_view name(reinterpret_cast<const wchar_t*>(
                                       reinterpret_cast<const uint8_t*>(rec) + rec->FileNameOffset),
                                   rec->FileNameLength / sizeof(wchar_t));
            bool is_dir = (rec->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            bool is_reparse = (rec->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;

            if (is_dir) {
                ++dirs_cnt;
                if (dir_map.size() < 200000 && !name.empty() && !is_reparse) {
                    uint64_t frn = rec->FileReferenceNumber & 0x0000FFFFFFFFFFFFULL;
                    uint64_t pfrn = rec->ParentFileReferenceNumber & 0x0000FFFFFFFFFFFFULL;
                    dir_map[frn] = {pfrn, std::wstring(name)};
                }
            } else {
                ++files_cnt;
                // Pre-filter on filename first in UTF-16 (zero GetFileAttributesExW syscalls during enum!)
                if (cl::storage_match::ext_matches(parsed, name)) {
                    int sc = cl::storage_match::score_search_name(parsed, name, name, 0);
                    if (sc > 0 && raw_matches.size() < 2000) {
                        uint64_t pfrn = rec->ParentFileReferenceNumber & 0x0000FFFFFFFFFFFFULL;
                        raw_matches.push_back({sc, pfrn, std::wstring(name)});
                    }
                }
            }
            offset += rec->RecordLength;
        }
        med.StartFileReferenceNumber = *reinterpret_cast<DWORDLONG*>(buf.data());
    }
    CloseHandle(hVol);

    out_used_mft = true;
    out_files = files_cnt;
    out_dirs = dirs_cnt;

    // Sort matches by score descending and only call GetFileAttributesExW on top <= 200 matched paths
    std::sort(raw_matches.begin(), raw_matches.end(), [](const auto& a, const auto& b) {
        return a.score > b.score;
    });

    uint64_t now_ft = now_ft_u64();
    std::wstring root_filter = sreq.root_path.empty() ? L"" : cl::win::utf8_to_wide(sreq.root_path);
    std::replace(root_filter.begin(), root_filter.end(), L'/', L'\\');

    for (const auto& m : raw_matches) {
        if (out_cands.size() >= max_hits) break;
        std::wstring full_w;
        reconstruct_mft_path(m.parent_frn, m.name, drv_root, dir_map, full_w);
        if (root_filter.size() > 3 && !cl::storage_match::starts_with_ci_w(full_w, root_filter)) {
            continue;
        }
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExW(full_w.c_str(), GetFileExInfoStandard, &fad)) continue;
        if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

        uint64_t sz = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
        if (sz < parsed.min_size_bytes || sz > parsed.max_size_bytes) continue;
        int age = age_days_from_ft(ft_to_u64(fad.ftLastWriteTime), now_ft);
        if (age < parsed.min_age_days || age > parsed.max_age_days) continue;

        cl::StorageCandidate c;
        c.id = cl::win::generate_id("mft");
        c.path = cl::win::wide_to_utf8(full_w);
        c.group_label = "MFT Score " + std::to_string(m.score);
        c.category = "search_hit";
        c.risk = "review";
        c.size_bytes = sz;
        c.file_count = 1;
        c.age_days = age;
        c.is_dir = false;
        c.top_extensions = cl::win::wide_to_utf8(cl::storage_match::extension_lower_w(m.name));
        out_cands.push_back(std::move(c));
    }

    return {true, "MFT read-only search found " + std::to_string(out_cands.size()) + " match(es)"};
}

std::pair<bool, std::string> do_elevated_parallel_walk(const std::wstring& root_w,
                                                       bool is_search,
                                                       const cl::StorageSearchRequest& sreq,
                                                       double min_size_mb,
                                                       std::vector<cl::StorageCandidate>& out_cands,
                                                       uint64_t& out_files,
                                                       uint64_t& out_dirs) {
    out_cands.clear();
    out_files = 0;
    out_dirs = 0;

    auto parsed = cl::storage_match::parse_search_query(sreq);
    size_t cap = is_search ? static_cast<size_t>(std::clamp(sreq.max_results, 1, 200)) : 100;
    uint64_t min_bytes = is_search ? parsed.min_size_bytes
                                   : static_cast<uint64_t>(std::max(0.0, min_size_mb) * 1024.0 * 1024.0);
    uint64_t now_ft = now_ft_u64();

    ElevWorkQueue wq;
    wq.dirs.push_back(root_w);
    std::atomic<uint64_t> files_cnt{0};
    std::atomic<uint64_t> dirs_cnt{0};
    std::mutex pq_mtx;
    std::priority_queue<ElevRankedFile, std::vector<ElevRankedFile>, std::greater<ElevRankedFile>> pq;

    auto worker_fn = [&]() {
        std::wstring cur_dir;
        std::vector<std::wstring> sub_batch;
        sub_batch.reserve(32);

        while (wq.pop(cur_dir)) {
            std::wstring pattern = join_w(cur_dir, L"*");
            WIN32_FIND_DATAW ffd{};
            HANDLE hFind = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &ffd,
                                            FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
            if (hFind != INVALID_HANDLE_VALUE) {
                uint64_t lf = 0, ld = 0;
                do {
                    std::wstring_view name(ffd.cFileName);
                    if (name == L"." || name == L"..") continue;
                    if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
                    if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                        std::wstring child = join_w(cur_dir, name);
                        if (cl::storage_match::should_prune_dir_w(child, name)) continue;
                        ++ld;
                        sub_batch.push_back(std::move(child));
                        if (sub_batch.size() >= 32) wq.push_batch(sub_batch);
                    } else {
                        ++lf;
                        uint64_t sz = (static_cast<uint64_t>(ffd.nFileSizeHigh) << 32) | ffd.nFileSizeLow;
                        if (sz < min_bytes) continue;
                        int age = age_days_from_ft(ft_to_u64(ffd.ftLastWriteTime), now_ft);
                        if (is_search && (sz > parsed.max_size_bytes || age < parsed.min_age_days || age > parsed.max_age_days)) {
                            continue;
                        }
                        std::wstring full = join_w(cur_dir, name);
                        int sc = is_search ? cl::storage_match::score_search_name(parsed, full, name, 0) : 50;
                        if (sc <= 0) continue;

                        ElevRankedFile rf{sz, age, sc, std::move(full)};
                        std::lock_guard<std::mutex> lk(pq_mtx);
                        if (pq.size() < cap) pq.push(std::move(rf));
                        else if (rf > pq.top()) { pq.pop(); pq.push(std::move(rf)); }
                    }
                } while (FindNextFileW(hFind, &ffd));
                FindClose(hFind);
                wq.push_batch(sub_batch);
                files_cnt.fetch_add(lf, std::memory_order_relaxed);
                dirs_cnt.fetch_add(ld, std::memory_order_relaxed);
            }
            wq.finish_one();
        }
    };

    const unsigned n_threads = std::min<unsigned>(4, std::max<unsigned>(1, std::thread::hardware_concurrency() / 2));
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < n_threads; ++i) threads.emplace_back(worker_fn);
    for (auto& t : threads) t.join();

    out_files = files_cnt.load();
    out_dirs = dirs_cnt.load();

    std::vector<ElevRankedFile> ranked;
    while (!pq.empty()) { ranked.push_back(std::move(pq.top())); pq.pop(); }
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.size_bytes > b.size_bytes;
    });
    for (const auto& rf : ranked) {
        cl::StorageCandidate c;
        c.id = cl::win::generate_id(is_search ? "es" : "ed");
        c.path = cl::win::wide_to_utf8(rf.path);
        c.group_label = is_search ? ("Admin Score " + std::to_string(rf.score)) : "Admin Deep Scan";
        c.category = is_search ? "search_hit" : "large_file";
        c.risk = "review";
        c.size_bytes = rf.size_bytes;
        c.file_count = 1;
        c.age_days = rf.age_days;
        c.is_dir = false;
        c.top_extensions = cl::win::wide_to_utf8(cl::storage_match::extension_lower_w(
            cl::storage_match::basename_w(rf.path)));
        out_cands.push_back(std::move(c));
    }

    return {true, (is_search ? "Admin parallel search found " : "Admin deep scan found ") +
                      std::to_string(out_cands.size()) + " item(s)"};
}

std::pair<bool, std::string> do_storage_deep_scan(const nlohmann::json& req,
                                                  const std::filesystem::path& scan_out_path) {
    auto t0 = std::chrono::steady_clock::now();
    std::string nonce = req.value("nonce", "");
    std::string submode = req.value("submode", "deep_scan");
    std::string drive = req.value("drive", "C:");
    std::string root_path = req.value("root_path", "");
    double min_size_mb = req.value("min_size_mb", 200.0);

    std::wstring drv_colon = normalize_drive_letter_w(drive);
    std::wstring root_w = root_path.empty() ? (drv_colon + L"\\") : cl::win::utf8_to_wide(root_path);
    std::replace(root_w.begin(), root_w.end(), L'/', L'\\');
    if (root_w.size() == 2 && root_w[1] == L':') root_w.push_back(L'\\');

    std::vector<cl::StorageCandidate> cands;
    uint64_t files = 0, dirs = 0;
    bool used_mft = false;
    bool ok = false;
    std::string msg;

    if (submode == "search") {
        cl::StorageSearchRequest sreq;
        sreq.query = req.value("query", "");
        sreq.root_path = root_path;
        sreq.ext_filter = req.value("ext_filter", "");
        sreq.min_size_mb = req.value("min_size_mb", 0.0);
        sreq.min_age_days = req.value("min_age_days", 0);
        sreq.max_results = req.value("max_results", 200);

        std::tie(ok, msg) = do_elevated_mft_search(drv_colon, sreq, cands, files, dirs, used_mft);
        if (!ok) {
            // Fallback to elevated parallel FindFirstFileExW on non-NTFS volumes or journal errors
            std::tie(ok, msg) = do_elevated_parallel_walk(root_w, true, sreq, 0.0, cands, files, dirs);
        }
    } else {
        cl::StorageSearchRequest dummy;
        std::tie(ok, msg) = do_elevated_parallel_walk(root_w, false, dummy, min_size_mb, cands, files, dirs);
    }

    uint64_t elapsed_ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count());

    nlohmann::json out = {
        {"nonce", nonce},
        {"ok", ok},
        {"message", msg},
        {"used_admin_mft", used_mft},
        {"files_scanned", files},
        {"dirs_scanned", dirs},
        {"elapsed_ms", elapsed_ms},
        {"candidates", cands}
    };
    // Keep summary compact (< 128 KB)
    if (out.dump().size() > 120000 && cands.size() > 50) {
        cands.resize(50);
        out["candidates"] = cands;
    }
    cl::win::write_json_file_atomic(scan_out_path, out, 0);
    return {ok, msg};
}

bool enable_privilege(const wchar_t* priv_name) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        return false;
    }
    LUID luid{};
    bool ok = false;
    if (LookupPrivilegeValueW(nullptr, priv_name, &luid)) {
        TOKEN_PRIVILEGES tp{};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Luid = luid;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
        ok = (GetLastError() == ERROR_SUCCESS);
    }
    CloseHandle(token);
    return ok;
}

std::pair<bool, std::string> do_purge_standby() {
    if (!enable_privilege(SE_PROF_SINGLE_PROCESS_NAME)) {
        return {false, "Failed to enable SeProfileSingleProcessPrivilege (requires elevation)"};
    }
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return {false, "ntdll.dll unavailable"};
    auto fn = reinterpret_cast<NtSetSystemInformationFn>(GetProcAddress(ntdll, "NtSetSystemInformation"));
    if (!fn) return {false, "NtSetSystemInformation unavailable"};

    ULONG cmd = kMemoryPurgeStandbyList;
    LONG status = fn(kSystemMemoryListInformation, &cmd, sizeof(cmd));
    if (status < 0) {
        return {false, "NtSetSystemInformation failed NTSTATUS=" + std::to_string(status)};
    }
    return {true, "Standby memory list purged"};
}

std::pair<bool, std::string> do_service_control(const cl::SafetyAllowlist& allowlist,
                                                const std::string& svc_name,
                                                const std::string& op) {
    if (!allowlist.is_service_allowed(svc_name)) {
        return {false, "Service not in safety allowlist: " + svc_name};
    }
    std::string op_low = cl::win::to_lower_ascii(op);
    if (op_low != "start" && op_low != "stop") {
        return {false, "Invalid service operation: " + op};
    }

    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return {false, "OpenSCManager failed err=" + std::to_string(GetLastError())};

    DWORD access = SERVICE_QUERY_STATUS | (op_low == "start" ? SERVICE_START : SERVICE_STOP);
    SC_HANDLE svc = OpenServiceW(scm, cl::win::utf8_to_wide(svc_name).c_str(), access);
    if (!svc) {
        DWORD err = GetLastError();
        CloseServiceHandle(scm);
        return {false, "OpenService failed err=" + std::to_string(err)};
    }

    SERVICE_STATUS status{};
    bool ok = false;
    std::string msg;
    if (QueryServiceStatus(svc, &status)) {
        if (op_low == "start") {
            if (status.dwCurrentState == SERVICE_RUNNING) {
                ok = true;
                msg = svc_name + " already running";
            } else if (StartServiceW(svc, 0, nullptr)) {
                ok = true;
                msg = "Started " + svc_name;
            } else {
                DWORD err = GetLastError();
                msg = "StartService failed err=" + std::to_string(err);
            }
        } else {
            if (status.dwCurrentState == SERVICE_STOPPED) {
                ok = true;
                msg = svc_name + " already stopped";
            } else if (ControlService(svc, SERVICE_CONTROL_STOP, &status)) {
                ok = true;
                msg = "Stopped " + svc_name;
            } else {
                DWORD err = GetLastError();
                msg = "ControlService(STOP) failed err=" + std::to_string(err);
            }
        }
    } else {
        msg = "QueryServiceStatus failed err=" + std::to_string(GetLastError());
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return {ok, msg};
}

int handle_from_task(const std::filesystem::path& root) {
    auto req_path = root / "data" / "elevated_req.json";
    auto res_path = root / "data" / "elevated_res.json";
    auto req_opt = cl::win::read_json_file(req_path);
    if (!req_opt) {
        return 2;
    }
    const auto& req = *req_opt;
    std::string nonce = req.value("nonce", "");
    int64_t ts_ms = req.value("timestamp_ms", int64_t{0});
    std::string cmd = req.value("cmd", "");
    int64_t age_ms = cl::win::now_epoch_ms() - ts_ms;

    // Delete request immediately so it cannot be replayed
    DeleteFileW(req_path.c_str());

    bool ok = false;
    std::string msg;
    if (nonce.empty() || age_ms < -5000 || age_ms > 10000) {
        msg = "Expired or invalid elevated request nonce/timestamp";
    } else {
        auto allowlist = cl::load_safety_allowlist(root);
        if (cmd == "purge-standby") {
            std::tie(ok, msg) = do_purge_standby();
        } else if (cmd == "service-control") {
            std::string name = req.value("service", "");
            std::string op = req.value("op", "");
            std::tie(ok, msg) = do_service_control(allowlist, name, op);
        } else if (cmd == "storage-deep-scan") {
            auto scan_out_path = root / "data" / "elevated_scan_out.json";
            std::tie(ok, msg) = do_storage_deep_scan(req, scan_out_path);
        } else if (cmd == "fps-etw-start") {
            unsigned long etw_err = 0;
            ok = cl::start_fps_etw_session_kernel(true, &etw_err);
            msg = ok ? "FPS ETW session started" : ("FPS ETW start failed err=" + std::to_string(etw_err));
        } else if (cmd == "fps-etw-stop") {
            ok = cl::stop_fps_etw_session_if_running();
            msg = ok ? "FPS ETW session stopped" : "FPS ETW stop failed";
        } else {
            msg = "Disallowed elevated command: " + cmd;
        }
    }

    nlohmann::json res = {
        {"nonce", nonce},
        {"timestamp_ms", cl::win::now_epoch_ms()},
        {"ok", ok},
        {"message", msg}
    };
    cl::win::write_json_file_atomic(res_path, res);
    return ok ? 0 : 1;
}

} // namespace

int cl::run_elevated_main(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc < 2) {
        if (argv) LocalFree(argv);
        return 1;
    }

    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        std::string a = cl::win::wide_to_utf8(argv[i]);
        if (args.empty() && cl::win::to_lower_ascii(a) == "--elevated") {
            continue;
        }
        args.push_back(std::move(a));
    }
    LocalFree(argv);
    if (args.empty()) {
        return 1;
    }

    auto root = cl::win::project_root();
    auto allowlist = cl::load_safety_allowlist(root);

    if (args[0] == "--from-task") {
        return handle_from_task(root);
    }
    if (args[0] == "--purge-standby") {
        auto [ok, msg] = do_purge_standby();
        (void)msg;
        return ok ? 0 : 1;
    }
    if (args[0] == "--service-control" && args.size() == 3) {
        auto [ok, msg] = do_service_control(allowlist, args[1], args[2]);
        (void)msg;
        return ok ? 0 : 1;
    }
    if (args[0] == "--storage-deep-scan") {
        std::filesystem::path req_p = (args.size() >= 2) ? std::filesystem::path(args[1]) : (root / "data" / "elevated_req.json");
        std::filesystem::path out_p = (args.size() >= 3) ? std::filesystem::path(args[2]) : (root / "data" / "elevated_scan_out.json");
        auto req_opt = cl::win::read_json_file(req_p);
        nlohmann::json req = req_opt ? *req_opt : nlohmann::json::object();
        auto [ok, msg] = do_storage_deep_scan(req, out_p);
        (void)msg;
        return ok ? 0 : 1;
    }
    return 1;
}
