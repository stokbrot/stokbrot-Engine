// "Stokbrot Engine.exe": the double-click entry of the SDK. It starts the editor from bin\ (or from its own folder in a
// build tree) and passes its command line on. Opened straight from the zip, Windows extracts only this file, so it says so.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <filesystem>
#include <string>

namespace fs = std::filesystem;

namespace {

fs::path ownFolder() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (n < buffer.size()) {
            buffer.resize(n);
            return fs::path(buffer).parent_path();
        }
        buffer.resize(buffer.size() * 2);
    }
}

// the arguments after the program name, as typed
std::wstring forwardedArguments() {
    const wchar_t *line = GetCommandLineW();
    bool quoted = false;
    for (; *line != L'\0'; ++line) {
        if (*line == L'"') {
            quoted = !quoted;
        } else if (!quoted && (*line == L' ' || *line == L'\t')) {
            break;
        }
    }
    while (*line == L' ' || *line == L'\t') {
        ++line;
    }
    return line;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    const fs::path here = ownFolder();
    fs::path editor = here / L"bin" / L"stok_editor.exe";
    if (!fs::exists(editor)) {
        editor = here / L"stok_editor.exe";
    }
    if (!fs::exists(editor)) {
        MessageBoxW(nullptr,
                    L"Stokbrot Engine could not find its files.\n\n"
                    L"If you opened it from inside the zip file: right-click the zip, choose \"Extract All...\", "
                    L"then start \"Stokbrot Engine\" from the extracted folder.",
                    L"Stokbrot Engine", MB_OK | MB_ICONINFORMATION);
        return 1;
    }

    std::wstring command = L"\"" + editor.wstring() + L"\"";
    const std::wstring args = forwardedArguments();
    if (!args.empty()) {
        command += L" " + args;
    }
    const std::wstring workDir = editor.parent_path().wstring();
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, workDir.c_str(), &startup, &process)) {
        const std::wstring message = L"Could not start the editor (Windows error " + std::to_wstring(GetLastError()) + L").\n\n" + editor.wstring();
        MessageBoxW(nullptr, message.c_str(), L"Stokbrot Engine", MB_OK | MB_ICONERROR);
        return 1;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return 0;
}
