// Flake++ — process.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/process.hpp"
#if defined(_WIN32)
#  include <windows.h>
#else
#  include <sys/wait.h>
#  include <unistd.h>
#endif
namespace flakepp::process {
Result run(const std::filesystem::path& exe,
           const std::vector<std::string>& args) {
    Result r;
#if defined(_WIN32)
    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    for (const auto& a : args) {
        cmd += L" \"";
        for (char c : a) {
            if (c == '"') cmd += L"\\\"";
            else cmd += static_cast<wchar_t>(static_cast<unsigned char>(c));
        }
        cmd += L"\"";
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                        0, nullptr, nullptr, &si, &pi)) {
        return r;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    r.started = true;
    r.exit_code = static_cast<int>(code);
#else
    const pid_t pid = fork();
    if (pid < 0) return r;
    if (pid == 0) {
        std::string es = exe.string();
        std::vector<std::string> copy(args);
        std::vector<char*> av;
        av.push_back(es.data());
        for (auto& a : copy) av.push_back(a.data());
        av.push_back(nullptr);
        execvp(es.c_str(), av.data());
        _exit(127);
    }
    int st = 0;
    if (waitpid(pid, &st, 0) < 0) return r;
    r.started = true;
    r.exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
#endif
    return r;
}
} // namespace flakepp::process
