#include "console_panel.hpp"

#include "code_tools.hpp"
#include "console_filter.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/profile.hpp"

#include <imgui.h>

#include <algorithm>
#include <numeric>

namespace stok::editor {

namespace {

constexpr size_t FRAME_HISTORY = 120;

ImVec4 levelColor(LogLevel level) {
    switch (level) {
    case LogLevel::Trace:
    case LogLevel::Debug: return ImVec4(0.55f, 0.57f, 0.62f, 1.0f);
    case LogLevel::Info: return ImVec4(0.82f, 0.84f, 0.88f, 1.0f);
    case LogLevel::Warn: return ImVec4(1.0f, 0.78f, 0.3f, 1.0f);
    case LogLevel::Error:
    case LogLevel::Critical: return ImVec4(1.0f, 0.4f, 0.4f, 1.0f);
    case LogLevel::Off: break;
    }
    return ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
}

} // namespace

void ConsolePanel::recordFrame(double milliseconds) {
    if (frameTimes_.size() < FRAME_HISTORY) {
        frameTimes_.push_back(static_cast<float>(milliseconds));
        return;
    }
    frameTimes_[frameHead_] = static_cast<float>(milliseconds);
    frameHead_ = (frameHead_ + 1) % FRAME_HISTORY;
}

bool ConsolePanel::setCVar(const std::string &name, const std::string &text, std::string *error) {
    const bool done = cvars_.setFromString(name, text, CVarLayer::Runtime, error);
    done ? ++cvarEdits_ : ++cvarRefused_;
    return done;
}

void ConsolePanel::draw() {
    STOK_PROFILE_ZONE("console panel");
    if (!ImGui::BeginTabBar("##console_tabs")) {
        return;
    }
    if (ImGui::BeginTabItem("Log")) {
        drawLog();
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("CVars")) {
        drawCVars();
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Stats")) {
        drawStats();
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
}

void ConsolePanel::poll() {
    logHistory(lastSerial_, entries_);
    if (!entries_.empty()) {
        lastSerial_ = std::max(lastSerial_, entries_.back().serial);
    }
    if (entries_.size() > LOG_HISTORY_CAPACITY) {
        entries_.erase(entries_.begin(), entries_.begin() + static_cast<std::ptrdiff_t>(entries_.size() - LOG_HISTORY_CAPACITY));
    }
}

void ConsolePanel::drawLog() {
    const std::vector<std::string> categories = logCategoryNames();
    categoryIndex_ = std::clamp(categoryIndex_, 0, static_cast<int>(categories.size()));

    ImGui::SetNextItemWidth(90.0f);
    ImGui::Combo("##level", &minimumLevel_, "Trace\0Debug\0Info\0Warn\0Error\0Critical\0");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110.0f);
    if (ImGui::BeginCombo("##category", categoryIndex_ == 0 ? "All categories" : categories[static_cast<size_t>(categoryIndex_ - 1)].c_str())) {
        if (ImGui::Selectable("All categories", categoryIndex_ == 0)) {
            categoryIndex_ = 0;
        }
        for (size_t i = 0; i < categories.size(); ++i) {
            if (ImGui::Selectable(categories[i].c_str(), categoryIndex_ == static_cast<int>(i) + 1)) {
                categoryIndex_ = static_cast<int>(i) + 1;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputTextWithHint("##logfilter", "filter", logFilter_, sizeof(logFilter_));
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear")) {
        entries_.clear();
    }
    ImGui::SameLine();
    ImGui::Checkbox("Auto-scroll", &autoScroll_);
    ImGui::Separator();

    const std::string category = categoryIndex_ == 0 ? std::string() : categories[static_cast<size_t>(categoryIndex_ - 1)];
    const std::vector<size_t> shown = filterLog(entries_, static_cast<LogLevel>(minimumLevel_), category, logFilter_);
    logShown_ = static_cast<int64_t>(shown.size());
    if (ImGui::BeginChild("##log_lines", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar)) {
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(shown.size()));
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const LogEntry &entry = entries_[shown[static_cast<size_t>(row)]];
                ImGui::PushStyleColor(ImGuiCol_Text, levelColor(entry.level));
                ImGui::Text("[%s] [%s] %s", logLevelName(entry.level), entry.category.c_str(), entry.message.c_str());
                ImGui::PopStyleColor();
                if (openHandler_ && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    if (const std::optional<Diagnostic> where = parseDiagnostic(entry.message)) {
                        openHandler_(where->file, where->line);
                    }
                }
                ImGui::SetItemTooltip("%.3f s after the first log line", entry.seconds); // the time is not in the line: it differs from run to run
            }
        }
        if (autoScroll_ && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f) {
            ImGui::SetScrollHereY(1.0f); // stays at the bottom while new lines come in; scrolling up lets go
        }
    }
    ImGui::EndChild();
}

void ConsolePanel::drawCVars() {
    ImGui::SetNextItemWidth(200.0f);
    ImGui::InputTextWithHint("##cvarfilter", "filter by name or description", cvarFilter_, sizeof(cvarFilter_));
    if (!cvarMessage_.empty()) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.45f, 1.0f), "%s", cvarMessage_.c_str());
    }
    ImGui::Separator();
    const std::vector<CVarInfo> all = cvars_.list();
    const std::vector<const CVarInfo *> shown = filterCVars(all, cvarFilter_);
    if (!ImGui::BeginTable("##cvars", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp)) {
        return;
    }
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 1.5f);
    ImGui::TableSetupColumn("Description", ImGuiTableColumnFlags_WidthStretch, 4.0f);
    ImGui::TableHeadersRow();
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(shown.size()));
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const CVarInfo &info = *shown[static_cast<size_t>(row)];
            ImGui::PushID(info.name.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            const bool changed = info.value != info.defaultValue;
            ImGui::TextColored(changed ? ImVec4(1.0f, 0.85f, 0.5f, 1.0f) : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s", info.name.c_str());
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::BeginDisabled((info.flags & CVAR_READ_ONLY) != 0);
            std::string error;
            bool failed = false;
            if (const bool *flag = std::get_if<bool>(&info.value)) {
                bool value = *flag;
                if (ImGui::Checkbox("##value", &value)) {
                    failed = !setCVar(info.name, value ? "true" : "false", &error);
                }
            } else if (const int64_t *number = std::get_if<int64_t>(&info.value)) {
                long long value = *number;
                if (ImGui::InputScalar("##value", ImGuiDataType_S64, &value, nullptr, nullptr, "%lld", ImGuiInputTextFlags_EnterReturnsTrue)) {
                    failed = !setCVar(info.name, std::to_string(value), &error);
                }
            } else if (const double *real = std::get_if<double>(&info.value)) {
                double value = *real;
                if (ImGui::InputDouble("##value", &value, 0.0, 0.0, "%.4g", ImGuiInputTextFlags_EnterReturnsTrue)) {
                    failed = !setCVar(info.name, std::to_string(value), &error);
                }
            } else {
                char buffer[256];
                const std::string &text = std::get<std::string>(info.value);
                std::snprintf(buffer, sizeof(buffer), "%s", text.c_str());
                if (ImGui::InputText("##value", buffer, sizeof(buffer), ImGuiInputTextFlags_EnterReturnsTrue)) {
                    failed = !setCVar(info.name, buffer, &error);
                }
            }
            ImGui::EndDisabled();
            if (failed) {
                cvarMessage_ = info.name + ": " + error;
            } else if (!cvarMessage_.empty() && cvarMessage_.starts_with(info.name + ":") && ImGui::IsItemDeactivated()) {
                cvarMessage_.clear();
            }
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", info.description.c_str());
            ImGui::PopID();
        }
    }
    ImGui::EndTable();
}

void ConsolePanel::drawStats() {
    // frame times
    float last = 0.0f, sum = 0.0f, worst = 0.0f;
    if (!frameTimes_.empty()) {
        last = frameTimes_[(frameHead_ + frameTimes_.size() - 1) % frameTimes_.size()];
        sum = std::accumulate(frameTimes_.begin(), frameTimes_.end(), 0.0f);
        worst = *std::max_element(frameTimes_.begin(), frameTimes_.end());
    }
    const float average = frameTimes_.empty() ? 0.0f : sum / static_cast<float>(frameTimes_.size());
    ImGui::Text("frame %.2f ms   average %.2f ms (%.0f fps)   worst %.2f ms   (last %zu frames)", last, average, average > 0.0f ? 1000.0f / average : 0.0f, worst, frameTimes_.size());
    ImGui::PlotLines("##frames", frameTimes_.data(), static_cast<int>(frameTimes_.size()), static_cast<int>(frameHead_), nullptr, 0.0f, FLT_MAX, ImVec2(-FLT_MIN, 48.0f));
    ImGui::SetNextItemWidth(200.0f);
    ImGui::InputTextWithHint("##statfilter", "filter counters", statFilter_, sizeof(statFilter_));
    ImGui::Separator();

    FrameStats stats;
    if (statsSource_) {
        statsSource_(stats);
    }
    statCounters_ = 0;
    if (ImGui::BeginTable("##stats", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Counter", ImGuiTableColumnFlags_WidthStretch, 4.0f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableHeadersRow();
        for (const auto &[name, value] : stats.counters()) {
            if (!containsNoCase(name, statFilter_)) {
                continue;
            }
            ++statCounters_;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(name.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%lld", static_cast<long long>(value));
        }
        ImGui::EndTable();
    }
}

void ConsolePanel::publishStats(FrameStats &stats) const {
    stats.setCounter("editor.console.log_lines", static_cast<int64_t>(entries_.size()));
    stats.setCounter("editor.console.log_shown", logShown_);
    stats.setCounter("editor.console.cvar_edits", cvarEdits_);
    stats.setCounter("editor.console.cvar_refused", cvarRefused_);
    stats.setCounter("editor.console.stat_counters", statCounters_);
}

} // namespace stok::editor
