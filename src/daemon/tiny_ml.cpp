#include "daemon/tiny_ml.hpp"
#include "common/win_utils.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <sstream>

namespace cl {

namespace {

constexpr uint64_t kMaxCsvBytes = 5ULL * 1024ULL * 1024ULL;

std::string csv_header() {
    std::ostringstream oss;
    oss << "timestamp_ms";
    for (int i = 0; i < 16; ++i) oss << ",f" << i;
    oss << ",label,weight";
    return oss.str();
}

} // namespace

bool TinyGatekeeper::load_model(const std::filesystem::path& model_path) {
    auto j_opt = win::read_json_file(model_path);
    if (!j_opt || !j_opt->is_object()) return false;
    const auto& j = *j_opt;

    int version = j.value("version", 1);
    double lr = j.value("learning_rate", 0.35);
    std::array<double, 4> base{};
    if (auto it = j.find("base_scores"); it != j.end() && it->is_array() && it->size() == 4) {
        for (size_t i = 0; i < 4; ++i) base[i] = (*it)[i].get<double>();
    }
    std::vector<Tree> trees;
    size_t bytes = sizeof(*this);
    if (auto it = j.find("trees"); it != j.end() && it->is_array()) {
        trees.reserve(it->size());
        for (const auto& tj : *it) {
            Tree t;
            t.class_idx = tj.value("class_idx", 0);
            if (t.class_idx < 0 || t.class_idx >= 4) continue;
            auto nit = tj.find("nodes");
            if (nit == tj.end() || !nit->is_array()) continue;
            t.nodes.reserve(nit->size());
            for (const auto& nj : *nit) {
                Node n;
                n.feature = nj.value("feature", -1);
                n.threshold = nj.value("threshold", 0.0f);
                n.left = nj.value("left", -1);
                n.right = nj.value("right", -1);
                n.value = nj.value("value", 0.0f);
                t.nodes.push_back(n);
            }
            bytes += sizeof(Tree) + t.nodes.size() * sizeof(Node);
            trees.push_back(std::move(t));
        }
    }
    if (trees.empty()) return false;

    std::lock_guard<std::mutex> lk(mtx_);
    version_ = version;
    learning_rate_ = lr;
    base_scores_ = base;
    trees_ = std::move(trees);
    ram_bytes_ = bytes;
    return true;
}

bool TinyGatekeeper::is_loaded() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return !trees_.empty();
}

std::array<double, 16> TinyGatekeeper::extract_features(const TelemetrySnapshot& snap, OperatingMode mode) {
    const double effective_gpu_util = (snap.ai_running && !snap.non_ai_gpu_contending) ? 0.0 : snap.rtx_gpu_util_pct;
    return {
        snap.cpu_pct,
        snap.ram_used_pct,
        snap.ram_free_gb,
        snap.ram_delta_30s_gb,
        snap.rtx_vram_used_mb,
        snap.rtx_vram_free_mb,
        effective_gpu_util,
        snap.rtx_temp_c,
        snap.is_fullscreen ? 1.0 : 0.0,
        static_cast<double>(snap.fg_app_class),
        static_cast<double>(snap.unknown_heavy_count),
        snap.ai_running ? 1.0 : 0.0,
        snap.ai_idle_mins,
        snap.on_battery ? 1.0 : 0.0,
        snap.bg_heavy_ram_gb,
        (mode == OperatingMode::ManualPause) ? 1.0 : 0.0
    };
}

MlDecision TinyGatekeeper::predict(const std::array<double, 16>& features) const {
    auto t0 = std::chrono::steady_clock::now();
    MlDecision dec;
    dec.features = features;

    std::array<double, 4> scores{};
    size_t ram_bytes = 0;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        scores = base_scores_;
        ram_bytes = ram_bytes_;
        for (const auto& tree : trees_) {
            if (tree.nodes.empty()) continue;
            int idx = 0;
            while (idx >= 0 && static_cast<size_t>(idx) < tree.nodes.size()) {
                const Node& n = tree.nodes[static_cast<size_t>(idx)];
                if (n.feature < 0 || n.feature >= 16) {
                    scores[static_cast<size_t>(tree.class_idx)] += learning_rate_ * n.value;
                    break;
                }
                idx = (features[static_cast<size_t>(n.feature)] <= n.threshold) ? n.left : n.right;
            }
        }
    }

    double max_s = *std::max_element(scores.begin(), scores.end());
    double sum_e = 0.0;
    for (size_t i = 0; i < 4; ++i) {
        double e = std::exp(std::clamp(scores[i] - max_s, -30.0, 30.0));
        dec.probabilities[i] = e;
        sum_e += e;
    }
    int best = 0;
    for (size_t i = 0; i < 4; ++i) {
        dec.probabilities[i] = (sum_e > 0.0) ? (dec.probabilities[i] / sum_e) : 0.25;
        if (dec.probabilities[i] > dec.probabilities[static_cast<size_t>(best)]) best = static_cast<int>(i);
    }

    dec.predicted_class = static_cast<MlClass>(best);
    dec.model_ram_bytes = ram_bytes;
    auto dt = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0);
    dec.inference_ms = dt.count();
    return dec;
}

int TinyGatekeeper::model_version() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return version_;
}

size_t TinyGatekeeper::num_trees() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return trees_.size();
}

size_t TinyGatekeeper::model_ram_bytes() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return ram_bytes_;
}

void TinyGatekeeper::log_telemetry_sample(const std::filesystem::path& csv_path,
                                          const std::array<double, 16>& features,
                                          MlClass label,
                                          double weight) {
    static std::mutex csv_mtx;
    std::lock_guard<std::mutex> lk(csv_mtx);
    std::error_code ec;
    if (csv_path.has_parent_path()) {
        std::filesystem::create_directories(csv_path.parent_path(), ec);
    }
    bool need_header = !std::filesystem::exists(csv_path, ec);
    if (!need_header) {
        auto sz = std::filesystem::file_size(csv_path, ec);
        if (!ec && sz >= kMaxCsvBytes) {
            auto prev = csv_path;
            prev += L".prev";
            std::filesystem::remove(prev, ec);
            std::filesystem::rename(csv_path, prev, ec);
            need_header = true;
        }
    }
    std::ofstream ofs(csv_path, std::ios::binary | std::ios::app);
    if (!ofs.is_open()) return;
    if (need_header) {
        ofs << csv_header() << '\n';
    }
    ofs << win::now_epoch_ms();
    for (double f : features) {
        ofs << ',' << f;
    }
    ofs << ',' << static_cast<int>(label) << ',' << weight << '\n';
}

void TinyGatekeeper::read_csv_stats(const std::filesystem::path& csv_path,
                                    size_t& out_rows,
                                    size_t& out_gold_rows,
                                    double& out_mb) {
    out_rows = 0;
    out_gold_rows = 0;
    out_mb = 0.0;
    std::error_code ec;
    if (!std::filesystem::exists(csv_path, ec)) return;
    out_mb = static_cast<double>(std::filesystem::file_size(csv_path, ec)) / (1024.0 * 1024.0);
    std::ifstream ifs(csv_path);
    std::string line;
    bool first = true;
    while (std::getline(ifs, line)) {
        if (first) { first = false; continue; }
        if (line.empty()) continue;
        ++out_rows;
        auto comma = line.find_last_of(',');
        if (comma != std::string::npos) {
            try {
                if (std::stod(line.substr(comma + 1)) >= 4.0) ++out_gold_rows;
            } catch (...) {}
        }
    }
}

} // namespace cl
