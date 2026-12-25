#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/types.hpp"

namespace cl {

struct StorageAiAdvice {
    std::string id;
    std::string risk; // safe|review|keep
    std::string reason_short;
    double confidence = 0.0;
};

struct ElevatedStorageCallbackResult {
    bool ok = false;
    std::string message;
    bool used_admin_mft = false;
    uint64_t files_scanned = 0;
    uint64_t dirs_scanned = 0;
    uint64_t elapsed_ms = 0;
    std::vector<StorageCandidate> candidates;
    std::vector<DuplicateGroup> duplicates;
};

using ElevatedStorageFn = std::function<ElevatedStorageCallbackResult(const nlohmann::json& req_extra)>;

// Reusable low-level hashing & duplicate helpers (also exercised directly by unit tests)
bool fnv1a_partial_hash_file(const std::wstring& path, uint64_t file_size, uint64_t& out_hash);
bool sha256_file_cng(const std::wstring& path, std::string& out_hex, std::vector<uint8_t>& reusable_buf);

class StorageScanner {
public:
    StorageScanner();
    ~StorageScanner();

    StorageScanner(const StorageScanner&) = delete;
    StorageScanner& operator=(const StorageScanner&) = delete;

    void set_elevated_callback(ElevatedStorageFn fn);

    bool start_scan(const StorageScanRequest& req);
    bool start_search(const StorageSearchRequest& req);
    void cancel();
    void wait_idle();

    void purge_session_cache();
    void maybe_purge_idle_cache(int max_idle_sec = 30);

    bool is_running() const;
    StorageScanStatus get_status() const;
    void set_ai_busy(bool busy);
    void set_status_message(const std::string& msg);
    void apply_ai_advice(const std::vector<StorageAiAdvice>& advice);

    // Direct synchronous helpers for tests / diagnostics
    static void find_exact_duplicates(const std::vector<std::wstring>& roots,
                                      uint64_t min_dup_bytes,
                                      std::atomic<bool>& cancel_flag,
                                      std::vector<DuplicateGroup>& out_groups,
                                      uint64_t& out_files,
                                      uint64_t& out_dirs);

    static size_t kMaxLargeFiles;
    static size_t kMaxFolders;
    static size_t kMaxDupGroups;
    static size_t kMaxSearchHits;
    static size_t kMaxSessionCacheBytes;
    static int kSessionCacheTtlSec;

private:
    struct CachedSearchEntry {
        uint32_t parent_idx = 0;
        std::wstring name;
        uint64_t size_bytes = 0;
        uint64_t mtime_100ns = 0;
        uint64_t name_mask = 0;
    };

    void run_scan_worker(StorageScanRequest req);
    void run_search_worker(StorageSearchRequest req);
    void finish_and_trim(bool cancelled, const std::string& msg, uint64_t elapsed_ms);
    void join_worker_if_finished();

    ElevatedStorageFn elevated_fn_;
    std::atomic<bool> cancel_flag_{false};
    std::atomic<bool> running_flag_{false};
    std::atomic<bool> ai_busy_flag_{false};

    mutable std::mutex status_mtx_;
    StorageScanStatus status_;

    std::mutex worker_mtx_;
    std::thread worker_;

    // Ephemeral RAM-only search session cache (capped <= 8 MB, <= 30s TTL)
    mutable std::mutex cache_mtx_;
    std::wstring cache_root_;
    int64_t cache_created_ms_ = 0;
    int64_t cache_last_used_ms_ = 0;
    size_t cache_bytes_ = 0;
    std::vector<std::wstring> cache_parents_;
    std::vector<CachedSearchEntry> cache_entries_;
};

} // namespace cl
