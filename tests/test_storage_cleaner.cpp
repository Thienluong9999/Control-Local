#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#define CL_CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL at line " << __LINE__ << ": " #expr "\n"; std::exit(1); } } while (0)

#include "common/config.hpp"
#include "common/storage_match.hpp"
#include "common/types.hpp"
#include "common/win_utils.hpp"
#include "controllers/controller_registry.hpp"
#include "daemon/app_profiler.hpp"
#include "daemon/safety_guard.hpp"
#include "daemon/storage_scanner.hpp"

namespace {

void write_bytes(const std::filesystem::path& p, const std::vector<uint8_t>& data) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ofs.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

void test_json_roundtrip() {
    cl::StorageCandidate c;
    c.id = "c1";
    c.path = "D:\\Temp\\sample.log";
    c.group_label = "Temp";
    c.category = "temp_cache";
    c.risk = "safe";
    c.size_bytes = 123456;
    c.file_count = 3;
    c.age_days = 12;
    c.is_dir = false;
    c.top_extensions = "log";
    c.ai_reason = "Old temp log";
    c.ai_confidence = 0.91;

    nlohmann::json jc = c;
    auto c2 = jc.get<cl::StorageCandidate>();
    CL_CHECK(c2.id == c.id && c2.path == c.path && c2.size_bytes == c.size_bytes);
    CL_CHECK(c2.risk == "safe" && c2.ai_reason == "Old temp log");

    cl::DuplicateGroup g{"abcd1234ef56", 4096, {"A", "B"}};
    nlohmann::json jg = g;
    auto g2 = jg.get<cl::DuplicateGroup>();
    CL_CHECK(g2.sha256_short == g.sha256_short && g2.paths.size() == 2);

    cl::StorageScanStatus st;
    st.running = false;
    st.used_admin_mft = true;
    st.files_scanned = 500;
    st.candidates.push_back(c);
    st.duplicates.push_back(g);
    nlohmann::json jst = st;
    auto st2 = jst.get<cl::StorageScanStatus>();
    CL_CHECK(st2.used_admin_mft && st2.files_scanned == 500 && st2.candidates.size() == 1 && st2.duplicates.size() == 1);
}

void test_search_matcher_and_ranking() {
    // Ranking order: exact (100) > prefix (80) > word-boundary (60) > basename substr (40) > path substr (20)
    cl::StorageSearchRequest r;
    r.query = "report";
    auto q = cl::storage_match::parse_search_query(r);

    int s_exact = cl::storage_match::score_search_name(q, L"D:\\Docs\\report", L"report");
    int s_prefix = cl::storage_match::score_search_name(q, L"D:\\Docs\\report_2026.pdf", L"report_2026.pdf");
    int s_word = cl::storage_match::score_search_name(q, L"D:\\Docs\\annual_report.pdf", L"annual_report.pdf");
    int s_bsub = cl::storage_match::score_search_name(q, L"D:\\Docs\\myreport.pdf", L"myreport.pdf");
    int s_psub = cl::storage_match::score_search_name(q, L"D:\\reports\\summary.pdf", L"summary.pdf");
    int s_miss = cl::storage_match::score_search_name(q, L"D:\\Docs\\notes.txt", L"notes.txt");

    CL_CHECK(s_exact == 100);
    CL_CHECK(s_prefix == 80);
    CL_CHECK(s_word == 60);
    CL_CHECK(s_bsub == 40);
    CL_CHECK(s_psub == 20);
    CL_CHECK(s_miss == 0);

    // Multi-token AND + glob + ext/size/age parsing
    cl::StorageSearchRequest r2;
    r2.query = "alpha *.log ext:log,tmp >10MB <500MB >30d";
    auto q2 = cl::storage_match::parse_search_query(r2);
    CL_CHECK(q2.extensions.size() == 2);
    CL_CHECK(q2.min_size_bytes == 10ULL * 1024 * 1024);
    CL_CHECK(q2.max_size_bytes == 500ULL * 1024 * 1024);
    CL_CHECK(q2.min_age_days == 30);
    CL_CHECK(cl::storage_match::score_search_name(q2, L"D:\\alpha\\app.log", L"app.log") > 0);
    CL_CHECK(cl::storage_match::score_search_name(q2, L"D:\\beta\\app.log", L"app.log") == 0);
    CL_CHECK(cl::storage_match::score_search_name(q2, L"D:\\alpha\\app.txt", L"app.txt") == 0);

    // Early pruning rules
    CL_CHECK(cl::storage_match::should_prune_dir_w(L"C:\\$Recycle.Bin", L"$Recycle.Bin"));
    CL_CHECK(cl::storage_match::should_prune_dir_w(L"D:\\repo\\.git", L".git"));
    CL_CHECK(cl::storage_match::should_prune_dir_w(L"C:\\Windows\\WinSxS", L"WinSxS"));
    CL_CHECK(cl::storage_match::should_prune_dir_w(L"C:\\Windows\\System32", L"System32"));
    CL_CHECK(!cl::storage_match::should_prune_dir_w(L"D:\\Projects\\WinSxS", L"WinSxS"));
}

void test_duplicate_finder_3_stage(const std::filesystem::path& tmp_dir) {
    auto dup_dir = tmp_dir / "dups";
    std::filesystem::create_directories(dup_dir);

    // Build 100 KB payload so head (16 KB) + tail (16 KB) do NOT cover the middle byte!
    const size_t sz = 100 * 1024;
    std::vector<uint8_t> base(sz, 0x42);
    for (size_t i = 0; i < sz; ++i) base[i] = static_cast<uint8_t>((i * 31 + 7) & 0xFF);

    std::vector<uint8_t> same_size_mid_diff = base;
    same_size_mid_diff[sz / 2] ^= 0xFF; // Differs ONLY in the middle byte -> must pass Stage 2 and fail Stage 3!

    std::vector<uint8_t> diff_size(sz + 17, 0x55);

    auto f1 = dup_dir / "a.bin";
    auto f2 = dup_dir / "sub" / "b.bin";
    auto f3 = dup_dir / "c_mid_diff.bin";
    auto f4 = dup_dir / "d_diff_size.bin";
    write_bytes(f1, base);
    write_bytes(f2, base);
    write_bytes(f3, same_size_mid_diff);
    write_bytes(f4, diff_size);

    // Verify partial hash collides between f1 and f3, while full SHA-256 differs
    uint64_t ph1 = 0, ph3 = 0;
    CL_CHECK(cl::fnv1a_partial_hash_file(f1.wstring(), sz, ph1));
    CL_CHECK(cl::fnv1a_partial_hash_file(f3.wstring(), sz, ph3));
    CL_CHECK(ph1 == ph3);

    std::vector<uint8_t> buf;
    std::string h1, h2, h3;
    CL_CHECK(cl::sha256_file_cng(f1.wstring(), h1, buf));
    CL_CHECK(cl::sha256_file_cng(f2.wstring(), h2, buf));
    CL_CHECK(cl::sha256_file_cng(f3.wstring(), h3, buf));
    CL_CHECK(h1 == h2);
    CL_CHECK(h1 != h3);

    std::atomic<bool> cancel{false};
    std::vector<cl::DuplicateGroup> groups;
    uint64_t files = 0, dirs = 0;
    cl::StorageScanner::find_exact_duplicates({dup_dir.wstring()}, 1024, cancel, groups, files, dirs);

    CL_CHECK(files == 4);
    CL_CHECK(groups.size() == 1);
    CL_CHECK(groups[0].file_size_bytes == sz);
    CL_CHECK(groups[0].paths.size() == 2); // Only a.bin and sub\b.bin, NOT c_mid_diff.bin!
}

void test_parallel_scan_and_bounded_heaps(const std::filesystem::path& tmp_dir) {
    auto tree = tmp_dir / "tree";
    std::vector<uint8_t> chunk(8192, 0x7A);
    for (int i = 0; i < 120; ++i) {
        auto sub = tree / ("dir_" + std::to_string(i % 6));
        write_bytes(sub / ("item_" + std::to_string(i) + ".log"), chunk);
    }

    cl::StorageScanner scanner;
    cl::StorageScanRequest sreq;
    sreq.mode = "large_files";
    sreq.root_path = tree.string();
    sreq.min_size_mb = 0.0;
    CL_CHECK(scanner.start_scan(sreq));
    scanner.wait_idle();

    auto st = scanner.get_status();
    CL_CHECK(!st.running && !st.cancelled);
    CL_CHECK(st.files_scanned == 120);
    CL_CHECK(st.candidates.size() == cl::StorageScanner::kMaxLargeFiles); // Bounded Top-100!

    // Fast search on same directory populates ephemeral RAM cache and hits on repeat query
    cl::StorageSearchRequest qreq;
    qreq.query = "item_1";
    qreq.root_path = tree.string();
    qreq.max_results = 200;
    CL_CHECK(scanner.start_search(qreq));
    scanner.wait_idle();
    auto sst1 = scanner.get_status();
    CL_CHECK(sst1.files_scanned == 120);
    CL_CHECK(!sst1.candidates.empty());

    // Second search should hit ephemeral session cache
    CL_CHECK(scanner.start_search(qreq));
    scanner.wait_idle();
    auto sst2 = scanner.get_status();
    CL_CHECK(sst2.status_message.find("cache") != std::string::npos);

    scanner.purge_session_cache();
}

void test_safety_and_storage_controller(const std::filesystem::path& tmp_dir) {
    cl::AppProfiler profiler(tmp_dir / "profiles.json");
    cl::SafetyAllowlist allowlist;
    std::vector<cl::ActionSpec> specs = {
        {"storage", "delete_paths", cl::SafetyTier::Tier2RequireApproval, ""},
        {"storage", "open_in_explorer", cl::SafetyTier::Tier0Auto, ""},
    };
    cl::SafetyGuard guard(tmp_dir / "audit.jsonl", allowlist, specs, &profiler);

    std::string reason;
    CL_CHECK(!guard.is_path_safe_to_delete("", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("C:\\", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("D:\\", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("\\\\server\\share\\file.txt", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("\\\\.\\PhysicalDrive0", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("C:\\Temp\\..\\Windows\\System32\\cmd.exe", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("C:\\Windows\\System32\\cmd.exe", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("C:\\Program Files\\App\\app.exe", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("C:\\Program Files (x86)\\App\\app.exe", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("C:\\ProgramData\\Microsoft\\Windows\\test.dat", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("C:\\Recovery\\file.wim", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("C:\\Boot\\BCD", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("D:\\$Recycle.Bin\\item", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("D:\\System Volume Information\\x", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("C:\\Users\\demo\\.ssh\\id_rsa", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("C:\\Users\\demo\\.gnupg\\secring.gpg", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("C:\\Users\\demo\\.aws\\credentials", reason));
    CL_CHECK(!guard.is_path_safe_to_delete("D:\\repo\\.git\\config", reason));

    // Windows\Temp files ARE allowed
    CL_CHECK(guard.is_path_safe_to_delete("C:\\Windows\\Temp\\disposable_test.tmp", reason));

    // user_pinned app path is blocked
    profiler.pin_app("D:\\Apps\\Pinned\\ImportantApp.exe", 2, "keep_alive", "game");
    CL_CHECK(!guard.is_path_safe_to_delete("D:\\Apps\\Pinned\\ImportantApp.exe", reason));

    // Non-user delete_paths MUST be unconditionally Blocked
    CL_CHECK(guard.evaluate_tier({"storage", "delete_paths", "", {{"paths", {"C:\\Temp\\a.tmp"}}}, "rule", "auto"}, cl::OperatingMode::Auto, 0, "") == cl::SafetyTier::Blocked);
    CL_CHECK(guard.evaluate_tier({"storage", "delete_paths", "", {{"paths", {"C:\\Temp\\a.tmp"}}}, "tiny_ml", "ml"}, cl::OperatingMode::Auto, 0, "") == cl::SafetyTier::Blocked);
    CL_CHECK(guard.evaluate_tier({"storage", "delete_paths", "", {{"paths", {"C:\\Temp\\a.tmp"}}}, "spark_ai", "ai"}, cl::OperatingMode::Auto, 0, "") == cl::SafetyTier::Blocked);

    // StorageController checks
    auto ctx = std::make_shared<cl::ControllerContext>();
    ctx->root = tmp_dir;
    ctx->is_path_safe_to_delete = [&](const std::string& p, std::string& out_r) {
        return guard.is_path_safe_to_delete(p, out_r);
    };
    auto ctrl = cl::make_storage_controller(ctx);

    auto del_dir = tmp_dir / "del_ops";
    auto f_recycle = del_dir / "recycle_me.tmp";
    auto f_perm = del_dir / "perm_me.tmp";
    write_bytes(f_recycle, std::vector<uint8_t>(4096, 0x11));
    write_bytes(f_perm, std::vector<uint8_t>(4096, 0x22));

    // Reject permanent=true without confirm_permanent=true
    auto r_no_confirm = ctrl->execute({"storage", "delete_paths", "",
                                       {{"paths", {f_perm.string()}}, {"permanent", true}, {"confirm_permanent", false}},
                                       "user", "must reject"});
    CL_CHECK(!r_no_confirm.ok);
    CL_CHECK(std::filesystem::exists(f_perm));

    // Reject non-user origin directly inside controller
    auto r_non_user = ctrl->execute({"storage", "delete_paths", "",
                                     {{"paths", {f_perm.string()}}, {"permanent", false}},
                                     "rule", "must reject"});
    CL_CHECK(!r_non_user.ok);
    CL_CHECK(std::filesystem::exists(f_perm));

    // Reject protected system path even for user
    auto r_sys = ctrl->execute({"storage", "delete_paths", "",
                                {{"paths", {"C:\\Windows\\System32\\cmd.exe"}}, {"permanent", false}},
                                "user", "must block"});
    CL_CHECK(!r_sys.ok);

    // Recycle Bin (permanent=false) succeeds
    auto r_rec = ctrl->execute({"storage", "delete_paths", "",
                                {{"paths", {f_recycle.string()}}, {"permanent", false}, {"confirm_permanent", false}},
                                "user", "recycle test"});
    CL_CHECK(r_rec.ok);
    CL_CHECK(!std::filesystem::exists(f_recycle));

    // Confirmed Permanent Delete succeeds
    auto r_perm = ctrl->execute({"storage", "delete_paths", "",
                                 {{"paths", {f_perm.string()}}, {"permanent", true}, {"confirm_permanent", true}},
                                 "user", "perm test"});
    CL_CHECK(r_perm.ok);
    CL_CHECK(!std::filesystem::exists(f_perm));

    // Reparse point (directory junction) check via mklink /J
    auto target_real = del_dir / "real_target";
    auto junction_p = del_dir / "junction_link";
    std::filesystem::create_directories(target_real);
    std::string mk_cmd = "cmd /c mklink /J \"" + junction_p.string() + "\" \"" + target_real.string() + "\" >nul 2>nul";
    if (std::system(mk_cmd.c_str()) == 0) {
        CL_CHECK(!guard.is_path_safe_to_delete(junction_p.string(), reason));
        RemoveDirectoryW(junction_p.c_str()); // Clean up junction safely without touching target
    }
}

} // namespace

int main() {
    auto tmp_dir = std::filesystem::temp_directory_path() / "cl_test_storage_cleaner";
    std::filesystem::remove_all(tmp_dir);
    std::filesystem::create_directories(tmp_dir);

    test_json_roundtrip();
    test_search_matcher_and_ranking();
    test_duplicate_finder_3_stage(tmp_dir);
    test_parallel_scan_and_bounded_heaps(tmp_dir);
    test_safety_and_storage_controller(tmp_dir);

    std::filesystem::remove_all(tmp_dir);
    std::cout << "test_storage_cleaner: PASS\n";
    return 0;
}
