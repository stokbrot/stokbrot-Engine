#include "stok/runtime/ui_runtime.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/image.hpp"
#include "stok/core/localization.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/platform/input.hpp"

#include <RmlUi/Core.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

STOK_DEFINE_LOG_CATEGORY(Ui, "ui")

namespace stok {

namespace fs = std::filesystem;

namespace {

bool g_instanceAlive = false; // RmlUi is global

constexpr const char *UI_FOLDER = "project://ui";
constexpr int RELOAD_CHECK_EVERY = 10; // updates

std::string escapeRml(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out += c; break;
        }
    }
    return out;
}

bool hasExtension(const std::string &name, std::string_view extension) {
    if (name.size() < extension.size()) {
        return false;
    }
    return std::equal(extension.rbegin(), extension.rend(), name.rbegin(),
                      [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
}

uint8_t unpremultiply(uint8_t channel, uint8_t alpha) {
    if (alpha == 0 || alpha == 255) {
        return alpha == 0 ? 0 : channel;
    }
    return static_cast<uint8_t>(std::min(255, (channel * 255 + alpha / 2) / alpha));
}

Rml::Input::KeyIdentifier toRmlKey(Key key) {
    using namespace Rml::Input;
    const int index = static_cast<int>(key);
    const int a = static_cast<int>(Key::A);
    const int d0 = static_cast<int>(Key::Digit0);
    if (index >= a && index < a + 26) {
        return static_cast<KeyIdentifier>(KI_A + (index - a));
    }
    if (index >= d0 && index < d0 + 10) {
        return static_cast<KeyIdentifier>(KI_0 + (index - d0));
    }
    switch (key) {
    case Key::Space: return KI_SPACE;
    case Key::Enter: return KI_RETURN;
    case Key::KeypadEnter: return KI_NUMPADENTER;
    case Key::Escape: return KI_ESCAPE;
    case Key::Tab: return KI_TAB;
    case Key::Backspace: return KI_BACK;
    case Key::Delete: return KI_DELETE;
    case Key::Home: return KI_HOME;
    case Key::End: return KI_END;
    case Key::PageUp: return KI_PRIOR;
    case Key::PageDown: return KI_NEXT;
    case Key::Left: return KI_LEFT;
    case Key::Right: return KI_RIGHT;
    case Key::Up: return KI_UP;
    case Key::Down: return KI_DOWN;
    default: return KI_UNKNOWN;
    }
}

// What RmlUi asks of the program, in the order of the headers.
class FileBridge final : public Rml::FileInterface {
  public:
    explicit FileBridge(Vfs &vfs) : vfs_(vfs) {}
    Localization *localization = nullptr; // Task 13.8: {{tr:key}} in every .rml file read


    Rml::FileHandle Open(const Rml::String &path) override {
        std::string error;
        std::optional<std::vector<uint8_t>> bytes = vfs_.readFile(path, &error);
        if (!bytes) {
            return 0;
        }
        if (localization != nullptr && path.size() > 4 && path.ends_with(".rml")) {
            const std::string text = localization->substitute(std::string_view(reinterpret_cast<const char *>(bytes->data()), bytes->size()));
            bytes->assign(text.begin(), text.end());
        }
        files_.emplace(++next_, Open_{std::move(*bytes), 0});
        return next_;
    }
    void Close(Rml::FileHandle file) override { files_.erase(file); }
    size_t Read(void *buffer, size_t size, Rml::FileHandle file) override {
        Open_ &f = files_.at(file);
        const size_t n = std::min(size, f.bytes.size() - f.position);
        std::memcpy(buffer, f.bytes.data() + f.position, n);
        f.position += n;
        return n;
    }
    bool Seek(Rml::FileHandle file, long offset, int origin) override {
        Open_ &f = files_.at(file);
        long base = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? static_cast<long>(f.position) : static_cast<long>(f.bytes.size());
        const long target = base + offset;
        if (target < 0 || target > static_cast<long>(f.bytes.size())) {
            return false;
        }
        f.position = static_cast<size_t>(target);
        return true;
    }
    size_t Tell(Rml::FileHandle file) override { return files_.at(file).position; }
    size_t Length(Rml::FileHandle file) override { return files_.at(file).bytes.size(); }

  private:
    struct Open_ {
        std::vector<uint8_t> bytes;
        size_t position;
    };
    Vfs &vfs_;
    std::unordered_map<Rml::FileHandle, Open_> files_;
    Rml::FileHandle next_ = 0;
};

} // namespace

struct UiRuntime::Impl final : public Rml::SystemInterface, public Rml::RenderInterface {
    Impl(Renderer &r, Vfs &v) : renderer(r), vfs(v), files(v) {}

    Renderer &renderer;
    Vfs &vfs;
    FileBridge files;
    Rml::Context *context = nullptr;
    bool initialised = false;
    uint64_t localizationRevision = 0;
    double clock = 0.0;
    float scale = 0.0f;
    uint32_t contextWidth = 0;
    uint32_t contextHeight = 0;
    UiLayer layer;
    UiRuntimeStats stats;

    // --- documents ---
    struct Document {
        Rml::ElementDocument *document = nullptr;
        bool shown = false;
    };
    std::map<std::string, Document, std::less<>> documents;
    struct Value {
        bool isText = true;
        std::string text;
        float fraction = 0.0f;
    };
    std::map<std::string, std::map<std::string, Value>, std::less<>> values; // document -> element id -> value
    std::unordered_set<std::string> warnedMissing;
    // a click on an element (or inside one) with a data-event attribute queues that attribute's text (Task 9.6)
    struct ClickListener : Rml::EventListener {
        std::vector<std::string> *queue = nullptr;
        int64_t *count = nullptr;
        void ProcessEvent(Rml::Event &event) override {
            for (Rml::Element *element = event.GetTargetElement(); element != nullptr; element = element->GetParentNode()) {
                if (element->HasAttribute("data-event")) {
                    queue->push_back(element->GetAttribute<Rml::String>("data-event", ""));
                    ++*count;
                    return;
                }
            }
        }
    };
    std::vector<std::string> events;
    ClickListener clickListener;
    std::map<fs::path, fs::file_time_type> watched;
    int sinceReloadCheck = 0;

    // --- render interface state ---
    struct Geometry {
        std::vector<UiLayerVertex> vertices;
        std::vector<int> indices;
    };
    std::unordered_map<Rml::CompiledGeometryHandle, Geometry> geometries;
    Rml::CompiledGeometryHandle nextGeometry = 0;
    std::unordered_map<Rml::TextureHandle, TextureHandle> textures;
    Rml::TextureHandle nextTexture = 0;
    bool scissorOn = false;
    Rml::Rectanglei scissor;

    // ---------------------------------------------------------------------------------------------------------------- SystemInterface
    double GetElapsedTime() override { return clock; }
    bool LogMessage(Rml::Log::Type type, const Rml::String &message) override {
        switch (type) {
        case Rml::Log::LT_ERROR:
        case Rml::Log::LT_ASSERT: STOK_LOG_ERROR(Ui, "{}", message); break;
        case Rml::Log::LT_WARNING: STOK_LOG_WARN(Ui, "{}", message); break;
        default: STOK_LOG_DEBUG(Ui, "{}", message); break;
        }
        return true;
    }
    void JoinPath(Rml::String &translated, const Rml::String &documentPath, const Rml::String &path) override {
        if (path.find("://") != std::string::npos) {
            translated = path;
            return;
        }
        const size_t slash = documentPath.find_last_of('/');
        translated = (slash == std::string::npos ? std::string() : documentPath.substr(0, slash + 1)) + path;
    }

    // ---------------------------------------------------------------------------------------------------------------- RenderInterface
    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices) override {
        Geometry g;
        g.vertices.reserve(vertices.size());
        for (const Rml::Vertex &v : vertices) {
            UiLayerVertex out;
            out.x = v.position.x;
            out.y = v.position.y;
            out.u = v.tex_coord.x;
            out.v = v.tex_coord.y;
            const uint8_t a = v.colour.alpha;
            out.rgba = static_cast<uint32_t>(unpremultiply(v.colour.red, a)) | (static_cast<uint32_t>(unpremultiply(v.colour.green, a)) << 8) |
                       (static_cast<uint32_t>(unpremultiply(v.colour.blue, a)) << 16) | (static_cast<uint32_t>(a) << 24);
            g.vertices.push_back(out);
        }
        g.indices.assign(indices.begin(), indices.end());
        geometries.emplace(++nextGeometry, std::move(g));
        return nextGeometry;
    }
    void RenderGeometry(Rml::CompiledGeometryHandle handle, Rml::Vector2f translation, Rml::TextureHandle texture) override {
        const auto it = geometries.find(handle);
        if (it == geometries.end() || it->second.indices.empty()) {
            return;
        }
        const Geometry &g = it->second;
        TextureHandle tex;
        if (texture != 0) {
            const auto t = textures.find(texture);
            if (t != textures.end()) {
                tex = t->second;
            }
        }
        const uint32_t base = static_cast<uint32_t>(layer.vertices.size());
        for (UiLayerVertex v : g.vertices) {
            v.x += translation.x;
            v.y += translation.y;
            layer.vertices.push_back(v);
        }
        const uint32_t first = static_cast<uint32_t>(layer.indices.size());
        for (const int index : g.indices) {
            layer.indices.push_back(base + static_cast<uint32_t>(index));
        }
        const uint32_t count = static_cast<uint32_t>(g.indices.size());
        const int32_t sx = scissorOn ? static_cast<int32_t>(scissor.Left()) : 0;
        const int32_t sy = scissorOn ? static_cast<int32_t>(scissor.Top()) : 0;
        const int32_t sw = scissorOn ? static_cast<int32_t>(scissor.Width()) : 0;
        const int32_t sh = scissorOn ? static_cast<int32_t>(scissor.Height()) : 0;
        if (!layer.batches.empty()) {
            UiLayerBatch &last = layer.batches.back();
            if (last.texture == tex && last.scissor == scissorOn && last.scissorX == sx && last.scissorY == sy && last.scissorWidth == sw &&
                last.scissorHeight == sh) {
                last.indexCount += count;
                return;
            }
        }
        UiLayerBatch batch;
        batch.firstIndex = first;
        batch.indexCount = count;
        batch.texture = tex;
        batch.scissor = scissorOn;
        batch.scissorX = sx;
        batch.scissorY = sy;
        batch.scissorWidth = sw;
        batch.scissorHeight = sh;
        layer.batches.push_back(batch);
    }
    void ReleaseGeometry(Rml::CompiledGeometryHandle handle) override { geometries.erase(handle); }

    Rml::TextureHandle addTexture(const TextureData &data, const std::string &name) {
        std::string error;
        const TextureHandle handle = renderer.createTexture(data, name, &error);
        if (handle.isNull()) {
            STOK_LOG_ERROR(Ui, "texture {}: {}", name, error);
            ++stats.failures;
            return 0;
        }
        textures.emplace(++nextTexture, handle);
        return nextTexture;
    }
    Rml::TextureHandle LoadTexture(Rml::Vector2i &dimensions, const Rml::String &source) override {
        std::string error;
        const std::optional<std::vector<uint8_t>> bytes = vfs.readFile(source, &error);
        std::optional<ImageRgba8> image;
        if (bytes) {
            image = decodePng(*bytes, &error);
        }
        if (!image) {
            STOK_LOG_WARN(Ui, "image {}: {}", source, error);
            ++stats.failures;
            return 0;
        }
        TextureData data;
        data.width = image->width;
        data.height = image->height;
        data.format = GpuFormat::Rgba8Srgb;
        data.generateMips = false;
        data.pixels = std::move(image->pixels);
        dimensions = {static_cast<int>(data.width), static_cast<int>(data.height)};
        return addTexture(data, source);
    }
    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i dimensions) override {
        TextureData data;
        data.width = static_cast<uint32_t>(dimensions.x);
        data.height = static_cast<uint32_t>(dimensions.y);
        data.format = GpuFormat::Rgba8Unorm;
        data.generateMips = false;
        data.pixels.assign(source.begin(), source.end());
        for (size_t i = 0; i + 3 < data.pixels.size(); i += 4) { // premultiplied -> straight
            const uint8_t a = data.pixels[i + 3];
            for (size_t c = 0; c < 3; ++c) {
                data.pixels[i + c] = unpremultiply(data.pixels[i + c], a);
            }
        }
        return addTexture(data, "ui.generated");
    }
    void ReleaseTexture(Rml::TextureHandle texture) override {
        const auto it = textures.find(texture);
        if (it != textures.end()) {
            renderer.destroyTexture(it->second);
            textures.erase(it);
        }
    }
    void EnableScissorRegion(bool enable) override { scissorOn = enable; }
    void SetScissorRegion(Rml::Rectanglei region) override { scissor = region; }

    // ---------------------------------------------------------------------------------------------------------------- documents
    std::string pathOf(std::string_view name) const { return std::format("{}/{}.rml", UI_FOLDER, name); }

    fs::path diskFolder() const {
        std::string error;
        const std::optional<fs::path> path = vfs.resolveToDisk(UI_FOLDER, false, &error);
        return path ? *path : fs::path();
    }
    void scan(std::map<fs::path, fs::file_time_type> *out) const {
        const fs::path folder = diskFolder();
        std::error_code ec;
        if (folder.empty() || !fs::is_directory(folder, ec)) {
            return;
        }
        for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code fileEc;
            if (it->is_regular_file(fileEc)) {
                (*out)[it->path()] = it->last_write_time(fileEc);
            }
        }
    }

    void applyValues(const std::string &name, Rml::ElementDocument *document) {
        const auto it = values.find(name);
        if (it == values.end()) {
            return;
        }
        for (const auto &[id, value] : it->second) {
            Rml::Element *element = document->GetElementById(id);
            if (element == nullptr) {
                const std::string key = name + "#" + id;
                if (warnedMissing.insert(key).second) {
                    STOK_LOG_WARN(Ui, "document '{}' has no element with id '{}'", name, id);
                }
                ++stats.missingElements;
                continue;
            }
            if (value.isText) {
                element->SetInnerRML(escapeRml(value.text));
            } else {
                element->SetProperty("width", std::format("{:.2f}%", value.fraction * 100.0f));
            }
        }
    }

    // Loads (or reloads) a document; the old one stays when the new one does not parse.
    bool load(const std::string &name) {
        Rml::ElementDocument *fresh = context->LoadDocument(pathOf(name));
        if (fresh == nullptr) {
            ++stats.failures;
            STOK_LOG_WARN(Ui, "cannot load document {}", pathOf(name));
            return false;
        }
        Document &slot = documents[name];
        const bool wasShown = slot.shown;
        if (slot.document != nullptr) {
            context->UnloadDocument(slot.document);
        }
        slot.document = fresh;
    fresh->AddEventListener("click", &clickListener);
        applyValues(name, fresh);
        if (wasShown) {
            fresh->Show();
        }
        return true;
    }

    void checkReload() {
        std::map<fs::path, fs::file_time_type> now;
        scan(&now);
        if (now == watched) {
            return;
        }
        watched = std::move(now);
        reloadDocuments();
        ++stats.reloads;
        STOK_LOG_INFO(Ui, "documents reloaded after a change in {}", UI_FOLDER);
    }

    void reloadDocuments() {
        STOK_PROFILE_ZONE("ui reload");
        Rml::Factory::ClearStyleSheetCache();
        Rml::Factory::ClearTemplateCache();
        Rml::ReleaseTextures();
        for (auto &[name, document] : documents) {
            if (document.document != nullptr) {
                load(name);
            }
        }
    }

    Rml::ElementDocument *documentOf(std::string_view name) const {
        const auto it = documents.find(name);
        return it == documents.end() ? nullptr : it->second.document;
    }
};

void registerUiCVars(CVarRegistry &registry) {
    if (registry.exists("ui.scale")) {
        return;
    }
    registry.add<double>("ui.scale", 0.0, "Size of the game UI: pixels per authored pixel (the documents are made for 1280x720); 0 = render height / 720 (Task 9.5)",
                         CVAR_SAVED, [](const CVarValue &value) -> std::string {
                             const double v = std::get<double>(value);
                             return (v >= 0.0 && v <= 8.0) ? std::string() : "must be between 0 and 8";
                         });
}

UiRuntime::UiRuntime() = default;

std::unique_ptr<UiRuntime> UiRuntime::create(Renderer &renderer, Vfs &vfs, std::string *error) {
    const auto fail = [&](const std::string &message) -> std::unique_ptr<UiRuntime> {
        if (error != nullptr) {
            *error = message;
        }
        return nullptr;
    };
    if (g_instanceAlive) {
        return fail("another UiRuntime exists (RmlUi is a process-wide singleton)");
    }
    std::unique_ptr<UiRuntime> runtime(new UiRuntime());
    runtime->impl_ = std::make_unique<Impl>(renderer, vfs);
    Impl &impl = *runtime->impl_;
    Rml::SetSystemInterface(&impl);
    Rml::SetRenderInterface(&impl);
    Rml::SetFileInterface(&impl.files);
    if (!Rml::Initialise()) {
        return fail("Rml::Initialise failed");
    }
    g_instanceAlive = true; // from here on the destructor shuts RmlUi down
    impl.initialised = true;
    impl.contextWidth = std::max(renderer.width(), 1u);
    impl.contextHeight = std::max(renderer.height(), 1u);
    impl.context = Rml::CreateContext("stok", {static_cast<int>(impl.contextWidth), static_cast<int>(impl.contextHeight)});
    if (impl.context == nullptr) {
        return fail("Rml::CreateContext failed");
    }
    impl.context->SetDensityIndependentPixelRatio(static_cast<float>(impl.contextHeight) / 720.0f);
    impl.clickListener.queue = &impl.events;
    impl.clickListener.count = &impl.stats.events;
    std::string listError;
    // The engine ships a default font; a project font in project://ui/fonts is loaded after it.
    for (const std::string folder : {std::string("engine://ui/fonts"), std::string(UI_FOLDER) + "/fonts"}) {
        const auto fonts = vfs.listDirectory(folder, &listError);
        if (!fonts) {
            continue;
        }
        for (const VfsEntry &entry : *fonts) {
            if (!entry.isDirectory && (hasExtension(entry.name, ".ttf") || hasExtension(entry.name, ".otf"))) {
                const std::string path = folder + "/" + entry.name;
                if (Rml::LoadFontFace(path)) {
                    STOK_LOG_INFO(Ui, "font {}", path);
                } else {
                    ++impl.stats.failures;
                    STOK_LOG_WARN(Ui, "cannot load font {}", path);
                }
            }
        }
    }
    impl.scan(&impl.watched);
    return runtime;
}

UiRuntime::~UiRuntime() {
    if (impl_ && impl_->initialised) {
        Rml::Shutdown(); // releases geometry and textures through the interface, so the renderer must still be alive
        g_instanceAlive = false;
    }
}

void UiRuntime::setScale(float scale) { impl_->scale = std::max(scale, 0.0f); }

void UiRuntime::setLocalization(Localization *localization) {
    impl_->files.localization = localization;
    impl_->localizationRevision = localization != nullptr ? localization->revision() : 0;
    impl_->reloadDocuments();
}

bool UiRuntime::show(std::string_view document) {
    const std::string name(document);
    Impl &impl = *impl_;
    if (impl.documentOf(name) == nullptr && !impl.load(name)) {
        return false;
    }
    Impl::Document &slot = impl.documents[name];
    if (!slot.shown) {
        slot.shown = true;
        slot.document->Show();
    }
    return true;
}

void UiRuntime::hide(std::string_view document) {
    const auto it = impl_->documents.find(document);
    if (it == impl_->documents.end()) {
        return;
    }
    it->second.shown = false;
    if (it->second.document != nullptr) {
        it->second.document->Hide();
    }
}

bool UiRuntime::isShown(std::string_view document) const {
    const auto it = impl_->documents.find(document);
    return it != impl_->documents.end() && it->second.shown;
}

void UiRuntime::setText(std::string_view document, std::string_view elementId, std::string_view text) {
    Impl &impl = *impl_;
    Impl::Value &value = impl.values[std::string(document)][std::string(elementId)];
    value.isText = true;
    value.text = std::string(text);
    ++impl.stats.valuesSet;
    if (Rml::ElementDocument *doc = impl.documentOf(document)) {
        if (Rml::Element *element = doc->GetElementById(std::string(elementId))) {
            element->SetInnerRML(escapeRml(text));
        }
    }
}

void UiRuntime::setValue(std::string_view document, std::string_view elementId, float fraction) {
    Impl &impl = *impl_;
    Impl::Value &value = impl.values[std::string(document)][std::string(elementId)];
    value.isText = false;
    value.fraction = std::isfinite(fraction) ? std::clamp(fraction, 0.0f, 1.0f) : 0.0f;
    ++impl.stats.valuesSet;
    if (Rml::ElementDocument *doc = impl.documentOf(document)) {
        if (Rml::Element *element = doc->GetElementById(std::string(elementId))) {
            element->SetProperty("width", std::format("{:.2f}%", value.fraction * 100.0f));
        }
    }
}

void UiRuntime::update(const InputState *input, float pointerScale, double dt) {
    STOK_PROFILE_ZONE("UiRuntime::update");
    Impl &impl = *impl_;
    impl.clock += dt;
    if (impl.files.localization != nullptr && impl.files.localization->revision() != impl.localizationRevision) { // Task 13.8: a language change
        impl.localizationRevision = impl.files.localization->revision();
        impl.reloadDocuments();
    }
    if (++impl.sinceReloadCheck >= RELOAD_CHECK_EVERY) {
        impl.sinceReloadCheck = 0;
        impl.checkReload();
    }
    const uint32_t width = std::max(impl.renderer.width(), 1u);
    const uint32_t height = std::max(impl.renderer.height(), 1u);
    if (width != impl.contextWidth || height != impl.contextHeight) {
        impl.contextWidth = width;
        impl.contextHeight = height;
        impl.context->SetDimensions({static_cast<int>(width), static_cast<int>(height)});
    }
    impl.context->SetDensityIndependentPixelRatio(impl.scale > 0.0f ? impl.scale : static_cast<float>(height) / 720.0f);

    if (input != nullptr) {
        STOK_PROFILE_ZONE("ui input");
        int modifiers = 0;
        if (input->down(Key::LeftCtrl) || input->down(Key::RightCtrl)) {
            modifiers |= Rml::Input::KM_CTRL;
        }
        if (input->down(Key::LeftShift) || input->down(Key::RightShift)) {
            modifiers |= Rml::Input::KM_SHIFT;
        }
        if (input->down(Key::LeftAlt) || input->down(Key::RightAlt)) {
            modifiers |= Rml::Input::KM_ALT;
        }
        impl.context->ProcessMouseMove(static_cast<int>(std::lround(input->mouseX() * pointerScale)),
                                       static_cast<int>(std::lround(input->mouseY() * pointerScale)), modifiers);
        const MouseButton buttons[] = {MouseButton::Left, MouseButton::Right, MouseButton::Middle}; // RmlUi: 0 left, 1 right, 2 middle
        for (int i = 0; i < 3; ++i) {
            const MouseButton button = buttons[i];
            if (input->pressed(button)) {
                impl.context->ProcessMouseButtonDown(i, modifiers);
            }
            if (input->released(button)) {
                impl.context->ProcessMouseButtonUp(i, modifiers);
            }
        }
        if (input->wheelY() != 0.0f) {
            impl.context->ProcessMouseWheel(-input->wheelY(), modifiers); // RmlUi: down is positive
        }
        for (int i = 0; i < KEY_COUNT; ++i) {
            const Key key = static_cast<Key>(i);
            const Rml::Input::KeyIdentifier mapped = toRmlKey(key);
            if (mapped == Rml::Input::KI_UNKNOWN) {
                continue;
            }
            if (input->pressed(key)) {
                impl.context->ProcessKeyDown(mapped, modifiers);
            }
            if (input->released(key)) {
                impl.context->ProcessKeyUp(mapped, modifiers);
            }
        }
        if (!input->textInput().empty()) {
            impl.context->ProcessTextInput(Rml::String(input->textInput()));
        }
    }

    {
        STOK_PROFILE_ZONE("ui layout");
        impl.context->Update();
    }
    impl.layer.clear();
    impl.scissorOn = false;
    {
        STOK_PROFILE_ZONE("ui render");
        impl.context->Render();
    }
    impl.stats.draws = static_cast<int64_t>(impl.layer.batches.size());
    impl.stats.vertices = static_cast<int64_t>(impl.layer.vertices.size());
}

std::vector<std::string> UiRuntime::takeEvents() { return std::exchange(impl_->events, {}); }

const UiLayer &UiRuntime::layer() const { return impl_->layer; }

std::string UiRuntime::hoveredElementId() const {
    const Rml::Element *element = impl_->context->GetHoverElement();
    return element == nullptr ? std::string() : element->GetId();
}

std::string UiRuntime::textOf(std::string_view document, std::string_view elementId) const {
    Rml::ElementDocument *doc = impl_->documentOf(document);
    Rml::Element *element = doc ? doc->GetElementById(std::string(elementId)) : nullptr;
    return element == nullptr ? std::string() : element->GetInnerRML();
}

UiRuntimeStats UiRuntime::stats() const {
    UiRuntimeStats s = impl_->stats;
    s.documents = 0;
    s.shown = 0;
    for (const auto &[name, document] : impl_->documents) {
        s.documents += document.document != nullptr ? 1 : 0;
        s.shown += document.shown ? 1 : 0;
    }
    s.textures = static_cast<int64_t>(impl_->textures.size());
    return s;
}

void UiRuntime::publishStats(FrameStats &out) const {
    const UiRuntimeStats s = stats();
    out.setCounter("ui.documents", s.documents);
    out.setCounter("ui.shown", s.shown);
    out.setCounter("ui.draws", s.draws);
    out.setCounter("ui.vertices", s.vertices);
    out.setCounter("ui.textures", s.textures);
    out.setCounter("ui.reloads", s.reloads);
    out.setCounter("ui.failures", s.failures);
    out.setCounter("ui.valuesSet", s.valuesSet);
    out.setCounter("ui.missingElements", s.missingElements);
    out.setCounter("ui.events", s.events);
}

} // namespace stok
