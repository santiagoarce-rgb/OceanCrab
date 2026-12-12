// The manifest (packaging/windows/oceancrab.manifest) makes UTF-8 the code page
// of the "A" functions and of std::filesystem's narrow strings.
#include "platform.hpp"

#include <algorithm>
#include <cstdlib>
#include <utility>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <cpuid.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

namespace oceancrab {
namespace {

namespace fs = std::filesystem;

// Everything the launcher starts is in this job: closing the launcher, however
// it happens, stops its compilers.
HANDLE job() {
    static const HANDLE handle = [] {
        const HANDLE created = CreateJobObjectA(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(created, JobObjectExtendedLimitInformation, &limits, sizeof limits);
        return created;
    }();
    return handle;
}

// As CommandLineToArgvW and the C runtime undo it.
std::string quoted(const std::string &argument) {
    if (!argument.empty() && argument.find_first_of(" \t\"") == std::string::npos) return argument;
    std::string out = "\"";
    std::size_t backslashes = 0u;
    for (const char c : argument) {
        if (c == '\\') {
            ++backslashes;
            continue;
        }
        out.append(c == '"' ? backslashes * 2u + 1u : backslashes, '\\');
        backslashes = 0u;
        out += c;
    }
    out.append(backslashes * 2u, '\\');
    return out + "\"";
}

fs::path known_folder(const KNOWNFOLDERID &id) {
    PWSTR text = nullptr;
    fs::path path;
    if (SHGetKnownFolderPath(id, 0, nullptr, &text) == S_OK) path = text;
    CoTaskMemFree(text);
    return path;
}

}  // namespace

ProcessId start_process(const std::vector<std::string> &command, const fs::path &log) {
    std::string line;
    for (const std::string &argument : command) line += (line.empty() ? "" : " ") + quoted(argument);

    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    const HANDLE output = CreateFileW(log.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                                      OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    // Only this handle is passed on: other threads may be starting programs too.
    STARTUPINFOEXA startup{};
    startup.StartupInfo.cb = sizeof startup;
    SIZE_T size = 0u;
    InitializeProcThreadAttributeList(nullptr, 1u, 0u, &size);
    std::vector<char> attributes(size);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    HANDLE passed[] = {output};
    const bool has_output = output != INVALID_HANDLE_VALUE;
    const bool listed = InitializeProcThreadAttributeList(startup.lpAttributeList, 1u, 0u, &size) != FALSE;
    if (listed && has_output) {
        UpdateProcThreadAttribute(startup.lpAttributeList, 0u, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, passed, sizeof passed,
                                  nullptr, nullptr);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdOutput = startup.StartupInfo.hStdError = output;
    }
    PROCESS_INFORMATION process{};
    const bool started =
        CreateProcessA(nullptr, line.data(), nullptr, nullptr, has_output ? TRUE : FALSE,
                       CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                       &startup.StartupInfo, &process) != FALSE;
    if (listed) DeleteProcThreadAttributeList(startup.lpAttributeList);
    if (has_output) CloseHandle(output);
    if (!started) return 0;
    AssignProcessToJobObject(job(), process.hProcess);
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);
    return reinterpret_cast<ProcessId>(process.hProcess);
}

std::optional<int> poll_process(ProcessId process) {
    const auto handle = reinterpret_cast<HANDLE>(process);
    if (WaitForSingleObject(handle, 0) == WAIT_TIMEOUT) return std::nullopt;
    DWORD code = 1u;
    GetExitCodeProcess(handle, &code);
    CloseHandle(handle);
    return static_cast<int>(code);
}

int wait_process(ProcessId process) {
    WaitForSingleObject(reinterpret_cast<HANDLE>(process), INFINITE);
    return poll_process(process).value_or(kProcessKilled);
}

void kill_process(ProcessId process) {
    TerminateProcess(reinterpret_cast<HANDLE>(process), 1u);
    wait_process(process);
}

bool start_detached(const std::vector<std::string> &command) {
    if (command.empty()) return false;
    std::string arguments;
    for (std::size_t i = 1u; i < command.size(); ++i) arguments += (arguments.empty() ? "" : " ") + quoted(command[i]);
    // Not in the launcher's job, so it survives it; ShellExecute also honours an
    // installer's manifest.
    const auto result = reinterpret_cast<INT_PTR>(
        ShellExecuteA(nullptr, "open", command[0].c_str(), arguments.empty() ? nullptr : arguments.c_str(), nullptr,
                      SW_SHOWNORMAL));
    return result > 32;
}

bool open_url(const std::string &url) { return start_detached({url}); }

std::string choose_file(const std::string &title, const std::string &patterns) {
    std::string spec = patterns;
    std::replace(spec.begin(), spec.end(), ' ', ';');
    const std::string filter = spec + '\0' + spec + '\0' + "*.*" + '\0' + "*.*" + '\0';
    char file[4096] = "";
    OPENFILENAMEA dialog{};
    dialog.lStructSize = sizeof dialog;
    dialog.lpstrFilter = filter.c_str();
    dialog.lpstrFile = file;
    dialog.nMaxFile = sizeof file;
    dialog.lpstrTitle = title.c_str();
    // NOCHANGEDIR: the dialog would move the launcher to the chosen folder.
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool chosen = GetOpenFileNameA(&dialog) != FALSE;
    CoUninitialize();
    return chosen ? file : "";
}

void set_default_environment(const char *name, const char *value) {
    if (std::getenv(name) == nullptr) _putenv_s(name, value);
}

fs::path executable_path() {
    std::wstring path(32768u, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return path;
}

fs::path default_data_folder() {
    const fs::path local = known_folder(FOLDERID_LocalAppData);
    return local.empty() ? fs::path{} : local / "OceanCrab";
}

std::vector<fs::path> dump_folders() {
    std::vector<fs::path> folders;
    for (const KNOWNFOLDERID &id : {FOLDERID_Documents, FOLDERID_Profile})
        if (const fs::path base = known_folder(id); !base.empty())
            folders.push_back(base / "PPSSPP" / "PSP" / "SYSTEM" / "DUMP");
    return folders;
}

std::string processor_identity() {
    std::string text;
    const auto add = [&](unsigned leaf, bool with_b) {
        unsigned a = 0u, b = 0u, c = 0u, d = 0u;
        __get_cpuid_count(leaf, 0u, &a, &b, &c, &d);
        // Leaf 1's B holds the number of the core we happen to run on.
        for (const unsigned value : {a, with_b ? b : 0u, c, d}) text += std::to_string(value) + " ";
        text += "\n";
    };
    add(1u, false);
    add(7u, true);
    for (const unsigned leaf : {0x80000001u, 0x80000002u, 0x80000003u, 0x80000004u}) add(leaf, true);
    return text;
}

std::uint64_t available_memory() {
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof status;
    return GlobalMemoryStatusEx(&status) ? status.ullAvailPhys : 0u;
}

bool on_path(const std::string &program) {
    char found[MAX_PATH];
    return SearchPathA(nullptr, program.c_str(), ".exe", sizeof found, found, nullptr) != 0u;
}

}  // namespace oceancrab
