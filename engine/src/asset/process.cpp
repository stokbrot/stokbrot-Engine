#include "asset/process.hpp"

#include <cstdio>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace stok {

#ifdef _WIN32

namespace {

// One argument as the Windows command line wants it (CommandLineToArgvW rules): quotes around it, backslashes before a quote doubled.
void appendArgument(std::wstring &line, const std::wstring &argument) {
    if (!line.empty()) {
        line += L' ';
    }
    line += L'"';
    size_t backslashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        if (c == L'"') {
            line.append(backslashes * 2 + 1, L'\\');
        } else {
            line.append(backslashes, L'\\');
        }
        backslashes = 0;
        line += c;
    }
    line.append(backslashes * 2, L'\\');
    line += L'"';
}

std::wstring widen(const std::string &text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

} // namespace

ProcessResult runProcess(const std::filesystem::path &program, const std::vector<std::string> &arguments) {
    ProcessResult result;
    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE readEnd = nullptr, writeEnd = nullptr;
    if (!CreatePipe(&readEnd, &writeEnd, &inheritable, 0)) {
        result.output = "cannot create a pipe";
        return result;
    }
    SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0); // the child must not inherit our end

    std::wstring commandLine;
    appendArgument(commandLine, program.wstring());
    for (const std::string &argument : arguments) {
        appendArgument(commandLine, widen(argument));
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = writeEnd;
    startup.hStdError = writeEnd;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION process{};
    const BOOL started = CreateProcessW(program.c_str(), commandLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                                        &startup, &process);
    CloseHandle(writeEnd); // so ReadFile ends when the child (the only other holder) exits
    if (!started) {
        result.output = "cannot start " + program.string() + " (error " + std::to_string(GetLastError()) + ")";
        CloseHandle(readEnd);
        return result;
    }
    result.started = true;
    char buffer[4096];
    DWORD got = 0;
    while (ReadFile(readEnd, buffer, sizeof(buffer), &got, nullptr) && got > 0) {
        result.output.append(buffer, got);
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(process.hProcess, &code);
    result.exitCode = static_cast<int>(code);
    CloseHandle(process.hProcess);
    CloseHandle(process.hThread);
    CloseHandle(readEnd);
    return result;
}

#else

namespace {

std::string quote(const std::string &argument) {
    std::string result = "'";
    for (const char c : argument) {
        if (c == '\'') {
            result += "'\\''";
        } else {
            result += c;
        }
    }
    return result + "'";
}

} // namespace

ProcessResult runProcess(const std::filesystem::path &program, const std::vector<std::string> &arguments) {
    ProcessResult result;
    std::string command = quote(program.string());
    for (const std::string &argument : arguments) {
        command += ' ' + quote(argument);
    }
    command += " 2>&1";
    FILE *pipe = popen(command.c_str(), "r");
    if (pipe == nullptr) {
        result.output = "cannot start " + program.string();
        return result;
    }
    result.started = true;
    char buffer[4096];
    size_t got = 0;
    while ((got = fread(buffer, 1, sizeof(buffer), pipe)) > 0) {
        result.output.append(buffer, got);
    }
    const int status = pclose(pipe);
    result.exitCode = status == -1 ? -1 : (status >> 8) & 0xff; // WEXITSTATUS without <sys/wait.h>
    return result;
}

#endif

} // namespace stok

namespace stok {

bool runCookerProcess(const std::filesystem::path &program, const std::vector<std::string> &arguments, int *exitCode, std::string *output) {
    const ProcessResult result = runProcess(program, arguments);
    if (exitCode != nullptr) {
        *exitCode = result.exitCode;
    }
    if (output != nullptr) {
        *output = result.output;
    }
    return result.started;
}

} // namespace stok
