#include "stok/render/perf_overlay.hpp"

#include "stok/core/profile.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace stok {

namespace {

constexpr size_t GRAPH_FRAMES = 120;

} // namespace

void drawPerfWidgets(const PerfRecorder &perf) {
    STOK_PROFILE_ZONE("perf widgets");
    if (perf.size() == 0) {
        ImGui::TextUnformatted("no frames recorded yet");
        return;
    }
    const PerfRecorder::Percentiles cpu = perf.cpu();
    const PerfRecorder::Percentiles gpu = perf.gpu();
    ImGui::Text("CPU %.2f ms  p95 %.2f  max %.2f", cpu.p50, cpu.p95, cpu.max);
    ImGui::Text("GPU %.2f ms  p95 %.2f  max %.2f", gpu.p50, gpu.p95, gpu.max);

    const size_t shown = std::min(perf.size(), GRAPH_FRAMES);
    std::vector<float> cpuSeries(shown);
    std::vector<float> gpuSeries(shown);
    float top = 1.0f;
    for (size_t i = 0; i < shown; ++i) {
        const PerfRecorder::Sample &sample = perf.at(perf.size() - shown + i);
        cpuSeries[i] = static_cast<float>(sample.cpuMs);
        gpuSeries[i] = static_cast<float>(sample.gpuMs);
        top = std::max({top, cpuSeries[i], gpuSeries[i]});
    }
    const ImVec2 graph(ImGui::GetContentRegionAvail().x, 22.0f);
    ImGui::PlotLines("##cpu", cpuSeries.data(), static_cast<int>(shown), 0, "CPU", 0.0f, top, graph);
    ImGui::PlotLines("##gpu", gpuSeries.data(), static_cast<int>(shown), 0, "GPU", 0.0f, top, graph);
    ImGui::Text("%.0f draws  %.0f triangles per frame", perf.averageDraws(), perf.averageTriangles());

    if (ImGui::BeginTable("##perf_passes", 4, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("GPU pass");
        ImGui::TableSetupColumn("p50 ms");
        ImGui::TableSetupColumn("p95 ms");
        ImGui::TableSetupColumn("max ms");
        ImGui::TableHeadersRow();
        for (const std::string &name : perf.passNames()) {
            const PerfRecorder::Percentiles p = perf.pass(name);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(name.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%.3f", p.p50);
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%.3f", p.p95);
            ImGui::TableSetColumnIndex(3);
            ImGui::Text("%.3f", p.max);
        }
        ImGui::EndTable();
    }
}

void drawPerfOverlay(const PerfRecorder &perf) {
    ImGui::SetNextWindowPos(ImVec2(8.0f, 8.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.7f);
    constexpr ImGuiWindowFlags FLAGS = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                                       ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing;
    if (ImGui::Begin("##perf_overlay", nullptr, FLAGS)) {
        drawPerfWidgets(perf);
    }
    ImGui::End();
}

PerfRecorder makeFrozenPerfRecorder() {
    PerfRecorder perf(GRAPH_FRAMES);
    for (size_t i = 0; i < GRAPH_FRAMES; ++i) {
        const double wave = std::sin(static_cast<double>(i) * 0.25);
        PerfRecorder::Sample sample;
        const double scene = 6.0 + 1.5 * wave;
        const double depth = 0.8 + 0.1 * wave;
        const double post = 0.4;
        sample.passes = {{"depth_prepass", depth}, {"scene", scene}, {"post", post}};
        sample.gpuMs = depth + scene + post;
        sample.cpuMs = 4.0 + 0.5 * std::cos(static_cast<double>(i) * 0.4);
        sample.draws = 210;
        sample.triangles = 49000;
        perf.addFrame(std::move(sample));
    }
    return perf;
}

} // namespace stok
