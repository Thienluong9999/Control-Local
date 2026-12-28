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
    const auto& rules = snap.rules;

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

    const float sc = (std::max)(1.0f, ImGui::GetFontSize() / 16.5f);
    float half_w = (ImGui::GetContentRegionAvail().x - 10.0f * sc) * 0.5f;
    if (half_w < 200.0f * sc) half_w = 200.0f * sc;
    const float plot_h = 92.0f * sc;

    // Compact Gaming / Rendering FPS Strip (visible only while FPS stream or ETW session is active)
    if (t.fps.active || t.fps.etw_running) {
        ImGui::BeginChild("CardFpsStrip", ImVec2(0.0f, 92.0f * sc), ImGuiChildFlags_Borders);
        const auto& f = t.fps;
        ImVec4 fc = f.fps >= 60.0 ? colors::Green : (f.fps >= 30.0 ? colors::Yellow : colors::Red);
        if (f.active) {
            ImGui::PushStyleColor(ImGuiCol_Text, fc);
            ImGui::Text("%.0f FPS", f.fps);
            ImGui::PopStyleColor();
            ImGui::SameLine();
            ImGui::TextDisabled("|");
            ImGui::SameLine();
            ImGui::Text("%.1f ms", f.frametime_ms);
            ImGui::SameLine();
            ImGui::TextDisabled("|  AVG %.0f  |  1%% Low %.0f", f.avg_fps, f.low_1pct_fps);
            if (!f.api_tag.empty()) {
                ImGui::SameLine();
                draw_badge(("[" + f.api_tag + "]").c_str(), colors::Cyan);
            }
            if (!f.target_name.empty()) {
                ImGui::SameLine();
                ImGui::TextDisabled("· %s", f.target_name.c_str());
            }
        } else {
            draw_badge("Gaming / Rendering FPS: Đang chờ khung hình...", colors::TextMuted);
        }

        float btn_group_w = 196.0f * sc;
        float right_x = ImGui::GetWindowWidth() - btn_group_w - 14.0f * sc;
        if (right_x > ImGui::GetCursorPosX() + 10.0f * sc) ImGui::SameLine(right_x);
        else ImGui::SameLine();
        if (ImGui::SmallButton("Reset Avg")) {
            state.enqueue("reset_fps_stats", nlohmann::json::object(), "reset_fps_stats");
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(snap.fps_osd_visible ? "Ẩn OSD" : "Bật OSD")) {
            state.enqueue("toggle_fps_overlay", {{"visible", !snap.fps_osd_visible}}, "toggle_fps_overlay");
        }

        if (f.graph_frametimes_ms.size() >= 2) {
            float max_ft = 33.3f;
            for (float v : f.graph_frametimes_ms) {
                if (v > max_ft) max_ft = v;
            }
            max_ft = (std::min)(100.0f, (std::max)(25.0f, max_ft * 1.1f));
            draw_plot_with_ref_line("##FpsFtPlot", f.graph_frametimes_ms.data(),
                                    static_cast<int>(f.graph_frametimes_ms.size()),
                                    0.0f, max_ft, colors::Cyan, 16.7f, colors::Yellow, "16.7ms",
                                    ImVec2(ImGui::GetContentRegionAvail().x, 42.0f * sc));
        } else {
            ImGui::TextDisabled("Đồ thị Frametime (ms) sẽ hiển thị khi có khung hình 3D...");
        }
        ImGui::EndChild();
        ImGui::Spacing();
    }

    // Row 1: CPU & RAM
    ImGui::BeginChild("CardCpu", ImVec2(half_w, 152.0f * sc), ImGuiChildFlags_Borders);
    ImGui::Text("CPU: %.1f%%  |  %.2f GHz", t.cpu_pct, t.cpu_mhz / 1000.0);
    ImGui::SameLine(0.0f, 0.0f);
    if (t.cpu_temp_available) {
        ImGui::TextDisabled("  |  ");
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, cpu_temp_color(t.cpu_temp_c));
        ImGui::Text("%.0f°C", t.cpu_temp_c);
        ImGui::PopStyleColor();
    } else {
        ImGui::TextDisabled("  |  Temp N/A");
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", "Chỉ dùng cảm biến user-mode (không cài driver Ring-0 để an toàn Anti-Cheat)");
        }
    }
    if (t.is_fullscreen) {
        ImGui::SameLine();
        draw_badge("[FULLSCREEN]", colors::Orange);
    }
    if (!t.cpu_name.empty()) {
        ImGui::TextDisabled("%s  (%uC / %uT)", t.cpu_name.c_str(), t.cpu_physical_cores, t.cpu_logical_cores);
    } else {
        ImGui::TextDisabled("(%u luồng)", t.cpu_logical_cores);
    }
    draw_simple_plot("##CpuPlot", cpu_arr.data(), static_cast<int>(kHistoryCap), 0.0f, 100.0f,
                     colors::Cyan, ImVec2(half_w - 24.0f * sc, plot_h - 14.0f * sc));
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("CardRam", ImVec2(half_w, 152.0f * sc), ImGuiChildFlags_Borders);
    ImVec4 rc = ram_color(t.ram_used_gb, rules);
    double ram_pct = (t.ram_total_gb > 0.1) ? (t.ram_used_gb / t.ram_total_gb * 100.0) : 0.0;
    bool show_flex = rules.ram_is_flex_dual && rules.ram_dual_channel_limit_gb > 1.0;

    ImGui::PushStyleColor(ImGuiCol_Text, rc);
    if (show_flex) {
        const char* ch_tag = (t.ram_used_gb <= rules.ram_dual_channel_limit_gb) ? "Dual-Ch" : "Single-Ch";
        ImGui::Text("RAM: %.2f / %.2f GB (%.0f%%)  |  %s", t.ram_used_gb, t.ram_total_gb, ram_pct, ch_tag);
    } else {
        ImGui::Text("RAM: %.2f / %.2f GB (%.0f%%)", t.ram_used_gb, t.ram_total_gb, ram_pct);
    }
    ImGui::PopStyleColor();
    ImGui::TextDisabled("Commit: %.1f GB | Cache: %.1f GB | Biến động 30s: %+.2f GB",
                        t.ram_commit_gb, t.ram_cache_gb, t.ram_delta_30s_gb);
    float ram_max = static_cast<float>(t.ram_total_gb > 1.0 ? t.ram_total_gb : 16.0);
    float warn_line = static_cast<float>(rules.ram_warn_gb > 0.5 ? rules.ram_warn_gb : (ram_max * 0.70f));
    float ref_line = show_flex ? static_cast<float>(rules.ram_dual_channel_limit_gb) : warn_line;
    char ram_ref_label[64]{};
    if (show_flex) {
        std::snprintf(ram_ref_label, sizeof(ram_ref_label), "%.0f GB Dual-Ch", rules.ram_dual_channel_limit_gb);
    } else {
        std::snprintf(ram_ref_label, sizeof(ram_ref_label), "Cảnh báo %.1f GB", warn_line);
    }
    draw_plot_with_ref_line("##RamPlot", ram_arr.data(), static_cast<int>(kHistoryCap),
                            0.0f, ram_max, rc, ref_line, colors::Yellow, ram_ref_label,
                            ImVec2(half_w - 24.0f * sc, plot_h - 14.0f * sc));
    ImGui::EndChild();

    // Row 2: dGPU Temp/Power & VRAM/iGPU
    ImGui::BeginChild("CardRtxThermal", ImVec2(half_w, 162.0f * sc), ImGuiChildFlags_Borders);
    if (t.nvml_available) {
        double tw = rules.thermal_warn_c > 40.0 ? rules.thermal_warn_c : 83.0;
        ImVec4 tc = (t.rtx_temp_c >= tw) ? colors::Red : (t.rtx_temp_c >= tw - 8.0 ? colors::Yellow : colors::Orange);
        const char* gpu_label = t.gpu_name.empty() ? "dGPU" : t.gpu_name.c_str();
        ImGui::Text("%s: %.0f°C | %.1f W | GPU %.0f%%", gpu_label, t.rtx_temp_c, t.rtx_power_w, t.rtx_gpu_util_pct);
        char temp_ref_label[32]{};
        std::snprintf(temp_ref_label, sizeof(temp_ref_label), "%.0f°C", tw);
        draw_plot_with_ref_line("##RtxTempPlot", temp_arr.data(), static_cast<int>(kHistoryCap),
                                20.0f, 100.0f, tc, static_cast<float>(tw), colors::Red, temp_ref_label,
                                ImVec2(half_w - 24.0f * sc, 64.0f * sc));
        float pwr_peak = 60.0f;
        for (float pv : pwr_arr) {
            if (pv * 1.15f > pwr_peak) pwr_peak = pv * 1.15f;
        }
        draw_simple_plot("##RtxPwrPlot", pwr_arr.data(), static_cast<int>(kHistoryCap),
                         0.0f, pwr_peak, colors::Yellow, ImVec2(half_w - 24.0f * sc, 34.0f * sc));
    } else {
        draw_badge("NVML không khả dụng (dGPU đang ngủ hoặc thiếu nvml.dll)", colors::TextMuted);
    }
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("CardVramIgpu", ImVec2(half_w, 162.0f * sc), ImGuiChildFlags_Borders);
    float vram_max = static_cast<float>(t.rtx_vram_total_mb > 100.0 ? t.rtx_vram_total_mb : 4096.0);
    ImGui::Text("VRAM: %.0f / %.0f MB  |  %u/%u MHz  |  P%u",
                t.rtx_vram_used_mb, t.rtx_vram_total_mb,
                t.rtx_gpu_clock_mhz, t.rtx_mem_clock_mhz, t.rtx_pstate);
    draw_simple_plot("##VramPlot", vram_arr.data(), static_cast<int>(kHistoryCap),
                     0.0f, vram_max, colors::Purple, ImVec2(half_w - 24.0f * sc, 52.0f * sc));
    ImGui::Text("iGPU: %.1f%%", t.igpu_util_pct);
    draw_simple_plot("##IgpuPlot", igpu_arr.data(), static_cast<int>(kHistoryCap),
                     0.0f, 100.0f, colors::Green, ImVec2(half_w - 24.0f * sc, 34.0f * sc));
    ImGui::EndChild();

    // Row 3: Clean 2-card summary row (Power[/Local AI] + SSD)
    const bool ai_configured = is_local_ai_configured(snap.ai_profiles, t);
    ImGui::BeginChild("CardPower", ImVec2(half_w, 118.0f * sc), ImGuiChildFlags_Borders);
    ImGui::TextUnformatted(ai_configured ? "Nguồn & Local AI" : "Nguồn điện");
    ImGui::Separator();
    if (!t.has_battery) {
        draw_badge("Nguồn điện (PC / AC)", colors::Green);
    } else {
        draw_badge(t.on_battery ? "Dùng PIN" : "Đang cắm sạc (AC)", t.on_battery ? colors::Yellow : colors::Green);
        ImGui::SameLine();
        ImGui::Text("%d%%", t.battery_pct);
    }
    ImGui::TextDisabled("Chế độ nguồn: %s", t.active_power_plan.empty() ? "N/A" : t.active_power_plan.c_str());
    if (ai_configured) {
        if (t.ai_running) {
            ImGui::PushStyleColor(ImGuiCol_Text, colors::Purple);
            ImGui::Text("AI đang chạy: %s (rảnh %.1f phút)", t.ai_active_model.c_str(), t.ai_idle_mins);
            ImGui::PopStyleColor();
        } else if (t.rtx_vram_used_mb >= 100.0) {
            ImGui::TextDisabled("Local AI: Đã tắt (dGPU: %.0f MB app khác)", t.rtx_vram_used_mb);
        } else {
            ImGui::TextDisabled("Local AI: Đã tắt");
        }
    }
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("CardDisk", ImVec2(half_w, 118.0f * sc), ImGuiChildFlags_Borders);
    ImGui::TextUnformatted("Ổ cứng SSD");
    ImGui::Separator();
    if (t.disks.empty()) {
        ImGui::TextDisabled("Chưa có dữ liệu ổ cứng");
    } else {
        for (const auto& d : t.disks) {
            float frac = (d.total_gb > 0.1) ? static_cast<float>((d.total_gb - d.free_gb) / d.total_gb) : 0.0f;
            char overlay[64]{};
            std::snprintf(overlay, sizeof(overlay), "%s  trống %.0f / %.0f GB", d.drive.c_str(), d.free_gb, d.total_gb);
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, frac > 0.90f ? colors::Red : (frac > 0.75f ? colors::Yellow : colors::Cyan));
            ImGui::ProgressBar(frac, ImVec2(-1.0f, 18.0f), overlay);
            ImGui::PopStyleColor();
        }
    }
    ImGui::EndChild();

    // Row 4: Top 5 RAM processes
    ImGui::Spacing();
    ImGui::TextUnformatted("Top 5 ứng dụng dùng RAM nhiều nhất");
    std::vector<const ProcessInfo*> sorted;
    sorted.reserve(snap.top_processes.size());
    for (const auto& p : snap.top_processes) sorted.push_back(&p);
    std::sort(sorted.begin(), sorted.end(), [](const ProcessInfo* a, const ProcessInfo* b) {
        return a->ram_mb > b->ram_mb;
    });
    size_t top_n = (std::min<size_t>)(5, sorted.size());

    if (ImGui::BeginTable("Top5Ram", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Ứng dụng", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("PID", ImGuiTableColumnFlags_WidthFixed, 68.0f);
        ImGui::TableSetupColumn("RAM (MB)", ImGuiTableColumnFlags_WidthFixed, 92.0f);
        ImGui::TableSetupColumn("VRAM (MB)", ImGuiTableColumnFlags_WidthFixed, 92.0f);
        ImGui::TableSetupColumn("CPU %", ImGuiTableColumnFlags_WidthFixed, 68.0f);
        ImGui::TableSetupColumn("Thao tác", ImGuiTableColumnFlags_WidthFixed, 150.0f);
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
            if (ImGui::SmallButton(p.user_pinned ? "Bỏ ghim" : "Ghim")) {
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
