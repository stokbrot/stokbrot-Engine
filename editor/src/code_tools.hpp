#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace stok::editor {

// U7: the Code menu's pure parts (no ImGui, no processes), so they are unit-tested.

enum class FieldKind { Bool, Int, Float, Vec3, String };

struct ComponentField {
    std::string name;
    FieldKind kind = FieldKind::Float;
};

const char *fieldKindName(FieldKind kind); // "bool", "int", "float", "vec3", "string"

// A component or field name must be a C++ identifier (letters, digits, underscore; no leading digit; not a keyword). Empty string if fine,
// else the reason.
std::string validateCodeName(const std::string &name);
// Checks the component name and every field name (valid, unique).
std::string validateComponent(const std::string &name, const std::vector<ComponentField> &fields);

// The text of code/src/<name>.cpp: #include "stok/game.hpp", the struct with its fields, an empty update(game::Entity, float) with a "your code here"
// comment and STOK_COMPONENT(Name, fields...) (decision 117). `ident` is unused: STOK_COMPONENT names the component after the module.
std::string generateComponentSource(const std::string &ident, const std::string &name, const std::vector<ComponentField> &fields);

// Writes code/src/<name>.cpp under `codeDirectory`. Refuses an existing file. False and a message on failure; `written` gets the path.
bool writeComponentFile(const std::filesystem::path &codeDirectory, const std::string &ident, const std::string &name,
                        const std::vector<ComponentField> &fields, std::filesystem::path *written, std::string *error);

// "C:\x\door.cpp(12): error C2065: ..." or "/x/door.cpp:12:5: error: ..." -> file and line. Lines that are not a compiler message give nothing.
struct Diagnostic {
    std::string file;
    int line = 0;
    bool error = false;   // "error" (else a warning)
};
std::optional<Diagnostic> parseDiagnostic(const std::string &text);
// True for a compiler error or warning line (MSVC, clang, gcc): `file(12): error C2065`, `file:12:3: warning:`.
bool isCompilerMessage(const std::string &text, bool *isError);

// The module code folder of a project: <project>/code.
std::filesystem::path codeDirectoryOf(const std::filesystem::path &projectRoot);
// True when code/src/ holds a .cpp besides module.cpp (the scaffold alone has nothing to build yet, decision 119).
bool hasComponentSources(const std::filesystem::path &projectRoot);
// The SDK folder the editor belongs to: <exe folder>/.. when it has lib/cmake/Stokbrot. Empty if this editor is not an installed SDK.
std::filesystem::path findSdkRoot(const std::filesystem::path &editorDirectory);
// vcvars64.bat of the newest Visual Studio found through vswhere (or the usual install folders). Empty if none.
std::filesystem::path findVcvars64();

// The batch file that builds the module: vcvars64, cmake configure (when the build folder has no cache yet), cmake --build. The exit code of
// the script is the build's. `scriptPath` is where it is written.
bool writeBuildScript(const std::filesystem::path &scriptPath, const std::filesystem::path &vcvars, const std::filesystem::path &codeDirectory,
                      const std::filesystem::path &sdkRoot, std::string *error);

} // namespace stok::editor
