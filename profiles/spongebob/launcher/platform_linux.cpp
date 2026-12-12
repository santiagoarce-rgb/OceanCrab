#include "platform.hpp"

#include <cstdlib>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace oceancrab {
namespace {

namespace fs = std::filesystem;

// Runs in the new process. `parent` is the launcher.
[[noreturn]] void become(const std::vector<std::string> &command, pid_t parent, int death_signal) {
    std::vector<char *> arguments;
    for (const std::string &argument : command) arguments.push_back(const_cast<char *>(argument.c_str()));
    arguments.push_back(nullptr);
    prctl(PR_SET_PDEATHSIG, death_signal);  // closing the launcher stops its compilers
    if (getppid() != parent) _exit(127);
    execvp(arguments[0], arguments.data());
    _exit(127);
}

int exit_code(int status) { return WIFEXITED(status) ? WEXITSTATUS(status) : kProcessKilled; }

// Runs a program and returns what it printed (empty if it failed).
std::string capture(const std::vector<std::string> &command) {
    int ends[2];
    if (pipe2(ends, O_CLOEXEC) != 0) return {};
    const pid_t parent = getpid();
    const pid_t pid = fork();
    if (pid == 0) {
        dup2(ends[1], STDOUT_FILENO);
        become(command, parent, SIGTERM);
    }
    close(ends[1]);
    std::string text;
    char block[512];
    for (ssize_t count; (count = read(ends[0], block, sizeof block)) > 0;) text.append(block, static_cast<std::size_t>(count));
    close(ends[0]);
    if (pid < 0 || wait_process(pid) != 0) return {};
    while (!text.empty() && text.back() == '\n') text.pop_back();
    return text;
}

}  // namespace

ProcessId start_process(const std::vector<std::string> &command, const fs::path &log) {
    const int output = open(log.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | O_APPEND, 0644);
    const pid_t parent = getpid();
    const pid_t pid = fork();
    if (pid == 0) {
        if (output >= 0) {
            dup2(output, STDOUT_FILENO);
            dup2(output, STDERR_FILENO);
        }
        become(command, parent, SIGKILL);
    }
    if (output >= 0) close(output);
    return pid > 0 ? pid : 0;
}

std::optional<int> poll_process(ProcessId process) {
    int status = 0;
    if (waitpid(static_cast<pid_t>(process), &status, WNOHANG) != static_cast<pid_t>(process)) return std::nullopt;
    return exit_code(status);
}

int wait_process(ProcessId process) {
    int status = -1;
    if (waitpid(static_cast<pid_t>(process), &status, 0) != static_cast<pid_t>(process)) return kProcessKilled;
    return exit_code(status);
}

void kill_process(ProcessId process) {
    kill(static_cast<pid_t>(process), SIGKILL);
    waitpid(static_cast<pid_t>(process), nullptr, 0);
}

bool start_detached(const std::vector<std::string> &command) {
    // Twice forked and in its own session: nothing ties it to the launcher.
    int ends[2];
    if (pipe2(ends, O_CLOEXEC) != 0) return false;
    const pid_t pid = fork();
    if (pid == 0) {
        close(ends[0]);
        setsid();
        if (fork() != 0) _exit(0);
        std::vector<char *> arguments;
        for (const std::string &argument : command) arguments.push_back(const_cast<char *>(argument.c_str()));
        arguments.push_back(nullptr);
        execvp(arguments[0], arguments.data());
        const char failed = 1;  // the pipe closes on a successful exec
        (void)!write(ends[1], &failed, 1);
        _exit(127);
    }
    close(ends[1]);
    if (pid < 0) {
        close(ends[0]);
        return false;
    }
    waitpid(pid, nullptr, 0);
    char failed = 0;
    const bool started = read(ends[0], &failed, 1) == 0;
    close(ends[0]);
    return started;
}

bool open_url(const std::string &url) { return start_detached({"xdg-open", url}); }

std::string choose_file(const std::string &title, const std::string &patterns) {
    const std::vector<std::string> zenity{"zenity", "--file-selection", "--title=" + title, "--file-filter=" + patterns,
                                          "--file-filter=*"};
    const std::vector<std::string> kdialog{"kdialog", "--title", title, "--getopenfilename", ".", patterns};
    const char *desktop = std::getenv("XDG_CURRENT_DESKTOP");
    const bool kde = desktop != nullptr && std::string(desktop).find("KDE") != std::string::npos;
    if (kde && access("/usr/bin/kdialog", X_OK) == 0) return capture(kdialog);
    if (access("/usr/bin/zenity", X_OK) == 0) return capture(zenity);
    if (access("/usr/bin/kdialog", X_OK) == 0) return capture(kdialog);
    return "?";
}

void set_default_environment(const char *name, const char *value) { setenv(name, value, 0); }

fs::path executable_path() { return fs::read_symlink("/proc/self/exe"); }

fs::path default_data_folder() {
    if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg != nullptr && *xdg != '\0') return fs::path(xdg) / "oceancrab";
    if (const char *home = std::getenv("HOME"); home != nullptr && *home != '\0')
        return fs::path(home) / ".local" / "share" / "oceancrab";
    return {};
}

std::vector<fs::path> dump_folders() {
    const char *home = std::getenv("HOME");
    if (home == nullptr) return {};
    std::vector<fs::path> folders;
    for (const char *folder : {".config/ppsspp/PSP/SYSTEM/DUMP", ".ppsspp/PSP/SYSTEM/DUMP",
                               ".var/app/org.ppsspp.PPSSPP/config/ppsspp/PSP/SYSTEM/DUMP"})
        folders.push_back(fs::path(home) / folder);
    return folders;
}

std::string processor_identity() {
    std::ifstream stream("/proc/cpuinfo");
    std::string text;
    for (std::string line; std::getline(stream, line);) {
        if (line.starts_with("model name") || line.starts_with("flags")) text += line + "\n";
        if (line.starts_with("flags")) break;
    }
    return text;
}

std::uint64_t available_memory() {
    std::ifstream stream("/proc/meminfo");
    for (std::string line; std::getline(stream, line);)
        if (line.starts_with("MemAvailable:")) return std::strtoull(line.c_str() + 13, nullptr, 10) * 1024u;
    return 0u;
}

bool on_path(const std::string &program) {
    std::istringstream path(std::getenv("PATH") != nullptr ? std::getenv("PATH") : "");
    for (std::string folder; std::getline(path, folder, ':');)
        if (access((fs::path(folder) / program).c_str(), X_OK) == 0) return true;
    return false;
}

}  // namespace oceancrab
