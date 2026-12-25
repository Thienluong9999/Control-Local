#include "ui/ui_state.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>
#include <vector>

namespace cl::ui {

namespace {

void draw_plot_with_ref_line(const char* label,
                             const float* values,
                             int count,
                             float scale_min,
                             float scale_max,
                             const ImVec4& line_color,
                             float ref_value,
                             const ImVec4& ref_color,
                             const char* ref_text,
                             const ImVec2& size) {
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::PushStyleColor(ImGuiCol_PlotLines, line_color);
    ImGui::PlotLines(label, values, count, 0, nullptr, scale_min, scale_max, size);
    ImGui::PopStyleColor();

    if (ref_value >= scale_min && ref_value <= scale_max && scale_max > scale_min) {
        float t = (ref_value - scale_min) / (scale_max - scale_min);
        float y = p0.y + size.y * (1.0f - t);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImU32 col = ImGui::ColorConvertFloat4ToU32(ref_color);
        for (float x = p0.x; x < p0.x + size.x; x += 10.0f) {
            float x2 = (std::min)(x + 6.0f, p0.x + size.x);
            dl->AddLine(ImVec2(x, y), ImVec2(x2, y), col, 1.5f);
        }
        if (ref_text && ref_text[0] != '\0') {
            dl->AddText(ImVec2(p0.x + 6.0f, y - 16.0f), col, ref_text);
        }
    }
}

void draw_simple_plot(const char* label,
                      const float* values,
                      int count,
                      float scale_min,
                      float scale_max,
                      const ImVec4& line_color,
                      const ImVec2& size) {
    ImGui::PushStyleColor(ImGuiCol_PlotLines, line_color);
    ImGui::PlotLines(label, values, count, 0, nullptr, scale_min, scale_max, size);
    ImGui::PopStyleColor();
}

} // namespace

void render_panel_monitor(UiState& state, const UiSnapshotData& snap) {
    const auto& t = snap.telemetry;
    const auto& ml = snap.ml_decision;

    std::array<float, kHistoryCap> cpu_arr{};
    std::array<float, kHistoryCap> ram_arr{};
    std::array<float, kHistoryCap> temp_arr{};
    std::array<float, kHistoryCap> pwr_arr{};
    std::array<float, kHistoryCap> vram_arr{};
    std::array<float, kHistoryCap> igpu_arr{};
    snap.cpu_hist.copy_ordered(cpu_arr);
    snap.ram_hist.copy_ordered(ram_arr);
    snap.rtx_temp_hist.copy_ordered(temp_arr);
    snap.rtx_power_hist.copy_ordered(pwr_arr);
    snap.rtx_vram_hist.copy_ordered(vram_arr);
    snap.igpu_hist.copy_ordered(igpu_arr);

    float half_w = (ImGui::GetContentRegionAvail().x - 10.0f) * 0.5f;
    if (half_w < 200.0f) half_w = 200.0f;
    const float plot_h = 92.0f;

    // Row 1: CPU & RAM
    ImGui::BeginChild("CardCpu", ImVec2(half_w, 150.0f), ImGuiChildFlags_Borders);
    ImGui::Text("CPU: %.1f%%  |  %.0f MHz", t.cpu_pct, t.cpu_mhz);
    ImGui::SameLine();
    draw_badge(t.is_fullscreen ? "[FULLSCREEN]" : "", colors::Orange);
    draw_simple_plot("##CpuPlot", cpu_arr.data(), static_cast<int>(kHistoryCap), 0.0f, 100.0f,
                     colors::Cyan, ImVec2(half_w - 24.0f, plot_h));
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("CardRam", ImVec2(half_w, 150.0f), ImGuiChildFlags_Borders);
    ImVec4 rc = ram_color(t.ram_used_gb);
    ImGui::PushStyleColor(ImGuiCol_Text, rc);
    ImGui::Text("RAM: %.2f / %.2f GB  (%s)", t.ram_used_gb, t.ram_total_gb,
                t.ram_used_gb < 15.0 ? "Dual-Ch OK" : (t.ram_used_gb <= 20.0 ? "Single-Ch" : "GAN TRAN"));
    ImGui::PopStyleColor();
    ImGui::TextDisabled("Commit: %.1f GB | Cache: %.1f GB | Delta 30s: %+.2f GB",
                        t.ram_commit_gb, t.ram_cache_gb, t.ram_delta_30s_gb);
    float ram_max = static_cast<float>(t.ram_total_gb > 1.0 ? t.ram_total_gb : 24.0);
    draw_plot_with_ref_line("##RamPlot", ram_arr.data(), static_cast<int>(kHistoryCap),
                            0.0f, ram_max, rc, 16.0f, colors::Yellow, "16 GB Dual-Channel",
                            ImVec2(half_w - 24.0f, plot_h - 14.0f));
    ImGui::EndChild();

    // Row 2: RTX Temp/Power & VRAM/iGPU
    ImGui::BeginChild("CardRtxThermal", ImVec2(half_w, 160.0f), ImGuiChildFlags_Borders);
    if (t.nvml_available) {
        ImVec4 tc = (t.rtx_temp_c >= 83.0) ? colors::Red : (t.rtx_temp_c >= 75.0 ? colors::Yellow : colors::Orange);
        ImGui::Text("RTX 2050: %.0f C  |  %.1f W  |  GPU %.0f%%", t.rtx_temp_c, t.rtx_power_w, t.rtx_gpu_util_pct);
        draw_plot_with_ref_line("##RtxTempPlot", temp_arr.data(), static_cast<int>(kHistoryCap),
                                20.0f, 100.0f, tc, 83.0f, colors::Red, "83 C Thermal",
                                ImVec2(half_w - 24.0f, 64.0f));
        draw_simple_plot("##RtxPwrPlot", pwr_arr.data(), static_cast<int>(kHistoryCap),
                         0.0f, 60.0f, colors::Yellow, ImVec2(half_w - 24.0f, 34.0f));
    } else {
        draw_badge("NVML khong kha dung (RTX dang ngu hoac thieu nvml.dll)", colors::TextMuted);
    }
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("CardVramIgpu", ImVec2(half_w, 160.0f), ImGuiChildFlags_Borders);
    float vram_max = static_cast<float>(t.rtx_vram_total_mb > 100.0 ? t.rtx_vram_total_mb : 4096.0);
    ImGui::Text("VRAM: %.0f / %.0f MB  |  %u/%u MHz  |  P%u",
                t.rtx_vram_used_mb, t.rtx_vram_total_mb,
                t.rtx_gpu_clock_mhz, t.rtx_mem_clock_mhz, t.rtx_pstate);
    draw_simple_plot("##VramPlot", vram_arr.data(), static_cast<int>(kHistoryCap),
                     0.0f, vram_max, colors::Purple, ImVec2(half_w - 24.0f, 52.0f));
    ImGui::Text("Intel iGPU: %.1f%%", t.igpu_util_pct);
    draw_simple_plot("##IgpuPlot", igpu_arr.data(), static_cast<int>(kHistoryCap),
                     0.0f, 100.0f, colors::Green, ImVec2(half_w - 24.0f, 34.0f));
    ImGui::EndChild();

    // Row 3: Status cards (Tiny-ML, Power/Battery, SSD)
    float third_w = (ImGui::GetContentRegionAvail().x - 16.0f) / 3.0f;
    if (third_w < 160.0f) third_w = 160.0f;

    ImGui::BeginChild("CardMl", ImVec2(third_w, 118.0f), ImGuiChildFlags_Borders);
    ImGui::TextUnformatted("Tiny-ML Gatekeeper");
    ImGui::Separator();
    ImVec4 mc = (ml.predicted_class == MlClass::SelfShed) ? colors::Orange
              : (ml.predicted_class == MlClass::WakeAiClassify) ? colors::Purple
              : (ml.predicted_class == MlClass::RuleAction) ? colors::Yellow
              : colors::Green;
    draw_badge(to_string(ml.predicted_class).c_str(), mc);
    if (ml.self_shed_active) {
        ImGui::SameLine();
        draw_badge("SELF_SHED", colors::Red);
    }
    ImGui::TextDisabled("Inference: %.3f ms | RAM: %.1f KB",
                        ml.inference_ms, static_cast<double>(ml.model_ram_bytes) / 1024.0);
    ImGui::TextDisabled("P: %.2f / %.2f / %.2f / %.2f",
                        ml.probabilities[0], ml.probabilities[1], ml.probabilities[2], ml.probabilities[3]);
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("CardPower", ImVec2(third_w, 118.0f), ImGuiChildFlags_Borders);
    ImGui::TextUnformatted("Nguon & Local AI");
    ImGui::Separator();
    draw_badge(t.on_battery ? "Dung PIN" : "Dang cam sac (AC)", t.on_battery ? colors::Yellow : colors::Green);
    ImGui::SameLine();
    ImGui::Text("%d%%", t.battery_pct);
    ImGui::TextDisabled("Plan: %s", t.active_power_plan.empty() ? "N/A" : t.active_power_plan.c_str());
    if (t.ai_running) {
        ImGui::PushStyleColor(ImGuiCol_Text, colors::Purple);
        ImGui::Text("AI: %s (idle %.1fm)", t.ai_active_model.c_str(), t.ai_idle_mins);
        ImGui::PopStyleColor();
    } else {
        ImGui::TextDisabled("AI: Dang tat (0 MB VRAM)");
    }
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("CardDisk", ImVec2(third_w, 118.0f), ImGuiChildFlags_Borders);
    ImGui::TextUnformatted("O cung SSD");
    ImGui::Separator();
    if (t.disks.empty()) {
        ImGui::TextDisabled("Chua co du lieu o cung");
    } else {
        for (const auto& d : t.disks) {
            float frac = (d.total_gb > 0.1) ? static_cast<float>((d.total_gb - d.free_gb) / d.total_gb) : 0.0f;
            char overlay[64]{};
            std::snprintf(overlay, sizeof(overlay), "%s  trong %.0f / %.0f GB", d.drive.c_str(), d.free_gb, d.total_gb);
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, frac > 0.90f ? colors::Red : (frac > 0.75f ? colors::Yellow : colors::Cyan));
            ImGui::ProgressBar(frac, ImVec2(-1.0f, 18.0f), overlay);
            ImGui::PopStyleColor();
        }
    }
    ImGui::EndChild();

    // Row 4: Top 5 RAM processes
    ImGui::Spacing();
    ImGui::TextUnformatted("Top 5 Tien trinh an RAM nhieu nhat");
    std::vector<const ProcessInfo*> sorted;
    sorted.reserve(snap.top_processes.size());
    for (const auto& p : snap.top_processes) sorted.push_back(&p);
    std::sort(sorted.begin(), sorted.end(), [](const ProcessInfo* a, const ProcessInfo* b) {
        return a->ram_mb > b->ram_mb;
    });
    size_t top_n = (std::min<size_t>)(5, sorted.size());

    if (ImGui::BeginTable("Top5Ram", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Tien trinh", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("PID", ImGuiTableColumnFlags_WidthFixed, 68.0f);
        ImGui::TableSetupColumn("RAM (MB)", ImGuiTableColumnFlags_WidthFixed, 92.0f);
        ImGui::TableSetupColumn("VRAM (MB)", ImGuiTableColumnFlags_WidthFixed, 92.0f);
        ImGui::TableSetupColumn("CPU %", ImGuiTableColumnFlags_WidthFixed, 68.0f);
        ImGui::TableSetupColumn("Thao tac", ImGuiTableColumnFlags_WidthFixed, 145.0f);
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < top_n; ++i) {
            const ProcessInfo& p = *sorted[i];
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(p.pid));
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(p.name.c_str());
            if (p.user_pinned) {
                ImGui::SameLine();
                draw_badge("[PIN]", colors::Yellow);
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%u", p.pid);
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%.0f", p.ram_mb);
            ImGui::TableSetColumnIndex(3);
            ImGui::Text("%.0f", p.vram_mb);
            ImGui::TableSetColumnIndex(4);
            ImGui::Text("%.1f", p.cpu_pct);
            ImGui::TableSetColumnIndex(5);
            ImGui::BeginDisabled(p.is_system_protected);
            if (ImGui::SmallButton("Trim")) {
                state.enqueue_action("memory", "trim_process", std::to_string(p.pid), {{"pid", p.pid}}, "Monitor Trim");
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(p.exe_path.empty());
            if (ImGui::SmallButton(p.user_pinned ? "Unpin" : "Pin")) {
                if (p.user_pinned) {
                    state.enqueue("unpin_app", {{"exe_path", p.exe_path}}, "unpin_app");
                } else {
                    state.enqueue("pin_app", {
                        {"exe_path", p.exe_path},
                        {"pinned_gpu_pref", p.gpu_pref},
                        {"bg_policy", p.bg_policy},
                        {"category", p.category}
                    }, "pin_app");
                }
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

} // namespace cl::ui
