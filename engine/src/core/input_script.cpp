#include "stok/core/input_script.hpp"

#include "stok/core/profile.hpp"

#include <nlohmann/json.hpp>

#include <fstream>

namespace stok {

std::optional<InputScript> InputScript::load(const std::filesystem::path &path,
                                             std::string *error) {
    STOK_PROFILE_ZONE("InputScript::load");
    auto fail = [&](const std::string &message) -> std::optional<InputScript> {
        if (error) {
            *error = path.string() + ": " + message;
        }
        return std::nullopt;
    };

    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return fail("cannot open input script");
    }
    nlohmann::json document = nlohmann::json::parse(file, nullptr, /*allow_exceptions=*/false);
    if (document.is_discarded()) {
        return fail("invalid JSON");
    }
    if (!document.is_object() || !document.contains("events") || !document["events"].is_array()) {
        return fail("expected an object with an \"events\" array");
    }
    InputScript script;
    script.eventCount_ = document["events"].size();
    return script;
}

} // namespace stok
