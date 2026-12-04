#include "ui/FileDialog.h"

#include <cstdlib>
#include <string>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

namespace mxr {
namespace {

// Runs an external dialog program, capturing stdout. Returns the trimmed
// output, or empty on cancel/failure.
std::string runDialog(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const std::string& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);

    int pipefd[2];
    if (pipe(pipefd) != 0) return {};

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return {};
    }
    if (pid == 0) {
        // Only async-signal-safe calls between fork and exec.
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[0]);
        close(pipefd[1]);
        execvp(argv[0], argv.data());
        _exit(127);
    }

    close(pipefd[1]);
    std::string output;
    char buffer[4096];
    ssize_t count;
    while ((count = read(pipefd[0], buffer, sizeof(buffer))) > 0) {
        output.append(buffer, static_cast<std::size_t>(count));
    }
    close(pipefd[0]);

    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return {};

    while (!output.empty() && (output.back() == '\n' || output.back() == '\r')) {
        output.pop_back();
    }
    return output;
}

bool programExists(const char* name) {
    const char* path_env = std::getenv("PATH");
    if (!path_env) return false;
    const std::string path = path_env;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t colon = path.find(':', start);
        const std::string dir = path.substr(
            start, colon == std::string::npos ? std::string::npos : colon - start);
        if (!dir.empty() && access((dir + "/" + name).c_str(), X_OK) == 0) return true;
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    return false;
}

} // namespace

std::string pickFolder() {
    if (programExists("zenity")) {
        return runDialog({"zenity", "--file-selection", "--directory", "--title=Choose Folder"});
    }
    if (programExists("kdialog")) {
        return runDialog({"kdialog", "--getexistingdirectory", "."});
    }
    return {};
}

std::string pickSaveFile(const std::string& default_path) {
    if (programExists("zenity")) {
        std::vector<std::string> args{"zenity", "--file-selection", "--save", "--confirm-overwrite",
                                      "--title=Export"};
        if (!default_path.empty()) args.push_back("--filename=" + default_path);
        return runDialog(args);
    }
    if (programExists("kdialog")) {
        return runDialog({"kdialog", "--getsavefilename",
                          default_path.empty() ? std::string(".") : default_path});
    }
    return {};
}

} // namespace mxr
