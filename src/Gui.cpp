#include "Gui.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char** environ;

namespace svlens {
namespace {

bool launch(std::string& path) {
#ifdef __APPLE__
    char program[] = "open";
#else
    const auto present = [](const char* name) {
        const char* value = std::getenv(name);
        return value && *value;
    };
    if (!present("DISPLAY") && !present("WAYLAND_DISPLAY"))
        return false;
    char program[] = "xdg-open";
#endif
    // Output directories are user input. Pass one absolute filename without a shell.
    char* args[] = {program, path.data(), nullptr};
    pid_t pid;
    // A long-lived browser must not keep the launcher's log pipe open.
    posix_spawn_file_actions_t files;
    if (posix_spawn_file_actions_init(&files) != 0)
        return false;
    const bool started = posix_spawn_file_actions_addopen(&files, STDIN_FILENO, "/dev/null", O_RDONLY, 0) == 0 &&
                         posix_spawn_file_actions_addopen(&files, STDOUT_FILENO, "/dev/null", O_WRONLY, 0) == 0 &&
                         posix_spawn_file_actions_adddup2(&files, STDOUT_FILENO, STDERR_FILENO) == 0 &&
                         posix_spawnp(&pid, program, &files, nullptr, args, environ) == 0;
    posix_spawn_file_actions_destroy(&files);
    if (!started)
        return false;

    // Some desktop openers stay alive as long as the browser. Only wait for
    // immediate launch errors, since the CLI is about to exit.
    using namespace std::chrono_literals;
    for (int i = 0; i < 50; ++i) {
        int status;
        const auto result = waitpid(pid, &status, WNOHANG);
        if (result == pid)
            return WIFEXITED(status) && WEXITSTATUS(status) == 0;
        if (result < 0 && errno != EINTR)
            return false;
        std::this_thread::sleep_for(10ms);
    }
    return true;
}
} // namespace

void openGuiReport(const std::string& directory, const char* filename) {
    const auto file = std::filesystem::path(directory) / filename;
    std::error_code ec;
    auto path = std::filesystem::absolute(file, ec).string();
    if (ec || !launch(path))
        std::fprintf(stderr, "svlens: warning: cannot launch --gui. Open this report in a browser: %s\n",
                     ec ? file.c_str() : path.c_str());
}

} // namespace svlens
