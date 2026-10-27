#pragma once

#include "stok/game/gameplay.hpp"

#include <map>
#include <string>
#include <vector>

namespace stok {
class FrameStats;
}

namespace stok::editor {

// The game's UI during Play (decision 108). The editor's renderer has no RmlUi layer, so the
// facade's UI calls (uiShow, uiHide, uiSetText, uiSetValue) are recorded here and drawn as plain
// ImGui boxes over the Viewport: one box per shown document that has text, with the text of its
// elements in the order they were first set and a bar for every value. "prompt" and "hint"
// documents sit at the bottom centre, the rest at the top centre. It is an approximation of the
// game's look, enough to see "Press E to open the door" and a popup message.
//
//   gameplay.setUiBackend(overlay.backend());   // once
//   overlay.clear();                            // at Play and Stop
//   overlay.draw();                             // inside the Viewport panel's ImGui window, every
//   frame
class GameOverlay {
public:
    game::Gameplay::UiBackend backend();
    void clear();
    void draw();
    // editor.overlay.calls (calls recorded since start), editor.overlay.documents (documents shown
    // now)
    void publishStats(FrameStats &stats) const;

    // What is shown now: "document/element=text" sorted, for tests and the log
    std::vector<std::string> describe() const;

private:
    struct Document {
        bool shown = false;
        std::vector<std::string> order; // element ids in the order they were first set
        std::map<std::string, std::string> texts;
        std::map<std::string, float> values;
    };
    std::map<std::string, Document> documents_;
    long long calls_ = 0;
};

} // namespace stok::editor
