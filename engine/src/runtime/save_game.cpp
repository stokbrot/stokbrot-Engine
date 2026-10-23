#include "stok/runtime/save_game.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/serialization.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <string>
#include <vector>

STOK_DEFINE_LOG_CATEGORY(Save, "save")

namespace stok {

namespace {

using json = nlohmann::json;

std::string slotPath(std::string_view slot) { return "user://saves/" + std::string(slot) + ".save"; }

bool failWith(std::string *error, std::string message) {
    if (error) {
        *error = std::move(message);
    }
    return false;
}

// Version 0 (the first draft of the format): no header fields, the scene's entities at the top level, the progress under "state".
bool migrateFrom0(json &file, std::string_view source, std::string *error) {
    json scene = {{"format", SCENE_FORMAT}, {"version", SCENE_VERSION}, {"entities", json::array()}};
    if (const auto entities = file.find("entities"); entities != file.end()) {
        if (!entities->is_array()) {
            return failWith(error, std::string(source) + ": \"entities\" is not a list");
        }
        scene["entities"] = *entities;
    }
    json progress = json::object();
    if (const auto state = file.find("state"); state != file.end()) {
        if (!state->is_object()) {
            return failWith(error, std::string(source) + ": \"state\" is not an object");
        }
        progress = *state;
    }
    file = {{"format", SAVE_FORMAT}, {"version", 1}, {"slot", file.value("slot", std::string())}, {"time", 0}, {"level", file.value("level", std::string())},
            {"progress", progress}, {"scene", scene}};
    return true;
}

// One step per version: MIGRATIONS[v] turns a version v file into a version v + 1 file.
using Migration = bool (*)(json &, std::string_view, std::string *);
constexpr Migration MIGRATIONS[SAVE_VERSION] = {&migrateFrom0};

// Parses a save file's text and checks format and version; the header fields are not validated further here.
std::optional<json> parseSave(std::string_view text, std::string_view source, int *version, std::string *error) {
    json file = json::parse(text.begin(), text.end(), nullptr, false);
    if (file.is_discarded() || !file.is_object()) {
        failWith(error, std::string(source) + ": the file is not a save game (not valid JSON)");
        return std::nullopt;
    }
    if (file.value("format", std::string()) != SAVE_FORMAT) {
        failWith(error, std::string(source) + ": the file is not a save game (format is not \"" + SAVE_FORMAT + "\")");
        return std::nullopt;
    }
    const auto found = file.find("version");
    if (found == file.end() || !found->is_number_integer()) {
        failWith(error, std::string(source) + ": the save game has no version number");
        return std::nullopt;
    }
    const int64_t fileVersion = found->get<int64_t>();
    if (fileVersion < 0) {
        failWith(error, std::string(source) + ": the save game has an invalid version " + std::to_string(fileVersion));
        return std::nullopt;
    }
    if (fileVersion > SAVE_VERSION) {
        failWith(error, std::string(source) + ": the save game is version " + std::to_string(fileVersion) + " but this build reads up to version " +
                            std::to_string(SAVE_VERSION) + " (saved by a newer version of the game)");
        return std::nullopt;
    }
    *version = static_cast<int>(fileVersion);
    return file;
}

bool isSaved(const World &world, Entity entity) { return world.registry().all_of<Saved>(entity); }

} // namespace

bool validSaveSlot(std::string_view slot) {
    if (slot.empty() || slot.size() > 32) {
        return false;
    }
    for (const char c : slot) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

std::optional<std::string> migrateSaveText(std::string_view text, std::string_view source, int *fromVersion, std::string *error) {
    int version = 0;
    std::optional<json> file = parseSave(text, source, &version, error);
    if (!file) {
        return std::nullopt;
    }
    if (fromVersion) {
        *fromVersion = version;
    }
    if (version == SAVE_VERSION) {
        return std::string(text);
    }
    for (int v = version; v < SAVE_VERSION; ++v) {
        if (!MIGRATIONS[v](*file, source, error)) {
            return std::nullopt;
        }
    }
    return file->dump(1);
}

SaveGame::SaveGame(World &world, const TypeRegistry &registry, Vfs &vfs) : world_(world), registry_(registry), vfs_(vfs) {}

bool SaveGame::exists(std::string_view slot) const { return validSaveSlot(slot) && vfs_.exists(slotPath(slot)); }

std::optional<SaveHeader> SaveGame::header(std::string_view slot, std::string *error) const {
    if (!validSaveSlot(slot)) {
        failWith(error, "the save slot name \"" + std::string(slot) + "\" is not valid");
        return std::nullopt;
    }
    const std::string path = slotPath(slot);
    const std::optional<std::string> text = vfs_.readText(path, error);
    if (!text) {
        return std::nullopt;
    }
    int version = 0;
    const std::optional<json> file = parseSave(*text, path, &version, error);
    if (!file) {
        return std::nullopt;
    }
    SaveHeader header;
    header.slot = file->value("slot", std::string(slot));
    header.version = version;
    header.unixTime = file->value("time", int64_t{0});
    header.level = file->value("level", std::string());
    return header;
}

bool SaveGame::save(std::string_view slot, const SaveData &data, std::string *error) {
    STOK_PROFILE_ZONE("SaveGame::save");
    if (!validSaveSlot(slot)) {
        return failWith(error, "the save slot name \"" + std::string(slot) + "\" is not valid (1 to 32 of a-z A-Z 0-9 _ -)");
    }
    const std::string sceneText = saveSceneToString(world_, registry_, isSaved);
    json scene = json::parse(sceneText, nullptr, false);
    if (scene.is_discarded()) {
        return failWith(error, "internal error: the scene writer produced invalid JSON");
    }
    json progress = json::object();
    for (const auto &[key, value] : data.progress) {
        progress[key] = value;
    }
    const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const json file = {{"format", SAVE_FORMAT}, {"version", SAVE_VERSION}, {"slot", std::string(slot)}, {"time", now}, {"level", data.level},
                       {"progress", progress}, {"scene", scene}};
    std::string writeError;
    if (!vfs_.writeFile(slotPath(slot), file.dump(1), &writeError)) {
        return failWith(error, "cannot write " + slotPath(slot) + ": " + writeError);
    }
    ++stats_.saves;
    stats_.entitiesSaved += static_cast<int64_t>(scene.value("entities", json::array()).size());
    STOK_LOG_INFO(Save, "saved slot '{}' ({} entities, {} progress entries)", slot, scene.value("entities", json::array()).size(), data.progress.size());
    return true;
}

bool SaveGame::load(std::string_view slot, SaveData *data, std::string *error) {
    STOK_PROFILE_ZONE("SaveGame::load");
    const auto refuse = [&](std::string message) {
        ++stats_.refused;
        STOK_LOG_WARN(Save, "load of slot '{}' refused: {}", slot, message);
        return failWith(error, std::move(message));
    };
    if (!validSaveSlot(slot)) {
        return refuse("the save slot name \"" + std::string(slot) + "\" is not valid");
    }
    const std::string path = slotPath(slot);
    std::string readError;
    const std::optional<std::string> text = vfs_.readText(path, &readError);
    if (!text) {
        return refuse(readError.empty() ? path + ": cannot be read" : readError);
    }
    int fromVersion = 0;
    std::string migrateError;
    const std::optional<std::string> current = migrateSaveText(*text, path, &fromVersion, &migrateError);
    if (!current) {
        return refuse(migrateError);
    }
    const json file = json::parse(*current, nullptr, false);
    const auto scene = file.find("scene");
    if (file.is_discarded() || scene == file.end() || !scene->is_object()) {
        return refuse(path + ": the save game has no \"scene\"");
    }
    SaveData loaded;
    loaded.level = file.value("level", std::string());
    if (const auto progress = file.find("progress"); progress != file.end()) {
        if (!progress->is_object()) {
            return refuse(path + ": \"progress\" is not an object");
        }
        for (const auto &[key, value] : progress->items()) {
            if (!value.is_string()) {
                return refuse(path + ": progress \"" + key + "\" is not a string");
            }
            loaded.progress[key] = value.get<std::string>();
        }
    }

    // Replace the saved entities. The old ones are written out first so that a scene the registry cannot read leaves the world as it was.
    const std::string backup = saveSceneToString(world_, registry_, isSaved);
    std::vector<Entity> old;
    for (const Entity e : world_.registry().view<Saved>()) {
        old.push_back(e);
    }
    for (const Entity e : old) {
        world_.destroy(e); // also destroys the children; an entity that went with its parent is ignored
    }
    SceneLoadResult result;
    std::string sceneError;
    if (!loadSceneFromString(world_, registry_, scene->dump(), path, {}, &result, &sceneError)) {
        std::string restoreError;
        if (!loadSceneFromString(world_, registry_, backup, "the entities before the load", {}, nullptr, &restoreError)) {
            STOK_LOG_ERROR(Save, "cannot restore the entities after a refused load: {}", restoreError);
        }
        return refuse(sceneError);
    }
    if (data) {
        *data = std::move(loaded);
    }
    ++stats_.loads;
    if (fromVersion < SAVE_VERSION) {
        ++stats_.migrations;
    }
    stats_.entitiesLoaded += static_cast<int64_t>(result.entities.size());
    STOK_LOG_INFO(Save, "loaded slot '{}' (version {}, {} entities)", slot, fromVersion, result.entities.size());
    return true;
}

void SaveGame::publishStats(FrameStats &out) const {
    out.setCounter("save.saves", stats_.saves);
    out.setCounter("save.loads", stats_.loads);
    out.setCounter("save.refused", stats_.refused);
    out.setCounter("save.migrations", stats_.migrations);
    out.setCounter("save.entities_saved", stats_.entitiesSaved);
    out.setCounter("save.entities_loaded", stats_.entitiesLoaded);
}

} // namespace stok
