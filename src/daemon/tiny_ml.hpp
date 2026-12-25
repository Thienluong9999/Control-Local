#pragma once

#include <array>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "common/types.hpp"

namespace cl {

class TinyGatekeeper {
public:
    struct Node {
        int32_t feature = -1;
        float threshold = 0.0f;
        int32_t left = -1;
        int32_t right = -1;
        float value = 0.0f;
    };

    struct Tree {
        int32_t class_idx = 0;
        std::vector<Node> nodes;
    };

    bool load_model(const std::filesystem::path& model_path);
    bool is_loaded() const;

    static std::array<double, 16> extract_features(const TelemetrySnapshot& snap, OperatingMode mode);
    MlDecision predict(const std::array<double, 16>& features) const;

    int model_version() const;
    size_t num_trees() const;
    size_t model_ram_bytes() const;

    // Telemetry CSV logger with 5 MB rotation; weight=5.0 for Gold Labels
    static void log_telemetry_sample(const std::filesystem::path& csv_path,
                                     const std::array<double, 16>& features,
                                     MlClass label,
                                     double weight = 1.0);
    static void read_csv_stats(const std::filesystem::path& csv_path,
                               size_t& out_rows,
                               size_t& out_gold_rows,
                               double& out_mb);

private:
    mutable std::mutex mtx_;
    int version_ = 0;
    double learning_rate_ = 0.35;
    std::array<double, 4> base_scores_{};
    std::vector<Tree> trees_;
    size_t ram_bytes_ = 0;
};

} // namespace cl
