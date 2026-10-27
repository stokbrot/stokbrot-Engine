#include "code_menu.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <imgui.h>

#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace fs = std::filesystem;

STOK_DEFINE_LOG_CATEGORY(CodeLog, "code")

namespace stok::editor {

namespace {

bool codeOnPath() {
#ifdef _WIN32
    wchar_t found[MAX_PATH];
    return SearchPathW(nullptr, L"code.cmd", nullptr, MAX_PATH, found, nullptr) != 0;
#else
    return false;
#endif
}

#ifdef _WIN32
std::wstring widen(const std::string &text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}
#endif

const char *KIND_NAMES[] = {"bool", "int", "float", "vec3", "string"};

} // namespace

void CodeMenu::setProject(const fs::path &root, const std::string &moduleName, const fs::path &editorDirectory) {
    projectRoot_ = root;
    moduleName_ = moduleName;
    editorDirectory_ = editorDirectory;
    sources_ = takeSnapshot(); // what is there now is not a change
    sourcesDirty_ = false;
    lastScan_ = Clock::now();
}

void CodeMenu::openSource(const std::string &file, int line) {
    if (!openSourceEnabled_) {
        STOK_LOG_INFO(CodeLog, "open {}:{} (headless: not opened)", file, line);
        return;
    }
#ifdef _WIN32
    if (codeOnPath()) {
        const std::wstring arguments = L"/c code -g \"" + widen(file) + L":" + std::to_wstring(line > 0 ? line : 1) + L"\"";
        ShellExecuteW(nullptr, L"open", L"cmd.exe", arguments.c_str(), nullptr, SW_HIDE);
    } else {
        ShellExecuteW(nullptr, L"open", widen(file).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
#else
    STOK_LOG_INFO(CodeLog, "open {}:{} in your editor", file, line);
#endif
}

void CodeMenu::openCodeFolder() {
    const fs::path folder = codeDirectoryOf(projectRoot_);
#ifdef _WIN32
    if (codeOnPath()) {
        const std::wstring arguments = L"/c code \"" + widen(folder.string()) + L"\"";
        ShellExecuteW(nullptr, L"open", L"cmd.exe", arguments.c_str(), nullptr, SW_HIDE);
    } else {
        ShellExecuteW(nullptr, L"open", folder.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
#else
    STOK_LOG_INFO(CodeLog, "code folder: {}", folder.string());
#endif
}

bool CodeMenu::ensureCode(std::string *error) {
    if (projectRoot_.empty()) {
        if (error) {
            *error = "no project is open.";
        }
        return false;
    }
    std::error_code ec;
    if (!moduleName_.empty() && fs::exists(codeDirectoryOf(projectRoot_) / "CMakeLists.txt", ec)) {
        return true;
    }
    std::string module;
    if (!ensureCode_ || !ensureCode_(&module, error)) {
        if (error && error->empty()) {
            *error = "this project has no game code and it cannot be added here.";
        }
        return false;
    }
    moduleName_ = module;
    sources_ = takeSnapshot();
    sourcesDirty_ = false;
    return true;
}

bool CodeMenu::createComponent(const std::string &name, const std::vector<ComponentField> &fields, std::string *error) {
    STOK_PROFILE_ZONE("code new component");
    if (!ensureCode(error)) {
        return false;
    }
    fs::path written;
    if (!writeComponentFile(codeDirectoryOf(projectRoot_), moduleName_, name, fields, &written, error)) {
        return false;
    }
    ++componentsCreated_;
    STOK_LOG_INFO(CodeLog, "new component {} written to {}", name, written.string());
    if (notify_) {
        notify_("Created " + written.filename().string() + ". Fill in the system, then Code > Build Code (Ctrl+B).", false);
    }
    openSource(written.string(), 1);
    return true;
}

bool CodeMenu::startBuild(std::string *error) {
    STOK_PROFILE_ZONE("code build start");
    const auto fail = [&](std::string text) {
        ++buildFailures_;
        STOK_LOG_ERROR(CodeLog, "build code: {}", text);
        if (notify_) {
            notify_("Build Code: " + text, true);
        }
        if (error) {
            *error = std::move(text);
        }
        return false;
    };
    if (projectRoot_.empty()) {
        return fail("no project is open.");
    }
    if (build_.running()) {
        return fail("a build is running already.");
    }
    std::string ensureError;
    if (!ensureCode(&ensureError)) {
        return fail(ensureError);
    }
    const fs::path code = codeDirectoryOf(projectRoot_);
    const fs::path sdk = findSdkRoot(editorDirectory_);
    if (sdk.empty()) {
        return fail("this editor is not an installed SDK (no lib/cmake/Stokbrot next to it), so it cannot build a module. See docs/SDK.md.");
    }
    const fs::path vcvars = findVcvars64();
    if (vcvars.empty()) {
        return fail("Visual Studio's C++ tools were not found. Install \"Desktop development with C++\" (Build Tools are enough).");
    }
    const fs::path script = code / "build" / "stok_build.cmd";
    std::string message;
    if (!writeBuildScript(script, vcvars, code, sdk, &message)) {
        return fail(message);
    }
    if (!build_.start(script, {}, &message)) {
        return fail(message);
    }
    ++builds_;
    buildWasRunning_ = true;
    buildSucceeded_ = false;
    STOK_LOG_INFO(CodeLog, "build code started in {}", code.string());
    if (notify_) {
        notify_("Building the game code ...", false);
    }
    return true;
}

CodeMenu::Snapshot CodeMenu::takeSnapshot() const {
    Snapshot snapshot;
    if (projectRoot_.empty()) {
        return snapshot;
    }
    const fs::path code = codeDirectoryOf(projectRoot_);
    std::error_code ec;
    const auto add = [&](const fs::directory_entry &entry) {
        std::error_code fileError;
        const auto size = entry.file_size(fileError);
        const auto time = entry.last_write_time(fileError);
        if (!fileError) {
            snapshot[entry.path().generic_string()] = {static_cast<int64_t>(size), time};
        }
    };
    if (fs::is_regular_file(code / "CMakeLists.txt", ec)) {
        add(fs::directory_entry(code / "CMakeLists.txt", ec));
    }
    for (fs::recursive_directory_iterator it(code / "src", fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code fileError;
        const std::string extension = it->path().extension().string();
        if (it->is_regular_file(fileError) && (extension == ".cpp" || extension == ".hpp" || extension == ".h")) {
            add(*it);
        }
    }
    return snapshot;
}

void CodeMenu::pollSources(Clock::time_point now) {
    if (projectRoot_.empty()) {
        return;
    }
    using namespace std::chrono_literals;
    if (now - lastScan_ >= 500ms) {
        STOK_PROFILE_ZONE("code watch sources");
        lastScan_ = now;
        Snapshot snapshot = takeSnapshot();
        if (snapshot != sources_) {
            sources_ = std::move(snapshot);
            if (autoBuild_) {
                sourcesDirty_ = true;
                lastChange_ = now;
            }
        }
    }
    if (sourcesDirty_ && now - lastChange_ >= 700ms && !build_.running()) {
        sourcesDirty_ = false;
        startAutoBuild(nullptr);
    }
}

bool CodeMenu::startAutoBuild(std::string *error) {
    ++autoBuilds_;
    return startBuild(error);
}

void CodeMenu::poll() {
    build_.poll();
    if (buildWasRunning_ && !build_.running()) {
        buildWasRunning_ = false;
        const bool ok = build_.lastExitCode() == 0;
        if (ok) {
            buildSucceeded_ = true;
        } else {
            ++buildFailures_;
        }
        if (notify_) {
            notify_(ok ? "Build finished." : "Build failed (exit code " + std::to_string(build_.lastExitCode()) + "): double-click an error in the Console",
                    !ok);
        }
    }
}

bool CodeMenu::takeBuildSucceeded() {
    const bool value = buildSucceeded_;
    buildSucceeded_ = false;
    return value;
}

void CodeMenu::handleShortcuts() {
    if (!projectRoot_.empty() && !ImGui::GetIO().WantTextInput && ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_B, ImGuiInputFlags_RouteGlobal)) {
        startBuild(nullptr);
    }
}

void CodeMenu::drawMenu() {
    handleShortcuts();
    if (!ImGui::BeginMenu("Code", !projectRoot_.empty())) {
        return;
    }
    if (ImGui::MenuItem("New Component...")) {
        wantComponentWindow_ = true;
        componentError_.clear();
    }
    if (ImGui::MenuItem("Build Code", "Ctrl+B", false, !build_.running())) {
        startBuild(nullptr);
    }
    if (ImGui::MenuItem("Open Code Folder")) {
        openCodeFolder();
    }
    ImGui::EndMenu();
}

void CodeMenu::drawWindows() {
    if (wantComponentWindow_) {
        ImGui::OpenPopup("New Component");
        wantComponentWindow_ = false;
        componentName_[0] = '\0';
        rows_.clear();
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("New Component", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    ImGui::TextUnformatted("Name (a C++ name, e.g. Door):");
    ImGui::SetNextItemWidth(300.0f);
    if (ImGui::IsWindowAppearing()) {
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::InputText("##componentname", componentName_, sizeof(componentName_));
    ImGui::Spacing();
    ImGui::TextUnformatted("Fields (shown in the Inspector):");
    int remove = -1;
    for (size_t i = 0; i < rows_.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetNextItemWidth(180.0f);
        ImGui::InputText("##fieldname", rows_[i].name, sizeof(rows_[i].name));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90.0f);
        ImGui::Combo("##fieldkind", &rows_[i].kind, KIND_NAMES, 5);
        ImGui::SameLine();
        if (ImGui::SmallButton("X")) {
            remove = static_cast<int>(i);
        }
        ImGui::PopID();
    }
    if (remove >= 0) {
        rows_.erase(rows_.begin() + remove);
    }
    if (ImGui::SmallButton("+ Field")) {
        rows_.emplace_back();
    }
    if (!componentError_.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.45f, 1.0f), "%s", componentError_.c_str());
    }
    ImGui::Spacing();
    if (ImGui::Button("Create", ImVec2(100, 0))) {
        std::vector<ComponentField> fields;
        for (const FieldRow &row : rows_) {
            fields.push_back({row.name, static_cast<FieldKind>(row.kind)});
        }
        std::string error;
        if (createComponent(componentName_, fields, &error)) {
            ImGui::CloseCurrentPopup();
        } else {
            componentError_ = error;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void CodeMenu::publishStats(FrameStats &stats) const {
    stats.setCounter("editor.code.builds", builds_);
    stats.setCounter("editor.code.auto_builds", autoBuilds_);
    stats.setCounter("editor.code.build_failures", buildFailures_);
    stats.setCounter("editor.code.components_created", componentsCreated_);
    build_.publishStats(stats);
}

} // namespace stok::editor
