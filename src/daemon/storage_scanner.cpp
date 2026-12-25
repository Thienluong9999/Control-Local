#include "daemon/storage_scanner.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <iomanip>
#include <mutex>
#include <queue>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#include "common/storage_match.hpp"
#include "common/win_utils.hpp"

namespace cl {

size_t StorageScanner::kMaxLargeFiles = 100;
size_t StorageScanner::kMaxFolders = 60;
size_t StorageScanner::kMaxDupGroups = 50;
size_t StorageScanner::kMaxSearchHits = 200;
size_t StorageScanner::kMaxSessionCacheBytes = 8 * 1024 * 1024;
int StorageScanner::kSessionCacheTtlSec = 30;

namespace {

constexpr uint64_t kPartialHashChunk = 16 * 1024; // 16 KB head + 16 KB tail = max 32 KB read
constexpr size_t kSha256BufSize = 256 * 1024;
constexpr uint64_t kTicksPerDay = 864000000000ULL;

uint64_t filetime_to_u64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

uint64_t now_filetime_u64() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    return filetime_to_u64(ft);
}

int age_days_from_ft(uint64_t mtime_u64, uint64_t now_u64) {
    if (mtime_u64 == 0 || mtime_u64 >= now_u64) return 0;
    return static_cast<int>((now_u64 - mtime_u64) / kTicksPerDay);
}

void fnv1a_update(uint64_t& h, const uint8_t* data, size_t len) {
    constexpr uint64_t kPrime = 1099511628211ULL;
    for (size_t i = 0; i < len; ++i) {
        h ^= data[i];
        h *= kPrime;
    }
}

std::wstring get_env_w(const wchar_t* name) {
    DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return {};
    std::wstring val(needed, L'\0');
    DWORD got = GetEnvironmentVariableW(name, val.data(), needed);
    if (got == 0) return {};
    val.resize(got);
    return val;
}

std::wstring normalize_root_w(std::wstring_view p) {
    std::wstring out(p);
    while (!out.empty() && (out.front() == L' ' || out.front() == L'"')) out.erase(out.begin());
    while (!out.empty() && (out.back() == L' ' || out.back() == L'"')) out.pop_back();
    std::replace(out.begin(), out.end(), L'/', L'\\');
    if (out.size() == 2 && out[1] == L':') out.push_back(L'\\');
    while (out.size() > 3 && out.back() == L'\\') out.pop_back();
    return out;
}

std::wstring join_path_w(std::wstring_view dir, std::wstring_view name) {
    std::wstring out;
    out.reserve(dir.size() + 1 + name.size());
    out.append(dir);
    if (!out.empty() && out.back() != L'\\') out.push_back(L'\\');
    out.append(name);
    return out;
}

std::string summarize_top_exts(const std::unordered_map<std::string, uint32_t>& ext_counts) {
    if (ext_counts.empty()) return {};
    std::vector<std::pair<std::string, uint32_t>> items(ext_counts.begin(), ext_counts.end());
    std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
        return a.second > b.second;
    });
    std::string out;
    size_t n = std::min<size_t>(3, items.size());
    for (size_t i = 0; i < n; ++i) {
        if (i > 0) out += ", ";
        out += items[i].first;
    }
    return out;
}

struct BackgroundThreadGuard {
    bool entered_bg = false;
    BackgroundThreadGuard() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        if (SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN)) {
            entered_bg = true;
        }
    }
    ~BackgroundThreadGuard() {
        if (entered_bg) {
            SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
        }
    }
};

struct RankedLargeFile {
    uint64_t size_bytes = 0;
    int age_days = 0;
    std::wstring path;
    bool operator>(const RankedLargeFile& o) const { return size_bytes > o.size_bytes; }
};

struct RankedSearchHit {
    int score = 0;
    uint64_t size_bytes = 0;
    int age_days = 0;
    std::wstring path;
    bool operator>(const RankedSearchHit& o) const {
        if (score != o.score) return score > o.score;
        return size_bytes > o.size_bytes;
    }
};

struct WorkQueue {
    std::mutex mtx;
    std::condition_variable cv;
    std::deque<std::wstring> dirs;
    size_t active_workers = 0;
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

    bool pop(std::wstring& out, std::atomic<bool>& cancel) {
        std::unique_lock<std::mutex> lk(mtx);
        while (!cancel.load(std::memory_order_relaxed)) {
            if (!dirs.empty()) {
                out = std::move(dirs.front());
                dirs.pop_front();
                ++active_workers;
                return true;
            }
            if (active_workers == 0 || done) {
                done = true;
                cv.notify_all();
                return false;
            }
            cv.wait_for(lk, std::chrono::milliseconds(50));
        }
        return false;
    }

    void finish_one() {
        std::lock_guard<std::mutex> lk(mtx);
        if (active_workers > 0) --active_workers;
        if (dirs.empty() && active_workers == 0) {
            done = true;
            cv.notify_all();
        }
    }

    void wake_all() {
        std::lock_guard<std::mutex> lk(mtx);
        done = true;
        cv.notify_all();
    }
};

struct JunkTarget {
    std::wstring path;
    std::string group_label;
    std::string category;
    std::string risk;
    bool stale_only = false;
    int stale_days = 30;
};

std::vector<JunkTarget> build_quick_junk_targets(int stale_days) {
    std::vector<JunkTarget> out;
    std::wstring local = get_env_w(L"LOCALAPPDATA");
    std::wstring roaming = get_env_w(L"APPDATA");
    std::wstring user = get_env_w(L"USERPROFILE");
    std::wstring temp = get_env_w(L"TEMP");
    std::wstring windir = get_env_w(L"WINDIR");
    if (windir.empty()) windir = L"C:\\Windows";

    auto add_if_exists = [&](const std::wstring& p, const char* label, const char* cat, const char* risk, bool stale = false) {
        if (p.empty()) return;
        DWORD attr = GetFileAttributesW(p.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) && !(attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
            out.push_back({normalize_root_w(p), label, cat, risk, stale, stale_days});
        }
    };

    if (!temp.empty()) add_if_exists(temp, "User Temp", "temp_cache", "safe");
    add_if_exists(windir + L"\\Temp", "Windows Temp", "temp_cache", "safe");
    add_if_exists(windir + L"\\SoftwareDistribution\\Download", "Windows Update Cache", "temp_cache", "review");

    if (!local.empty()) {
        add_if_exists(local + L"\\Temp", "LocalAppData Temp", "temp_cache", "safe");
        add_if_exists(local + L"\\CrashDumps", "Crash Dumps", "temp_cache", "safe");
        add_if_exists(local + L"\\pip\\cache", "pip Cache", "dev_cache", "safe");
        add_if_exists(local + L"\\npm-cache", "npm Cache", "dev_cache", "safe");
        add_if_exists(local + L"\\NuGet\\v3-cache", "NuGet Cache", "dev_cache", "safe");
        add_if_exists(local + L"\\Yarn\\Cache", "Yarn Cache", "dev_cache", "safe");
        add_if_exists(local + L"\\pnpm\\store", "pnpm Store", "dev_cache", "review");
        add_if_exists(local + L"\\Google\\Chrome\\User Data\\Default\\Cache", "Chrome Cache", "temp_cache", "safe");
        add_if_exists(local + L"\\Microsoft\\Edge\\User Data\\Default\\Cache", "Edge Cache", "temp_cache", "safe");
        add_if_exists(local + L"\\D3DSCache", "DirectX Shader Cache", "temp_cache", "review");
        add_if_exists(local + L"\\NVIDIA\\DXCache", "NVIDIA DX Cache", "temp_cache", "review");
    }
    if (!roaming.empty()) {
        add_if_exists(roaming + L"\\npm-cache", "npm Cache (Roaming)", "dev_cache", "safe");
    }
    if (!user.empty()) {
        add_if_exists(user + L"\\.cache", "User .cache", "dev_cache", "review");
        add_if_exists(user + L"\\.gradle\\caches", "Gradle Cache", "dev_cache", "review");
        add_if_exists(user + L"\\Downloads", "Old Downloads", "old_download", "review", true);
    }

    // Deduplicate canonical paths
    std::unordered_set<std::string> seen;
    std::vector<JunkTarget> uniq;
    for (auto& t : out) {
        std::string key = win::canonical_path(win::wide_to_utf8(t.path));
        if (seen.insert(key).second) uniq.push_back(std::move(t));
    }
    return uniq;
}

void measure_folder_parallel(const std::wstring& root_dir,
                             bool collect_stale_files,
                             int stale_days,
                             uint64_t now_ft,
                             std::atomic<bool>& cancel,
                             uint64_t& out_bytes,
                             uint32_t& out_files,
                             uint64_t& out_dirs,
                             int& out_max_age_days,
                             std::string& out_top_exts,
                             std::vector<StorageCandidate>& out_stale_items) {
    out_bytes = 0;
    out_files = 0;
    out_dirs = 0;
    out_max_age_days = 0;

    WorkQueue wq;
    wq.dirs.push_back(root_dir);

    std::atomic<uint64_t> bytes{0};
    std::atomic<uint64_t> files{0};
    std::atomic<uint64_t> dirs{0};
    std::atomic<int> max_age{0};
    std::mutex agg_mtx;
    std::unordered_map<std::string, uint32_t> ext_counts;

    auto worker_fn = [&]() {
        BackgroundThreadGuard bg;
        std::wstring cur_dir;
        std::vector<std::wstring> sub_batch;
        sub_batch.reserve(32);

        while (wq.pop(cur_dir, cancel)) {
            std::wstring pattern = join_path_w(cur_dir, L"*");
            WIN32_FIND_DATAW ffd{};
            HANDLE hFind = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &ffd,
                                            FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
            if (hFind != INVALID_HANDLE_VALUE) {
                uint64_t local_bytes = 0;
                uint64_t local_files = 0;
                uint64_t local_dirs = 0;
                int local_max_age = 0;
                do {
                    if (cancel.load(std::memory_order_relaxed)) break;
                    std::wstring_view name(ffd.cFileName);
                    if (name == L"." || name == L"..") continue;
                    if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

                    if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                        std::wstring child = join_path_w(cur_dir, name);
                        if (storage_match::should_prune_dir_w(child, name)) continue;
                        ++local_dirs;
                        sub_batch.push_back(std::move(child));
                        if (sub_batch.size() >= 32) wq.push_batch(sub_batch);
                    } else {
                        uint64_t sz = (static_cast<uint64_t>(ffd.nFileSizeHigh) << 32) | ffd.nFileSizeLow;
                        int age = age_days_from_ft(filetime_to_u64(ffd.ftLastWriteTime), now_ft);
                        local_bytes += sz;
                        ++local_files;
                        if (age > local_max_age) local_max_age = age;

                        if (collect_stale_files && age >= stale_days && sz >= (1024 * 1024)) {
                            std::wstring fpath = join_path_w(cur_dir, name);
                            StorageCandidate c;
                            c.id = win::generate_id("st");
                            c.path = win::wide_to_utf8(fpath);
                            c.group_label = "Old Download";
                            c.category = "old_download";
                            c.risk = "review";
                            c.size_bytes = sz;
                            c.file_count = 1;
                            c.age_days = age;
                            c.is_dir = false;
                            std::wstring_view ext = storage_match::extension_lower_w(name);
                            if (!ext.empty()) c.top_extensions = win::wide_to_utf8(ext);
                            std::lock_guard<std::mutex> lk(agg_mtx);
                            if (out_stale_items.size() < 40) {
                                out_stale_items.push_back(std::move(c));
                            }
                        } else if (!collect_stale_files && local_files <= 250) {
                            std::wstring_view ext = storage_match::extension_lower_w(name);
                            if (!ext.empty()) {
                                std::string ex = win::wide_to_utf8(ext);
                                std::lock_guard<std::mutex> lk(agg_mtx);
                                if (ext_counts.size() < 64 || ext_counts.count(ex)) {
                                    ext_counts[ex]++;
                                }
                            }
                        }
                    }
                } while (FindNextFileW(hFind, &ffd));
                FindClose(hFind);

                wq.push_batch(sub_batch);
                bytes.fetch_add(local_bytes, std::memory_order_relaxed);
                files.fetch_add(local_files, std::memory_order_relaxed);
                dirs.fetch_add(local_dirs, std::memory_order_relaxed);
                int prev = max_age.load(std::memory_order_relaxed);
                while (local_max_age > prev && !max_age.compare_exchange_weak(prev, local_max_age)) {}
            }
            wq.finish_one();
        }
    };

    const unsigned n_threads = 2; // Lightweight per-junk-folder parallelism
    std::vector<std::thread> threads;
    threads.reserve(n_threads);
    for (unsigned i = 0; i < n_threads; ++i) threads.emplace_back(worker_fn);
    for (auto& t : threads) t.join();

    out_bytes = bytes.load();
    out_files = static_cast<uint32_t>(std::min<uint64_t>(files.load(), UINT32_MAX));
    out_dirs = dirs.load();
    out_max_age_days = max_age.load();
    out_top_exts = summarize_top_exts(ext_counts);
}

void push_top_large(std::priority_queue<RankedLargeFile, std::vector<RankedLargeFile>, std::greater<RankedLargeFile>>& pq,
                    size_t cap,
                    uint64_t sz,
                    int age,
                    std::wstring path) {
    if (pq.size() < cap) {
        pq.push({sz, age, std::move(path)});
    } else if (sz > pq.top().size_bytes) {
        pq.pop();
        pq.push({sz, age, std::move(path)});
    }
}

void push_top_search(std::priority_queue<RankedSearchHit, std::vector<RankedSearchHit>, std::greater<RankedSearchHit>>& pq,
                     size_t cap,
                     int score,
                     uint64_t sz,
                     int age,
                     std::wstring path) {
    RankedSearchHit hit{score, sz, age, std::move(path)};
    if (pq.size() < cap) {
        pq.push(std::move(hit));
    } else if (hit > pq.top()) {
        pq.pop();
        pq.push(std::move(hit));
    }
}

std::vector<std::wstring> default_scan_roots() {
    std::vector<std::wstring> roots;
    std::wstring user = get_env_w(L"USERPROFILE");
    if (!user.empty()) roots.push_back(normalize_root_w(user));
    DWORD mask = GetLogicalDrives();
    for (wchar_t ch = L'D'; ch <= L'Z'; ++ch) {
        if (mask & (1u << (ch - L'A'))) {
            std::wstring drv;
            drv.push_back(ch);
            drv.append(L":\\");
            UINT dt = GetDriveTypeW(drv.c_str());
            if (dt == DRIVE_FIXED) roots.push_back(drv);
        }
    }
    if (roots.empty()) roots.push_back(L"C:\\");
    return roots;
}

} // namespace

bool fnv1a_partial_hash_file(const std::wstring& path, uint64_t file_size, uint64_t& out_hash) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    uint64_t hash = 14695981039346656037ULL;
    uint8_t buf[kPartialHashChunk];
    DWORD got = 0;

    // Mix file size into hash first
    fnv1a_update(hash, reinterpret_cast<const uint8_t*>(&file_size), sizeof(file_size));

    DWORD to_read_head = static_cast<DWORD>(std::min<uint64_t>(file_size, kPartialHashChunk));
    if (to_read_head > 0) {
        if (!ReadFile(h, buf, to_read_head, &got, nullptr) || got == 0) {
            CloseHandle(h);
            return false;
        }
        fnv1a_update(hash, buf, got);
    }

    if (file_size > kPartialHashChunk) {
        uint64_t tail_off = file_size > (2 * kPartialHashChunk)
                                ? (file_size - kPartialHashChunk)
                                : kPartialHashChunk;
        LARGE_INTEGER li{};
        li.QuadPart = static_cast<LONGLONG>(tail_off);
        if (SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) {
            DWORD to_read_tail = static_cast<DWORD>(file_size - tail_off);
            if (ReadFile(h, buf, to_read_tail, &got, nullptr) && got > 0) {
                fnv1a_update(hash, buf, got);
            } else {
                CloseHandle(h);
                return false;
            }
        }
    }

    CloseHandle(h);
    out_hash = hash;
    return true;
}

bool sha256_file_cng(const std::wstring& path, std::string& out_hex, std::vector<uint8_t>& reusable_buf) {
    if (reusable_buf.size() < kSha256BufSize) reusable_buf.resize(kSha256BufSize);

    HANDLE hFile = CreateFileW(path.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    bool ok = false;

    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0) {
        DWORD obj_len = 0, cb_data = 0;
        if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len), sizeof(obj_len), &cb_data, 0) >= 0) {
            std::vector<uint8_t> hash_obj(obj_len);
            if (BCryptCreateHash(hAlg, &hHash, hash_obj.data(), obj_len, nullptr, 0, 0) >= 0) {
                bool read_ok = true;
                DWORD got = 0;
                while (true) {
                    if (!ReadFile(hFile, reusable_buf.data(), static_cast<DWORD>(reusable_buf.size()), &got, nullptr)) {
                        read_ok = false;
                        break;
                    }
                    if (got == 0) break;
                    if (BCryptHashData(hHash, reusable_buf.data(), got, 0) < 0) {
                        read_ok = false;
                        break;
                    }
                }
                uint8_t digest[32]{};
                if (read_ok && BCryptFinishHash(hHash, digest, sizeof(digest), 0) >= 0) {
                    static constexpr char kHex[] = "0123456789abcdef";
                    out_hex.resize(64);
                    for (size_t i = 0; i < 32; ++i) {
                        out_hex[i * 2] = kHex[(digest[i] >> 4) & 0xF];
                        out_hex[i * 2 + 1] = kHex[digest[i] & 0xF];
                    }
                    ok = true;
                }
            }
        }
    }

    if (hHash) BCryptDestroyHash(hHash);
    if (hAlg) BCryptCloseAlgorithmProvider(hAlg, 0);
    CloseHandle(hFile);
    return ok;
}

StorageScanner::StorageScanner() = default;

StorageScanner::~StorageScanner() {
    cancel();
    wait_idle();
    purge_session_cache();
}

void StorageScanner::set_elevated_callback(ElevatedStorageFn fn) {
    elevated_fn_ = std::move(fn);
}

void StorageScanner::join_worker_if_finished() {
    std::lock_guard<std::mutex> lk(worker_mtx_);
    if (!running_flag_.load() && worker_.joinable()) {
        worker_.join();
    }
}

void StorageScanner::wait_idle() {
    std::thread to_join;
    {
        std::lock_guard<std::mutex> lk(worker_mtx_);
        if (worker_.joinable()) to_join = std::move(worker_);
    }
    if (to_join.joinable()) to_join.join();
}

bool StorageScanner::is_running() const {
    return running_flag_.load();
}

StorageScanStatus StorageScanner::get_status() const {
    std::lock_guard<std::mutex> lk(status_mtx_);
    StorageScanStatus copy = status_;
    copy.ai_busy = ai_busy_flag_.load();
    return copy;
}

void StorageScanner::set_ai_busy(bool busy) {
    ai_busy_flag_.store(busy);
    std::lock_guard<std::mutex> lk(status_mtx_);
    status_.ai_busy = busy;
}

void StorageScanner::set_status_message(const std::string& msg) {
    std::lock_guard<std::mutex> lk(status_mtx_);
    status_.status_message = msg;
}

void StorageScanner::apply_ai_advice(const std::vector<StorageAiAdvice>& advice) {
    std::lock_guard<std::mutex> lk(status_mtx_);
    for (const auto& a : advice) {
        for (auto& c : status_.candidates) {
            if (c.id == a.id) {
                if (a.risk == "safe" || a.risk == "review" || a.risk == "keep") {
                    c.risk = a.risk;
                }
                c.ai_reason = a.reason_short;
                c.ai_confidence = std::clamp(a.confidence, 0.0, 1.0);
                break;
            }
        }
    }
}

void StorageScanner::cancel() {
    cancel_flag_.store(true);
    purge_session_cache();
}

void StorageScanner::purge_session_cache() {
    bool cleared = false;
    {
        std::lock_guard<std::mutex> lk(cache_mtx_);
        if (!cache_entries_.empty() || !cache_parents_.empty()) {
            cleared = true;
        }
        cache_root_.clear();
        cache_created_ms_ = 0;
        cache_last_used_ms_ = 0;
        cache_bytes_ = 0;
        std::vector<std::wstring>().swap(cache_parents_);
        std::vector<CachedSearchEntry>().swap(cache_entries_);
    }
    if (cleared) {
        EmptyWorkingSet(GetCurrentProcess());
    }
}

void StorageScanner::maybe_purge_idle_cache(int max_idle_sec) {
    int64_t now = win::now_epoch_ms();
    bool should_purge = false;
    {
        std::lock_guard<std::mutex> lk(cache_mtx_);
        if (!cache_entries_.empty()) {
            int64_t ttl_ms = static_cast<int64_t>(kSessionCacheTtlSec) * 1000LL;
            int64_t idle_ms = static_cast<int64_t>(std::max(5, max_idle_sec)) * 1000LL;
            if ((now - cache_created_ms_) > ttl_ms || (now - cache_last_used_ms_) > idle_ms) {
                should_purge = true;
            }
        }
    }
    if (should_purge) {
        purge_session_cache();
    }
}

void StorageScanner::finish_and_trim(bool cancelled, const std::string& msg, uint64_t elapsed_ms) {
    {
        std::lock_guard<std::mutex> lk(status_mtx_);
        status_.running = false;
        status_.cancelled = cancelled;
        status_.elapsed_ms = elapsed_ms;
        status_.status_message = msg;
    }
    running_flag_.store(false);
    EmptyWorkingSet(GetCurrentProcess());
}

void StorageScanner::find_exact_duplicates(const std::vector<std::wstring>& roots,
                                           uint64_t min_dup_bytes,
                                           std::atomic<bool>& cancel_flag,
                                           std::vector<DuplicateGroup>& out_groups,
                                           uint64_t& out_files,
                                           uint64_t& out_dirs) {
    out_groups.clear();
    out_files = 0;
    out_dirs = 0;

    // Stage 1: Group by exact uint64_t file size (>= min_dup_bytes), 0 file reads
    WorkQueue wq;
    for (const auto& r : roots) {
        wq.dirs.push_back(normalize_root_w(r));
    }

    std::atomic<uint64_t> files_cnt{0};
    std::atomic<uint64_t> dirs_cnt{0};
    std::mutex map_mtx;
    std::unordered_map<uint64_t, std::vector<std::wstring>> by_size;
    constexpr size_t kMaxSizeCandidates = 25000;
    size_t stored_paths = 0;

    auto walk_fn = [&]() {
        BackgroundThreadGuard bg;
        std::wstring cur_dir;
        std::vector<std::wstring> sub_batch;
        sub_batch.reserve(32);

        while (wq.pop(cur_dir, cancel_flag)) {
            std::wstring pattern = join_path_w(cur_dir, L"*");
            WIN32_FIND_DATAW ffd{};
            HANDLE hFind = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &ffd,
                                            FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
            if (hFind != INVALID_HANDLE_VALUE) {
                uint64_t lf = 0, ld = 0;
                do {
                    if (cancel_flag.load(std::memory_order_relaxed)) break;
                    std::wstring_view name(ffd.cFileName);
                    if (name == L"." || name == L"..") continue;
                    if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

                    if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                        std::wstring child = join_path_w(cur_dir, name);
                        if (storage_match::should_prune_dir_w(child, name)) continue;
                        ++ld;
                        sub_batch.push_back(std::move(child));
                        if (sub_batch.size() >= 32) wq.push_batch(sub_batch);
                    } else {
                        ++lf;
                        uint64_t sz = (static_cast<uint64_t>(ffd.nFileSizeHigh) << 32) | ffd.nFileSizeLow;
                        if (sz >= min_dup_bytes) {
                            std::wstring full = join_path_w(cur_dir, name);
                            std::lock_guard<std::mutex> lk(map_mtx);
                            if (stored_paths < kMaxSizeCandidates) {
                                by_size[sz].push_back(std::move(full));
                                ++stored_paths;
                            }
                        }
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
    for (unsigned i = 0; i < n_threads; ++i) threads.emplace_back(walk_fn);
    for (auto& t : threads) t.join();

    out_files = files_cnt.load();
    out_dirs = dirs_cnt.load();
    if (cancel_flag.load()) return;

    // Collect size buckets with >= 2 files, sorted largest first so Top-50 maximizes reclaimed bytes
    std::vector<std::pair<uint64_t, std::vector<std::wstring>>> dup_sizes;
    for (auto& [sz, paths] : by_size) {
        if (paths.size() >= 2) {
            dup_sizes.push_back({sz, std::move(paths)});
        }
    }
    by_size.clear();

    std::sort(dup_sizes.begin(), dup_sizes.end(), [](const auto& a, const auto& b) {
        return (a.first * (a.second.size() - 1)) > (b.first * (b.second.size() - 1));
    });

    // Stage 2: 64-bit FNV-1a partial hash (16 KB head + 16 KB tail = max 32 KB read)
    // Stage 3: Full streaming SHA-256 via Windows CNG (bcrypt.dll), single reusable 256 KB buffer
    std::vector<uint8_t> sha_buf(kSha256BufSize);
    for (auto& [sz, paths] : dup_sizes) {
        if (cancel_flag.load() || out_groups.size() >= kMaxDupGroups) break;

        std::unordered_map<uint64_t, std::vector<std::wstring>> by_partial;
        for (auto& p : paths) {
            if (cancel_flag.load()) break;
            uint64_t ph = 0;
            if (fnv1a_partial_hash_file(p, sz, ph)) {
                by_partial[ph].push_back(std::move(p));
            }
        }

        for (auto& [ph, p_paths] : by_partial) {
            if (cancel_flag.load() || out_groups.size() >= kMaxDupGroups) break;
            if (p_paths.size() < 2) continue;

            std::unordered_map<std::string, std::vector<std::wstring>> by_sha;
            for (auto& p : p_paths) {
                if (cancel_flag.load()) break;
                std::string hex;
                if (sha256_file_cng(p, hex, sha_buf)) {
                    by_sha[hex].push_back(std::move(p));
                }
            }

            for (auto& [hex, exact_paths] : by_sha) {
                if (exact_paths.size() < 2) continue;
                DuplicateGroup g;
                g.sha256_short = hex.substr(0, 12);
                g.file_size_bytes = sz;
                for (const auto& ep : exact_paths) {
                    g.paths.push_back(win::wide_to_utf8(ep));
                }
                out_groups.push_back(std::move(g));
                if (out_groups.size() >= kMaxDupGroups) break;
            }
        }
    }

    std::sort(out_groups.begin(), out_groups.end(), [](const DuplicateGroup& a, const DuplicateGroup& b) {
        uint64_t ra = a.file_size_bytes * (a.paths.size() > 1 ? (a.paths.size() - 1) : 0);
        uint64_t rb = b.file_size_bytes * (b.paths.size() > 1 ? (b.paths.size() - 1) : 0);
        return ra > rb;
    });
}

bool StorageScanner::start_scan(const StorageScanRequest& req) {
    join_worker_if_finished();
    bool expected = false;
    if (!running_flag_.compare_exchange_strong(expected, true)) {
        return false;
    }
    cancel_flag_.store(false);
    {
        std::lock_guard<std::mutex> lk(status_mtx_);
        status_ = StorageScanStatus{};
        status_.running = true;
        status_.ai_busy = ai_busy_flag_.load();
        status_.mode = req.mode;
        status_.status_message = "Scanning (" + req.mode + ")...";
    }
    std::lock_guard<std::mutex> lk(worker_mtx_);
    worker_ = std::thread([this, req]() { run_scan_worker(req); });
    return true;
}

bool StorageScanner::start_search(const StorageSearchRequest& req) {
    join_worker_if_finished();
    bool expected = false;
    if (!running_flag_.compare_exchange_strong(expected, true)) {
        return false;
    }
    cancel_flag_.store(false);
    {
        std::lock_guard<std::mutex> lk(status_mtx_);
        status_ = StorageScanStatus{};
        status_.running = true;
        status_.ai_busy = ai_busy_flag_.load();
        status_.mode = "search";
        status_.status_message = "Searching...";
    }
    std::lock_guard<std::mutex> lk(worker_mtx_);
    worker_ = std::thread([this, req]() { run_search_worker(req); });
    return true;
}

void StorageScanner::run_scan_worker(StorageScanRequest req) {
    BackgroundThreadGuard bg;
    auto t0 = std::chrono::steady_clock::now();
    uint64_t now_ft = now_filetime_u64();

    if (req.mode == "admin_deep_scan") {
        if (!elevated_fn_) {
            finish_and_trim(false, "Admin Deep Scan callback not configured", 0);
            return;
        }
        nlohmann::json extra = {
            {"submode", "deep_scan"},
            {"drive", req.drive.empty() ? "C:" : req.drive},
            {"root_path", req.root_path},
            {"min_size_mb", req.min_size_mb},
            {"stale_days", req.stale_days}
        };
        auto eres = elevated_fn_(extra);
        uint64_t total_reclaim = 0;
        for (const auto& c : eres.candidates) total_reclaim += c.size_bytes;
        {
            std::lock_guard<std::mutex> lk(status_mtx_);
            status_.used_admin_mft = eres.used_admin_mft;
            status_.files_scanned = eres.files_scanned;
            status_.dirs_scanned = eres.dirs_scanned;
            status_.total_reclaimable_bytes = total_reclaim;
            status_.candidates = std::move(eres.candidates);
            status_.duplicates = std::move(eres.duplicates);
        }
        auto ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count());
        finish_and_trim(false, eres.message, eres.elapsed_ms > 0 ? eres.elapsed_ms : ms);
        return;
    }

    if (req.mode == "quick_junk") {
        auto targets = build_quick_junk_targets(std::max(1, req.stale_days));
        uint64_t total_files = 0, total_dirs = 0, total_reclaim = 0;
        std::vector<StorageCandidate> cands;

        for (const auto& t : targets) {
            if (cancel_flag_.load()) break;
            uint64_t bytes = 0, dirs = 0;
            uint32_t files = 0;
            int max_age = 0;
            std::string top_exts;
            std::vector<StorageCandidate> stale_items;
            measure_folder_parallel(t.path, t.stale_only, t.stale_days, now_ft, cancel_flag_,
                                    bytes, files, dirs, max_age, top_exts, stale_items);
            total_files += files;
            total_dirs += dirs;

            if (t.stale_only) {
                for (auto& si : stale_items) {
                    total_reclaim += si.size_bytes;
                    cands.push_back(std::move(si));
                }
            } else if (bytes >= 1024 * 1024) { // Show folders >= 1 MB
                StorageCandidate c;
                c.id = win::generate_id("jk");
                c.path = win::wide_to_utf8(t.path);
                c.group_label = t.group_label;
                c.category = t.category;
                c.risk = t.risk;
                c.size_bytes = bytes;
                c.file_count = files;
                c.age_days = max_age;
                c.is_dir = true;
                c.top_extensions = top_exts;
                total_reclaim += bytes;
                cands.push_back(std::move(c));
            }
        }

        std::sort(cands.begin(), cands.end(), [](const StorageCandidate& a, const StorageCandidate& b) {
            return a.size_bytes > b.size_bytes;
        });
        if (cands.size() > kMaxFolders) cands.resize(kMaxFolders);

        {
            std::lock_guard<std::mutex> lk(status_mtx_);
            status_.files_scanned = total_files;
            status_.dirs_scanned = total_dirs;
            status_.total_reclaimable_bytes = total_reclaim;
            status_.candidates = std::move(cands);
        }
        auto ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count());
        finish_and_trim(cancel_flag_.load(),
                        cancel_flag_.load() ? "Scan cancelled" : "Quick junk scan complete", ms);
        return;
    }

    if (req.mode == "duplicates") {
        std::vector<std::wstring> roots;
        if (!req.root_path.empty()) roots.push_back(normalize_root_w(win::utf8_to_wide(req.root_path)));
        else roots = default_scan_roots();

        uint64_t min_dup_bytes = static_cast<uint64_t>(std::max(0.01, req.min_dup_mb) * 1024.0 * 1024.0);
        std::vector<DuplicateGroup> groups;
        uint64_t files = 0, dirs = 0;
        find_exact_duplicates(roots, min_dup_bytes, cancel_flag_, groups, files, dirs);

        uint64_t total_reclaim = 0;
        std::vector<StorageCandidate> cands;
        for (const auto& g : groups) {
            if (g.paths.size() < 2) continue;
            total_reclaim += g.file_size_bytes * (g.paths.size() - 1);
            // Add duplicates (skip first copy as default keeper recommendation)
            for (size_t i = 0; i < g.paths.size() && cands.size() < kMaxSearchHits; ++i) {
                StorageCandidate c;
                c.id = win::generate_id("dp");
                c.path = g.paths[i];
                c.group_label = "Duplicate #" + g.sha256_short;
                c.category = "duplicate";
                c.risk = (i == 0) ? "keep" : "review";
                c.size_bytes = g.file_size_bytes;
                c.file_count = 1;
                c.is_dir = false;
                c.top_extensions = win::wide_to_utf8(storage_match::extension_lower_w(
                    storage_match::basename_w(win::utf8_to_wide(g.paths[i]))));
                cands.push_back(std::move(c));
            }
        }

        size_t dup_count = groups.size();
        {
            std::lock_guard<std::mutex> lk(status_mtx_);
            status_.files_scanned = files;
            status_.dirs_scanned = dirs;
            status_.total_reclaimable_bytes = total_reclaim;
            status_.duplicates = std::move(groups);
            status_.candidates = std::move(cands);
        }
        auto ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count());
        finish_and_trim(cancel_flag_.load(),
                        cancel_flag_.load() ? "Duplicate scan cancelled" :
                        ("Found " + std::to_string(dup_count) + " exact SHA-256 duplicate group(s)"),
                        ms);
        return;
    }

    // large_files or custom_folder
    std::vector<std::wstring> roots;
    if (!req.root_path.empty()) roots.push_back(normalize_root_w(win::utf8_to_wide(req.root_path)));
    else roots = default_scan_roots();

    uint64_t min_bytes = static_cast<uint64_t>(std::max(0.0, req.min_size_mb) * 1024.0 * 1024.0);
    if (req.mode == "custom_folder" && min_bytes > 10 * 1024 * 1024) {
        min_bytes = 1024 * 1024; // Custom folder shows files >= 1 MB by default
    }

    WorkQueue wq;
    for (const auto& r : roots) wq.dirs.push_back(r);

    std::atomic<uint64_t> files_cnt{0};
    std::atomic<uint64_t> dirs_cnt{0};
    std::mutex pq_mtx;
    std::priority_queue<RankedLargeFile, std::vector<RankedLargeFile>, std::greater<RankedLargeFile>> top_files;

    auto walk_fn = [&]() {
        BackgroundThreadGuard wbg;
        std::wstring cur_dir;
        std::vector<std::wstring> sub_batch;
        sub_batch.reserve(32);

        while (wq.pop(cur_dir, cancel_flag_)) {
            std::wstring pattern = join_path_w(cur_dir, L"*");
            WIN32_FIND_DATAW ffd{};
            HANDLE hFind = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &ffd,
                                            FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
            if (hFind != INVALID_HANDLE_VALUE) {
                uint64_t lf = 0, ld = 0;
                do {
                    if (cancel_flag_.load(std::memory_order_relaxed)) break;
                    std::wstring_view name(ffd.cFileName);
                    if (name == L"." || name == L"..") continue;
                    if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

                    if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                        std::wstring child = join_path_w(cur_dir, name);
                        if (storage_match::should_prune_dir_w(child, name)) continue;
                        ++ld;
                        sub_batch.push_back(std::move(child));
                        if (sub_batch.size() >= 32) wq.push_batch(sub_batch);
                    } else {
                        ++lf;
                        uint64_t sz = (static_cast<uint64_t>(ffd.nFileSizeHigh) << 32) | ffd.nFileSizeLow;
                        if (sz >= min_bytes) {
                            int age = age_days_from_ft(filetime_to_u64(ffd.ftLastWriteTime), now_ft);
                            std::wstring full = join_path_w(cur_dir, name);
                            std::lock_guard<std::mutex> lk(pq_mtx);
                            push_top_large(top_files, kMaxLargeFiles, sz, age, std::move(full));
                        }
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
    for (unsigned i = 0; i < n_threads; ++i) threads.emplace_back(walk_fn);
    for (auto& t : threads) t.join();

    std::vector<RankedLargeFile> ranked;
    ranked.reserve(top_files.size());
    while (!top_files.empty()) {
        ranked.push_back(std::move(top_files.top()));
        top_files.pop();
    }
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.size_bytes > b.size_bytes; });

    uint64_t total_reclaim = 0;
    std::vector<StorageCandidate> cands;
    cands.reserve(ranked.size());
    for (const auto& rf : ranked) {
        StorageCandidate c;
        c.id = win::generate_id("lf");
        c.path = win::wide_to_utf8(rf.path);
        c.group_label = (req.mode == "custom_folder") ? "Custom Folder" : "Large File";
        c.category = "large_file";
        c.risk = "review";
        c.size_bytes = rf.size_bytes;
        c.file_count = 1;
        c.age_days = rf.age_days;
        c.is_dir = false;
        c.top_extensions = win::wide_to_utf8(storage_match::extension_lower_w(storage_match::basename_w(rf.path)));
        total_reclaim += rf.size_bytes;
        cands.push_back(std::move(c));
    }

    size_t cand_count = cands.size();
    {
        std::lock_guard<std::mutex> lk(status_mtx_);
        status_.files_scanned = files_cnt.load();
        status_.dirs_scanned = dirs_cnt.load();
        status_.total_reclaimable_bytes = total_reclaim;
        status_.candidates = std::move(cands);
    }
    auto ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count());
    finish_and_trim(cancel_flag_.load(),
                    cancel_flag_.load() ? "Scan cancelled" :
                    ("Found " + std::to_string(cand_count) + " large file(s)"),
                    ms);
}

void StorageScanner::run_search_worker(StorageSearchRequest req) {
    BackgroundThreadGuard bg;
    auto t0 = std::chrono::steady_clock::now();
    uint64_t now_ft = now_filetime_u64();

    if (req.use_admin_mft && elevated_fn_) {
        std::string drv = "C:";
        if (req.root_path.size() >= 2 && req.root_path[1] == ':') {
            drv = req.root_path.substr(0, 2);
        }
        nlohmann::json extra = {
            {"submode", "search"},
            {"drive", drv},
            {"root_path", req.root_path},
            {"query", req.query},
            {"ext_filter", req.ext_filter},
            {"min_size_mb", req.min_size_mb},
            {"min_age_days", req.min_age_days},
            {"max_results", std::clamp(req.max_results, 1, static_cast<int>(kMaxSearchHits))}
        };
        auto eres = elevated_fn_(extra);
        uint64_t total_sz = 0;
        for (const auto& c : eres.candidates) total_sz += c.size_bytes;
        {
            std::lock_guard<std::mutex> lk(status_mtx_);
            status_.used_admin_mft = eres.used_admin_mft;
            status_.files_scanned = eres.files_scanned;
            status_.dirs_scanned = eres.dirs_scanned;
            status_.total_reclaimable_bytes = total_sz;
            status_.candidates = std::move(eres.candidates);
        }
        auto ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count());
        finish_and_trim(false, eres.message, eres.elapsed_ms > 0 ? eres.elapsed_ms : ms);
        return;
    }

    auto parsed = storage_match::parse_search_query(req);
    size_t max_hits = static_cast<size_t>(std::clamp(req.max_results, 1, static_cast<int>(kMaxSearchHits)));
    std::wstring root_w = req.root_path.empty() ? L"" : normalize_root_w(win::utf8_to_wide(req.root_path));

    // Check ephemeral RAM-only session cache (<= 8 MB, <= 30s TTL)
    bool used_cache = false;
    std::priority_queue<RankedSearchHit, std::vector<RankedSearchHit>, std::greater<RankedSearchHit>> top_hits;
    uint64_t files_cnt = 0, dirs_cnt = 0;
    {
        int64_t now_ms = win::now_epoch_ms();
        std::lock_guard<std::mutex> lk(cache_mtx_);
        int64_t ttl_ms = static_cast<int64_t>(kSessionCacheTtlSec) * 1000LL;
        if (!root_w.empty() && !cache_entries_.empty() &&
            storage_match::eq_ci_w(cache_root_, root_w) &&
            (now_ms - cache_created_ms_) <= ttl_ms) {
            cache_last_used_ms_ = now_ms;
            used_cache = true;
            dirs_cnt = cache_parents_.size();
            for (const auto& e : cache_entries_) {
                if (cancel_flag_.load(std::memory_order_relaxed)) break;
                ++files_cnt;
                if (e.size_bytes < parsed.min_size_bytes || e.size_bytes > parsed.max_size_bytes) continue;
                int age = age_days_from_ft(e.mtime_100ns, now_ft);
                if (age < parsed.min_age_days || age > parsed.max_age_days) continue;
                const std::wstring& parent = cache_parents_[e.parent_idx];
                std::wstring full = join_path_w(parent, e.name);
                int sc = storage_match::score_search_name(parsed, full, e.name, e.name_mask);
                if (sc > 0) {
                    push_top_search(top_hits, max_hits, sc, e.size_bytes, age, std::move(full));
                }
            }
        }
    }

    if (!used_cache) {
        std::vector<std::wstring> roots;
        if (!root_w.empty()) roots.push_back(root_w);
        else roots = default_scan_roots();

        std::atomic<bool> can_build_cache{!root_w.empty()};
        std::vector<std::wstring> new_parents;
        std::vector<CachedSearchEntry> new_entries;
        size_t new_cache_bytes = 0;

        WorkQueue wq;
        for (const auto& r : roots) wq.dirs.push_back(r);

        std::atomic<uint64_t> f_cnt{0};
        std::atomic<uint64_t> d_cnt{0};
        std::mutex pq_mtx;
        std::mutex build_mtx;

        auto walk_fn = [&]() {
            BackgroundThreadGuard wbg;
            std::wstring cur_dir;
            std::vector<std::wstring> sub_batch;
            sub_batch.reserve(32);

            while (wq.pop(cur_dir, cancel_flag_)) {
                std::wstring pattern = join_path_w(cur_dir, L"*");
                WIN32_FIND_DATAW ffd{};
                HANDLE hFind = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &ffd,
                                                FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
                if (hFind != INVALID_HANDLE_VALUE) {
                    uint64_t lf = 0, ld = 0;
                    uint32_t parent_idx = UINT32_MAX;
                    bool cache_this_dir = false;
                    if (can_build_cache.load(std::memory_order_relaxed)) {
                        std::lock_guard<std::mutex> blk(build_mtx);
                        if (new_cache_bytes < kMaxSessionCacheBytes) {
                            size_t add_b = cur_dir.size() * sizeof(wchar_t) + sizeof(std::wstring);
                            if (new_cache_bytes + add_b <= kMaxSessionCacheBytes) {
                                parent_idx = static_cast<uint32_t>(new_parents.size());
                                new_parents.push_back(cur_dir);
                                new_cache_bytes += add_b;
                                cache_this_dir = true;
                            } else {
                                can_build_cache.store(false, std::memory_order_relaxed);
                            }
                        } else {
                            can_build_cache.store(false, std::memory_order_relaxed);
                        }
                    }

                    do {
                        if (cancel_flag_.load(std::memory_order_relaxed)) break;
                        std::wstring_view name(ffd.cFileName);
                        if (name == L"." || name == L"..") continue;
                        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

                        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                            std::wstring child = join_path_w(cur_dir, name);
                            if (storage_match::should_prune_dir_w(child, name)) continue;
                            ++ld;
                            sub_batch.push_back(std::move(child));
                            if (sub_batch.size() >= 32) wq.push_batch(sub_batch);
                        } else {
                            ++lf;
                            uint64_t sz = (static_cast<uint64_t>(ffd.nFileSizeHigh) << 32) | ffd.nFileSizeLow;
                            uint64_t mt = filetime_to_u64(ffd.ftLastWriteTime);

                            if (cache_this_dir && can_build_cache.load(std::memory_order_relaxed)) {
                                size_t add_b = name.size() * sizeof(wchar_t) + sizeof(CachedSearchEntry);
                                std::lock_guard<std::mutex> blk(build_mtx);
                                if (new_cache_bytes + add_b <= kMaxSessionCacheBytes) {
                                    CachedSearchEntry ce;
                                    ce.parent_idx = parent_idx;
                                    ce.name.assign(name);
                                    ce.size_bytes = sz;
                                    ce.mtime_100ns = mt;
                                    ce.name_mask = storage_match::compute_ascii_mask(name);
                                    new_entries.push_back(std::move(ce));
                                    new_cache_bytes += add_b;
                                } else {
                                    can_build_cache.store(false, std::memory_order_relaxed);
                                }
                            }

                            if (sz < parsed.min_size_bytes || sz > parsed.max_size_bytes) continue;
                            int age = age_days_from_ft(mt, now_ft);
                            if (age < parsed.min_age_days || age > parsed.max_age_days) continue;

                            std::wstring full = join_path_w(cur_dir, name);
                            int sc = storage_match::score_search_name(parsed, full, name, 0);
                            if (sc > 0) {
                                std::lock_guard<std::mutex> lk(pq_mtx);
                                push_top_search(top_hits, max_hits, sc, sz, age, std::move(full));
                            }
                        }
                    } while (FindNextFileW(hFind, &ffd));
                    FindClose(hFind);
                    wq.push_batch(sub_batch);
                    f_cnt.fetch_add(lf, std::memory_order_relaxed);
                    d_cnt.fetch_add(ld, std::memory_order_relaxed);
                }
                wq.finish_one();
            }
        };

        const unsigned n_threads = std::min<unsigned>(4, std::max<unsigned>(1, std::thread::hardware_concurrency() / 2));
        std::vector<std::thread> threads;
        for (unsigned i = 0; i < n_threads; ++i) threads.emplace_back(walk_fn);
        for (auto& t : threads) t.join();

        files_cnt = f_cnt.load();
        dirs_cnt = d_cnt.load();

        // Store ephemeral session cache ONLY if it fit strictly within <= 8 MB and wasn't cancelled
        if (!cancel_flag_.load() && can_build_cache.load() && !new_entries.empty() && new_cache_bytes <= kMaxSessionCacheBytes) {
            int64_t now_ms = win::now_epoch_ms();
            std::lock_guard<std::mutex> lk(cache_mtx_);
            cache_root_ = root_w;
            cache_created_ms_ = now_ms;
            cache_last_used_ms_ = now_ms;
            cache_bytes_ = new_cache_bytes;
            cache_parents_ = std::move(new_parents);
            cache_entries_ = std::move(new_entries);
        } else {
            // Hard cap exceeded or cancelled: release immediately
            std::vector<std::wstring>().swap(new_parents);
            std::vector<CachedSearchEntry>().swap(new_entries);
        }
    }

    std::vector<RankedSearchHit> ranked;
    ranked.reserve(top_hits.size());
    while (!top_hits.empty()) {
        ranked.push_back(std::move(top_hits.top()));
        top_hits.pop();
    }
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.size_bytes > b.size_bytes;
    });

    uint64_t total_sz = 0;
    std::vector<StorageCandidate> cands;
    cands.reserve(ranked.size());
    for (const auto& rh : ranked) {
        StorageCandidate c;
        c.id = win::generate_id("sh");
        c.path = win::wide_to_utf8(rh.path);
        c.group_label = "Score " + std::to_string(rh.score) + (used_cache ? " (cache)" : "");
        c.category = "search_hit";
        c.risk = "review";
        c.size_bytes = rh.size_bytes;
        c.file_count = 1;
        c.age_days = rh.age_days;
        c.is_dir = false;
        c.top_extensions = win::wide_to_utf8(storage_match::extension_lower_w(storage_match::basename_w(rh.path)));
        total_sz += rh.size_bytes;
        cands.push_back(std::move(c));
    }

    size_t hit_count = cands.size();
    {
        std::lock_guard<std::mutex> lk(status_mtx_);
        status_.files_scanned = files_cnt;
        status_.dirs_scanned = dirs_cnt;
        status_.total_reclaimable_bytes = total_sz;
        status_.candidates = std::move(cands);
    }
    auto ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count());
    finish_and_trim(cancel_flag_.load(),
                    cancel_flag_.load() ? "Search cancelled" :
                    ("Found " + std::to_string(hit_count) + " match(es)" + (used_cache ? " (RAM cache)" : "")),
                    ms);
}

} // namespace cl
