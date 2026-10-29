#pragma once

#include "stok/core/cvar.hpp"
#include "stok/core/export.hpp"
#include "stok/core/vfs.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/ui_layer.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// Game UI with RmlUi (Task 9.5, decision 071): HTML/CSS-like documents in project://ui, drawn by the renderer's `ui_rml` pass.
//
//   registerUiCVars(cvars);                                     // ui.scale
//   Renderer::create(device, {.vfs = &vfs, .uiLayer = true, ...});
//   auto ui = UiRuntime::create(*renderer, vfs, &error);        // loads every .ttf/.otf in project://ui/fonts
//   ui->show("hud");                                            // project://ui/hud.rml; a missing or broken document is false and a warning
//   ui->setText("hud", "ammo", "12 / 30");                      // the element with id="ammo": its text
//   ui->setValue("hud", "health_fill", 0.75f);                  // a bar: the element's width becomes 75%
//   ui->update(&inputState, pointerScale, dt);                  // every frame: hot reload, input, layout, geometry
//   view.uiLayer = &ui->layer();                                // RenderView: valid until renderFrame returns
//
// Documents are named without folder and extension. Values set with setText/setValue are remembered per document and element: they are
// applied again after a hot reload and when a document is shown later, so a game may set them before the document exists. RmlUi's
// colours and generated textures are premultiplied; this layer hands the renderer straight alpha (the UI pipeline blends SRC_ALPHA).
// Images in documents are PNG files read through the Vfs (sRGB). RmlUi is a process-wide singleton: one UiRuntime at a time.
//
// Hot reload: every few frames the files under project://ui are compared with their last write time; any change reloads the documents that are
// loaded (the shown state and the remembered values survive). A document that no longer parses stays as it was, with a warning.
//
// The size of the context follows the renderer target; `ui.scale` (0 = target height / 720) is RmlUi's density-independent pixel ratio, so a
// document authored for 1280x720 fills any resolution.
namespace stok {

class FrameStats;
class Localization;
class InputState;

STOK_API void registerUiCVars(CVarRegistry &registry); // once; a second call does nothing

struct UiRuntimeStats {
    int64_t documents = 0;    // loaded
    int64_t shown = 0;
    int64_t draws = 0;        // batches handed to the renderer in the last update
    int64_t vertices = 0;
    int64_t textures = 0;     // live (fonts and images)
    int64_t reloads = 0;      // hot reloads done
    int64_t failures = 0;     // documents or images that did not load
    int64_t valuesSet = 0;    // setText/setValue calls that reached an element or were remembered
    int64_t missingElements = 0; // a remembered value whose element id does not exist in the document
    int64_t events = 0;       // clicks on data-event elements
};

class STOK_API UiRuntime {
  public:
    // `renderer` and `vfs` must outlive the runtime. Null (reason in `error`) when RmlUi cannot start or another UiRuntime exists.
    static std::unique_ptr<UiRuntime> create(Renderer &renderer, Vfs &vfs, std::string *error);
    ~UiRuntime();
    UiRuntime(const UiRuntime &) = delete;
    UiRuntime &operator=(const UiRuntime &) = delete;

    void setScale(float scale); // 0 = target height / 720
    // Task 13.8: `{{tr:key}}` in the .rml files is replaced by the text of the language; the documents reload when its revision() changes.
    // Null = no substitution. The object must outlive the runtime (or be reset to null first).
    void setLocalization(Localization *localization);
    bool show(std::string_view document);
    void hide(std::string_view document);
    bool isShown(std::string_view document) const;
    void setText(std::string_view document, std::string_view elementId, std::string_view text);
    void setValue(std::string_view document, std::string_view elementId, float fraction); // clamped to 0..1

    // `input` may be null (nothing reaches the documents). `pointerScale` turns window units into target pixels like feedUiInput.
    // `dt` is simulation time for transitions; it is also what RmlUi's clock reports, so a fixed dt gives the same pixels every run.
    void update(const InputState *input, float pointerScale, double dt);

    const UiLayer &layer() const;
    // Task 9.6: a click on an element with a `data-event="name"` attribute (or inside one) queues "name". The game drains the queue once per
    // frame (the façade's uiEvents); a menu button is `<button data-event="start">Start</button>`.
    std::vector<std::string> takeEvents();
    // Id of the element under the pointer ("" when none or it has no id); for tests and menus.
    std::string hoveredElementId() const;
    // The text (inner RML stripped to the plain text RmlUi keeps) of an element, "" when the document or element is missing.
    std::string textOf(std::string_view document, std::string_view elementId) const;

    UiRuntimeStats stats() const;
    // ui.documents, ui.shown, ui.draws, ui.vertices, ui.textures, ui.reloads, ui.failures, ui.valuesSet, ui.missingElements, ui.events.
    void publishStats(FrameStats &out) const;

  private:
    UiRuntime();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace stok
