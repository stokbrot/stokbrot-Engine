#include "stok/core/cvar.hpp"

#include "stok/core/assert.hpp"
#include "stok/core/profile.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <sstream>

namespace stok {

struct CVarRegistry::Pending {
    std::vector<std::function<void(const CVarValue &)>> callbacks;
    CVarValue value;
};

namespace {

using detail::CVarEntry;

bool isValidName(std::string_view name) {
    // lowercase segments separated by single dots: r.vsync, input.mouse_sensitivity
    if (name.empty()) {
        return false;
    }
    bool segmentStart = true;
    for (const char c : name) {
        if (segmentStart) {
            if (!(c >= 'a' && c <= 'z')) {
                return false;
            }
            segmentStart = false;
        } else if (c == '.') {
            segmentStart = true;
        } else if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return !segmentStart; // must not end with a dot
}

std::string_view trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
        text.remove_suffix(1);
    }
    return text;
}

std::string lower(std::string_view text) {
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return result;
}

// Parses `text` as the given type. On failure returns false and says what was expected.
bool parseText(CVarType type, std::string_view text, CVarValue &out, std::string &error) {
    switch (type) {
    case CVarType::Bool: {
        const std::string word = lower(trim(text));
        if (word == "true" || word == "1" || word == "on" || word == "yes") {
            out = true;
            return true;
        }
        if (word == "false" || word == "0" || word == "off" || word == "no") {
            out = false;
            return true;
        }
        error = "expects a bool (true/false/1/0/on/off/yes/no), got '" + std::string(text) + "'";
        return false;
    }
    case CVarType::Int: {
        const std::string_view number = trim(text);
        int64_t value = 0;
        const auto [end, ec] = std::from_chars(number.data(), number.data() + number.size(), value);
        if (ec == std::errc{} && end == number.data() + number.size() && !number.empty()) {
            out = value;
            return true;
        }
        error = "expects an integer, got '" + std::string(text) + "'";
        return false;
    }
    case CVarType::Float: {
        const std::string_view number = trim(text);
        double value = 0.0;
        const auto [end, ec] = std::from_chars(number.data(), number.data() + number.size(), value);
        if (ec == std::errc{} && end == number.data() + number.size() && !number.empty()) {
            out = value;
            return true;
        }
        error = "expects a number, got '" + std::string(text) + "'";
        return false;
    }
    case CVarType::String:
        out = std::string(text);
        return true;
    }
    return false;
}

const CVarValue &effectiveValue(const CVarEntry &entry) {
    for (int i = CVAR_LAYER_COUNT - 1; i >= 0; --i) {
        if (entry.layers[i]) {
            return *entry.layers[i];
        }
    }
    return entry.defaultValue;
}

std::optional<CVarLayer> activeLayer(const CVarEntry &entry) {
    for (int i = CVAR_LAYER_COUNT - 1; i >= 0; --i) {
        if (entry.layers[i]) {
            return static_cast<CVarLayer>(i);
        }
    }
    return std::nullopt;
}

// what the value would be without the User and Runtime layers
const CVarValue &valueBelowUser(const CVarEntry &entry) {
    for (int i = static_cast<int>(CVarLayer::Project); i >= 0; --i) {
        if (entry.layers[i]) {
            return *entry.layers[i];
        }
    }
    return entry.defaultValue;
}

void storeValue(CVarEntry &entry, const CVarValue &value) {
    switch (entry.type) {
    case CVarType::Bool: entry.integer.store(std::get<bool>(value) ? 1 : 0); break;
    case CVarType::Int: entry.integer.store(std::get<int64_t>(value)); break;
    case CVarType::Float: entry.real.store(std::get<double>(value)); break;
    case CVarType::String: {
        std::lock_guard lock(entry.textMutex);
        entry.text = std::get<std::string>(value);
        break;
    }
    }
}

bool typeMatches(CVarType type, const CVarValue &value) {
    return static_cast<size_t>(type) == value.index();
}

CVarInfo makeInfo(const CVarEntry &entry) {
    return {entry.name,         entry.description, entry.type, entry.flags, effectiveValue(entry),
            entry.defaultValue, activeLayer(entry)};
}

// "text" or text with surrounding quotes: unquotes it. Returns false with `error` if malformed.
bool unquote(std::string_view text, std::string &out, std::string &error) {
    out.clear();
    if (text.empty() || text.front() != '"') {
        out = std::string(text);
        return true;
    }
    size_t i = 1;
    for (; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '"') {
            break;
        }
        if (c == '\\' && i + 1 < text.size()) {
            const char next = text[++i];
            switch (next) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case '\\': out += '\\'; break;
            case '"': out += '"'; break;
            default:
                error = std::string("unknown escape '\\") + next + "' in string";
                return false;
            }
        } else {
            out += c;
        }
    }
    if (i >= text.size()) {
        error = "string is missing its closing quote";
        return false;
    }
    if (!trim(text.substr(i + 1)).empty()) {
        error = "unexpected text after the closing quote";
        return false;
    }
    return true;
}

// removes a trailing `# comment` that is not inside quotes
std::string_view stripComment(std::string_view line) {
    bool inQuote = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (inQuote && c == '\\') {
            ++i; // skip the escaped character
        } else if (c == '"') {
            inQuote = !inQuote;
        } else if (c == '#' && !inQuote) {
            return line.substr(0, i);
        }
    }
    return line;
}

std::string quote(const std::string &text) {
    std::string out = "\"";
    for (const char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\t': out += "\\t"; break;
        default: out += c;
        }
    }
    return out + '"';
}

} // namespace

const char *cvarTypeName(CVarType type) {
    switch (type) {
    case CVarType::Bool: return "bool";
    case CVarType::Int: return "int";
    case CVarType::Float: return "float";
    case CVarType::String: return "string";
    }
    return "?";
}

const char *cvarLayerName(CVarLayer layer) {
    switch (layer) {
    case CVarLayer::Preset: return "preset";
    case CVarLayer::Engine: return "engine";
    case CVarLayer::Project: return "project";
    case CVarLayer::User: return "user";
    case CVarLayer::Runtime: return "runtime";
    }
    return "?";
}

CVarValue cvarDefaultOfType(CVarType type) {
    switch (type) {
    case CVarType::Bool: return false;
    case CVarType::Int: return int64_t{0};
    case CVarType::Float: return 0.0;
    case CVarType::String: return std::string();
    }
    return false;
}

std::string cvarValueToText(const CVarValue &value) {
    if (const bool *b = std::get_if<bool>(&value)) {
        return *b ? "true" : "false";
    }
    if (const int64_t *i = std::get_if<int64_t>(&value)) {
        return std::to_string(*i);
    }
    if (const double *d = std::get_if<double>(&value)) {
        char buffer[64];
        const auto result = std::to_chars(buffer, buffer + sizeof buffer, *d); // shortest round-trip form
        return std::string(buffer, result.ptr);
    }
    return quote(std::get<std::string>(value));
}

CVarRegistry::CVarRegistry() = default;
CVarRegistry::~CVarRegistry() = default;

CVarRegistry &CVarRegistry::global() {
    static CVarRegistry instance;
    return instance;
}

detail::CVarEntry *CVarRegistry::registerEntry(std::string_view name, CVarType type, CVarValue defaultValue,
                                               std::string_view description, uint32_t flags,
                                               CVarValidator validator) {
    const bool validName = isValidName(name);
    STOK_VERIFY(validName, "invalid cvar name '{}': use lowercase dot-separated words like r.vsync", name);
    if (!validName) {
        return nullptr;
    }

    detail::CVarEntry *duplicate = nullptr;
    {
        std::lock_guard lock(mutex_);
        const auto it = entries_.find(name);
        if (it == entries_.end()) {
            auto entry = std::make_unique<detail::CVarEntry>();
            entry->name = std::string(name);
            entry->description = std::string(description);
            entry->type = type;
            entry->flags = flags;
            entry->defaultValue = std::move(defaultValue);
            entry->validator = std::move(validator);
            storeValue(*entry, entry->defaultValue);
            detail::CVarEntry *raw = entry.get();
            entries_.emplace(std::string(name), std::move(entry));
            return raw;
        }
        duplicate = it->second.get();
    }
    STOK_VERIFY(false, "cvar '{}' is registered twice", name);
    return duplicate->type == type ? duplicate : nullptr;
}

void CVarRegistry::addChangeCallback(detail::CVarEntry *entry, std::function<void(const CVarValue &)> callback) {
    std::lock_guard lock(mutex_);
    entry->callbacks.push_back(std::move(callback));
}

bool CVarRegistry::onChange(std::string_view name, std::function<void(const CVarValue &)> callback) {
    std::lock_guard lock(mutex_);
    detail::CVarEntry *entry = find(name);
    if (!entry) {
        return false;
    }
    entry->callbacks.push_back(std::move(callback));
    return true;
}

detail::CVarEntry *CVarRegistry::find(std::string_view name) const {
    const auto it = entries_.find(name);
    return it == entries_.end() ? nullptr : it->second.get();
}

bool CVarRegistry::exists(std::string_view name) const {
    std::lock_guard lock(mutex_);
    return find(name) != nullptr;
}

std::optional<CVarInfo> CVarRegistry::info(std::string_view name) const {
    std::lock_guard lock(mutex_);
    const detail::CVarEntry *entry = find(name);
    return entry ? std::optional<CVarInfo>(makeInfo(*entry)) : std::nullopt;
}

std::vector<CVarInfo> CVarRegistry::list() const {
    std::lock_guard lock(mutex_);
    std::vector<CVarInfo> result;
    result.reserve(entries_.size());
    for (const auto &[name, entry] : entries_) { // std::map: already sorted by name
        result.push_back(makeInfo(*entry));
    }
    return result;
}

bool CVarRegistry::setLocked(detail::CVarEntry &entry, CVarValue value, CVarLayer layer, std::string *error,
                             std::vector<Pending> &pending) {
    auto fail = [&](const std::string &message) {
        if (error) {
            *error = "cvar '" + entry.name + "': " + message;
        }
        return false;
    };
    if (!typeMatches(entry.type, value)) {
        return fail(std::string("is a ") + cvarTypeName(entry.type) + ", the value has a different type");
    }
    if (layer == CVarLayer::Runtime && (entry.flags & CVAR_READ_ONLY)) {
        return fail("is read-only (set it in a config file)");
    }
    if (entry.validator) {
        if (const std::string reason = entry.validator(value); !reason.empty()) {
            return fail(reason);
        }
    }

    const CVarValue before = effectiveValue(entry);
    entry.layers[static_cast<int>(layer)] = std::move(value);
    const CVarValue &after = effectiveValue(entry);
    if (!(before == after)) {
        storeValue(entry, after);
        if (!entry.callbacks.empty()) {
            pending.push_back({entry.callbacks, after});
        }
    }
    return true;
}

bool CVarRegistry::setValue(std::string_view name, CVarValue value, CVarLayer layer, std::string *error) {
    std::vector<Pending> pending;
    bool ok = false;
    {
        std::lock_guard lock(mutex_);
        detail::CVarEntry *entry = find(name);
        if (!entry) {
            if (error) {
                *error = "unknown cvar '" + std::string(name) + "'";
            }
            return false;
        }
        ok = setLocked(*entry, std::move(value), layer, error, pending);
    }
    for (const Pending &p : pending) { // callbacks run unlocked, so they may use the registry
        for (const auto &callback : p.callbacks) {
            callback(p.value);
        }
    }
    return ok;
}

bool CVarRegistry::setFromString(std::string_view name, std::string_view text, CVarLayer layer,
                                 std::string *error) {
    CVarType type = CVarType::Bool;
    {
        std::lock_guard lock(mutex_);
        const detail::CVarEntry *entry = find(name);
        if (!entry) {
            if (error) {
                *error = "unknown cvar '" + std::string(name) + "'";
            }
            return false;
        }
        type = entry->type;
    }
    CVarValue value;
    std::string parseError;
    if (!parseText(type, text, value, parseError)) {
        if (error) {
            *error = "cvar '" + std::string(name) + "': " + parseError;
        }
        return false;
    }
    return setValue(name, std::move(value), layer, error);
}

void CVarRegistry::clearLayer(CVarLayer layer) {
    std::vector<Pending> pending;
    {
        std::lock_guard lock(mutex_);
        for (auto &[name, entry] : entries_) {
            if (!entry->layers[static_cast<int>(layer)]) {
                continue;
            }
            const CVarValue before = effectiveValue(*entry);
            entry->layers[static_cast<int>(layer)].reset();
            const CVarValue &after = effectiveValue(*entry);
            if (!(before == after)) {
                storeValue(*entry, after);
                if (!entry->callbacks.empty()) {
                    pending.push_back({entry->callbacks, after});
                }
            }
        }
    }
    for (const Pending &p : pending) {
        for (const auto &callback : p.callbacks) {
            callback(p.value);
        }
    }
}

CVarLoadResult CVarRegistry::loadText(std::string_view text, std::string_view sourceName, CVarLayer layer) {
    CVarLoadResult result;
    if (text.substr(0, 3) == "\xEF\xBB\xBF") { // UTF-8 byte order mark from Windows editors
        text.remove_prefix(3);
    }

    size_t lineNumber = 0;
    while (!text.empty()) {
        ++lineNumber;
        const size_t newline = text.find('\n');
        std::string_view line = text.substr(0, newline);
        text = newline == std::string_view::npos ? std::string_view{} : text.substr(newline + 1);

        line = trim(stripComment(line));
        if (line.empty()) {
            continue;
        }
        auto addError = [&](const std::string &message) {
            result.errors.push_back(std::string(sourceName) + ":" + std::to_string(lineNumber) + ": " + message);
        };

        const size_t equals = line.find('=');
        if (equals == std::string_view::npos) {
            addError("expected 'name = value', got '" + std::string(line) + "'");
            continue;
        }
        const std::string_view name = trim(line.substr(0, equals));
        std::string valueText;
        std::string error;
        if (!unquote(trim(line.substr(equals + 1)), valueText, error)) {
            addError(error);
            continue;
        }

        const std::optional<CVarInfo> existing = info(name);
        if (!existing) {
            addError("unknown cvar '" + std::string(name) + "'");
            continue;
        }
        CVarValue value;
        if (!parseText(existing->type, valueText, value, error)) {
            addError("cvar '" + std::string(name) + "': " + error);
            continue;
        }
        if (!setValue(name, std::move(value), layer, &error)) {
            addError(error);
            continue;
        }
        ++result.applied;
    }
    return result;
}

CVarLoadResult CVarRegistry::loadFile(const std::filesystem::path &path, CVarLayer layer) {
    STOK_PROFILE_ZONE("CVarRegistry::loadFile");
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        CVarLoadResult result;
        result.opened = false;
        result.errors.push_back(path.string() + ": cannot open file");
        return result;
    }
    std::stringstream content;
    content << file.rdbuf();
    return loadText(content.str(), path.string(), layer);
}

std::string CVarRegistry::saveText() const {
    std::lock_guard lock(mutex_);
    std::string out = "# Stokbrot user settings. Written by the engine; only values that differ from the\n"
                      "# engine and project defaults are listed. Edit freely.\n";
    for (const auto &[name, entry] : entries_) {
        if (!(entry->flags & CVAR_SAVED)) {
            continue;
        }
        const CVarValue &current = effectiveValue(*entry);
        if (current == valueBelowUser(*entry)) {
            continue;
        }
        out += name + " = " + cvarValueToText(current) + "\n";
    }
    return out;
}

bool CVarRegistry::saveFile(const std::filesystem::path &path, std::string *error) const {
    STOK_PROFILE_ZONE("CVarRegistry::saveFile");
    auto fail = [&](const std::string &message) {
        if (error) {
            *error = message;
        }
        return false;
    };
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            return fail("cannot create folder " + path.parent_path().string() + ": " + ec.message());
        }
    }
    // write next to the target and rename, so a crash never leaves a half-written config
    std::filesystem::path temporary = path;
    temporary += ".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file) {
            return fail("cannot open " + temporary.string() + " for writing");
        }
        file << saveText();
        file.flush();
        if (!file) {
            return fail("failed while writing " + temporary.string());
        }
    }
    std::filesystem::rename(temporary, path, ec);
    if (ec) {
        return fail("cannot replace " + path.string() + ": " + ec.message());
    }
    return true;
}

} // namespace stok
