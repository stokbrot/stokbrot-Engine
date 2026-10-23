// Task 9.5: the game UI. A UiRuntime on a real offscreen renderer reads documents from a temp project://ui folder and produces the geometry the
// renderer's ui_rml pass draws; the pixels of the HUD are covered by tests/golden/hud_golden.py.
#include "stok/core/frame_stats.hpp"
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/platform/input.hpp"
#include "stok/render/renderer.hpp"
#include "stok/runtime/ui_runtime.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

namespace {

using namespace stok;
namespace fs = std::filesystem;

struct TempDir {
    fs::path path;
    TempDir() {
        static std::atomic<int> counter{0};
        path = fs::temp_directory_path() / ("stok_ui_rt_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

void writeText(const fs::path &path, const std::string &text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

const char *const PANEL_RML = R"(<rml><head><link type="text/rcss" href="panel.rcss"/></head><body>
<div id="bar"><div id="fill"></div></div>
<div id="label">hello</div>
<div id="button" data-event="press"><div id="inner"></div></div>
</body></rml>)";

// a 100 x 20 bar at the top left with a fill inside, a text element, and a 50 x 20 button at y = 60; no font is needed
const char *const PANEL_RCSS = R"(div { display: block; }
#bar { position: absolute; left: 0; top: 0; width: 100px; height: 20px; background-color: #202020; }
#fill { width: 100%; height: 20px; background-color: #ff0000; }
#label { position: absolute; left: 0; top: 40px; }
#button { position: absolute; left: 0; top: 60px; width: 50px; height: 20px; background-color: #00ff00; }
)";

struct Fixture {
    TempDir project;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;
    std::unique_ptr<UiRuntime> ui;

    Fixture() {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("project", project.path, 0, false, &error), error);
        writeText(project.path / "ui" / "panel.rml", PANEL_RML);
        writeText(project.path / "ui" / "panel.rcss", PANEL_RCSS);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = 200, .height = 100, .vfs = &vfs, .uiLayer = true}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
        ui = UiRuntime::create(*renderer, vfs, &error);
        REQUIRE_MESSAGE(ui != nullptr, error);
        ui->setScale(1.0f); // authored pixels = target pixels
    }
    ~Fixture() {
        ui.reset(); // before the renderer
        renderer.reset();
        device.reset();
    }

    float maxX() const {
        float x = 0.0f;
        for (const UiLayerVertex &v : ui->layer().vertices) {
            x = std::max(x, v.x);
        }
        return x;
    }
};

} // namespace

TEST_CASE("UiRuntime: a shown document produces geometry and counts") {
    Fixture f;
    CHECK(f.ui->show("panel"));
    f.ui->update(nullptr, 1.0f, 0.016);
    CHECK(f.ui->isShown("panel"));
    CHECK_FALSE(f.ui->layer().empty());
    CHECK(f.ui->layer().vertices.size() >= 12); // three coloured rectangles
    const UiRuntimeStats stats = f.ui->stats();
    CHECK(stats.documents == 1);
    CHECK(stats.shown == 1);
    CHECK(stats.draws > 0);
    FrameStats out;
    f.ui->publishStats(out);
}

TEST_CASE("UiRuntime: hide removes the geometry") {
    Fixture f;
    REQUIRE(f.ui->show("panel"));
    f.ui->update(nullptr, 1.0f, 0.016);
    f.ui->hide("panel");
    f.ui->update(nullptr, 1.0f, 0.016);
    CHECK(f.ui->layer().empty());
    CHECK_FALSE(f.ui->isShown("panel"));
}

TEST_CASE("UiRuntime: setValue narrows the bar and values set before the document exists are remembered") {
    Fixture f;
    f.ui->setValue("panel", "fill", 0.5f); // the document is not loaded yet
    f.ui->setText("panel", "label", "remembered");
    REQUIRE(f.ui->show("panel"));
    f.ui->update(nullptr, 1.0f, 0.016);
    CHECK(f.ui->textOf("panel", "label") == "remembered");
    CHECK(f.maxX() == doctest::Approx(100.0f)); // the dark bar is 100 wide, the fill is half of it
    f.ui->setValue("panel", "fill", 1.0f);
    f.ui->setText("panel", "label", "changed");
    f.ui->update(nullptr, 1.0f, 0.016);
    CHECK(f.ui->textOf("panel", "label") == "changed");
    CHECK(f.ui->stats().valuesSet >= 4);
    const size_t before = f.ui->layer().vertices.size();
    f.ui->setValue("panel", "fill", 0.0f); // zero width: no geometry for the fill
    f.ui->update(nullptr, 1.0f, 0.016);
    CHECK(f.ui->layer().vertices.size() < before);
}

TEST_CASE("UiRuntime: a missing document is refused with a failure count and the runtime keeps working") {
    Fixture f;
    CHECK_FALSE(f.ui->show("nope"));
    CHECK(f.ui->stats().failures == 1);
    CHECK(f.ui->textOf("nope", "x").empty());
    CHECK(f.ui->show("panel"));
}

TEST_CASE("UiRuntime: a value for an element that does not exist is counted") {
    Fixture f;
    f.ui->setText("panel", "ghost", "boo");
    REQUIRE(f.ui->show("panel"));
    f.ui->update(nullptr, 1.0f, 0.016);
    CHECK(f.ui->stats().missingElements >= 1);
}

TEST_CASE("UiRuntime: the pointer hovers the element under it") {
    Fixture f;
    REQUIRE(f.ui->show("panel"));
    InputState input;
    input.apply({.type = InputEventType::MouseMove, .hasPosition = true, .x = 10.0f, .y = 70.0f});
    f.ui->update(&input, 1.0f, 0.016);
    f.ui->update(&input, 1.0f, 0.016);
    CHECK(f.ui->hoveredElementId() == "button");
    input.apply({.type = InputEventType::MouseMove, .hasPosition = true, .x = 190.0f, .y = 90.0f});
    f.ui->update(&input, 1.0f, 0.016);
    f.ui->update(&input, 1.0f, 0.016);
    CHECK(f.ui->hoveredElementId() != "button"); // the body (or nothing)
    // the pointer scale turns window units into target pixels: 5 window units at scale 2 are 10 pixels
    input.apply({.type = InputEventType::MouseMove, .hasPosition = true, .x = 5.0f, .y = 35.0f});
    f.ui->update(&input, 2.0f, 0.016);
    CHECK(f.ui->hoveredElementId() == "button");
}

TEST_CASE("UiRuntime: a changed file is reloaded and the remembered values survive") {
    Fixture f;
    REQUIRE(f.ui->show("panel"));
    f.ui->setText("panel", "label", "kept");
    f.ui->update(nullptr, 1.0f, 0.016);
    const fs::path rml = f.project.path / "ui" / "panel.rml";
    writeText(rml, std::string(PANEL_RML) + "\n<!-- edited -->");
    fs::last_write_time(rml, fs::file_time_type::clock::now() + std::chrono::seconds(5));
    for (int i = 0; i < 40; ++i) {
        f.ui->update(nullptr, 1.0f, 0.016);
    }
    CHECK(f.ui->stats().reloads >= 1);
    CHECK(f.ui->isShown("panel"));
    CHECK(f.ui->textOf("panel", "label") == "kept");
    // a document that no longer loads (the file is gone) keeps the old one
    fs::remove(rml);
    for (int i = 0; i < 40; ++i) {
        f.ui->update(nullptr, 1.0f, 0.016);
    }
    CHECK(f.ui->isShown("panel"));
    CHECK_FALSE(f.ui->layer().empty());
}

TEST_CASE("UiRuntime: only one exists at a time") {
    Fixture f;
    std::string error;
    CHECK(UiRuntime::create(*f.renderer, f.vfs, &error) == nullptr);
    CHECK_FALSE(error.empty());
}

TEST_CASE("UiRuntime: a click on an element with data-event is reported once, also from a child") {
    Fixture f;
    REQUIRE(f.ui->show("panel"));
    InputState input;
    input.apply({.type = InputEventType::MouseMove, .hasPosition = true, .x = 10.0f, .y = 70.0f});
    f.ui->update(&input, 1.0f, 0.016);
    input.endFrame();
    CHECK(f.ui->takeEvents().empty()); // hovering is no click
    input.apply({.type = InputEventType::MouseButtonDown, .mouseButton = MouseButton::Left});
    f.ui->update(&input, 1.0f, 0.016);
    input.endFrame();
    input.apply({.type = InputEventType::MouseButtonUp, .mouseButton = MouseButton::Left});
    f.ui->update(&input, 1.0f, 0.016);
    input.endFrame();
    const std::vector<std::string> events = f.ui->takeEvents();
    REQUIRE(events.size() == 1);
    CHECK(events[0] == "press");
    CHECK(f.ui->takeEvents().empty()); // taken
    CHECK(f.ui->stats().events == 1);
    // a click on the plain body is no event
    input.apply({.type = InputEventType::MouseMove, .hasPosition = true, .x = 190.0f, .y = 90.0f});
    input.apply({.type = InputEventType::MouseButtonDown, .mouseButton = MouseButton::Left});
    f.ui->update(&input, 1.0f, 0.016);
    input.endFrame();
    input.apply({.type = InputEventType::MouseButtonUp, .mouseButton = MouseButton::Left});
    f.ui->update(&input, 1.0f, 0.016);
    CHECK(f.ui->takeEvents().empty());
}
