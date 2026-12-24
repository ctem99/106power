#include "cache/parts.h"

#include <llvm/Support/Program.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <map>
#include <thread>

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cache/machine.h"

namespace p18 {

using std::to_string;

namespace {

constexpr auto a_moment = std::chrono::milliseconds(200);

constexpr u64 code_of_a_part = 96 << 10;

// What a part needs at most: some for itself, some for each byte of code that it searches, and most for each byte whose
// translation it makes. The factors are measured (parts of busybox and bash with 95 and 98 KB of code took 755 to 820 MB,
// a program of 2 KB 41 MB), and an eighth is added, as parts of one size differ.
u64 memory_needed(u64 code, unsigned parts) {
    const u64 most = (40 << 20) + 40 * code + 8000 * (code / parts);
    return most + most / 8;
}

u64 most_used(const rusage &used) {
#ifdef __APPLE__
    return u64(used.ru_maxrss);
#else
    return u64(used.ru_maxrss) * 1024;
#endif
}

}  // namespace

std::string make_parts(const part_work &work, std::vector<std::string> *objects) {
    const unsigned parts = unsigned(work.code / code_of_a_part + 1), at_once = work.at_once ? work.at_once : processors();
    const std::string maker = to_string(getpid());
    u64 needed = memory_needed(work.code, parts);
    std::map<int, unsigned> running;                  // the parts by their processes
    std::string wrong;

    // The first part always has room. The others have it when what is free, with what the running ones already have, is
    // enough for all of them at their largest.
    auto room = [&] {
        u64 has = free_memory();
        if (running.empty() || !has)
            return true;
        for (const auto &[process, part] : running)
            has += memory_of(process);
        return has / (running.size() + 1) >= needed;
    };
    auto start = [&](unsigned part) {
        const std::string which = to_string(part) + "/" + to_string(parts);
        objects->push_back(work.folder + "/" + to_string(part) + ".o");
        std::vector<llvm::StringRef> words = {work.translator, "--entries", "--maker", maker, "--part", which};
        words.insert(words.end(), work.options.begin(), work.options.end());
        words.insert(words.end(), {work.input, objects->back()});
        const llvm::sys::ProcessInfo made = llvm::sys::ExecuteNoWait(work.translator, words, std::nullopt, {}, 0, &wrong);
        if (made.Pid != llvm::sys::ProcessInfo::InvalidPid)
            running[made.Pid] = part;
        else if (wrong.empty())
            wrong = work.translator + " cannot be started";
    };

    while (wrong.empty() && (objects->size() < parts || !running.empty())) {
        const bool more = objects->size() < parts && running.size() < at_once;
        if (more && room()) {
            start(unsigned(objects->size()) + 1);
            continue;
        }
        int status;
        rusage used;
        const int ended = wait4(-1, &status, more ? WNOHANG : 0, &used);
        if (!ended) {
            std::this_thread::sleep_for(a_moment);    // others may give memory back
        } else if (ended < 0) {
            if (errno != EINTR)
                wrong = std::string("the parts cannot be waited for: ") + std::strerror(errno);
        } else if (const auto part = running.find(ended); part != running.end()) {
            needed = std::max(needed, most_used(used));
            if (status)
                wrong = "part " + to_string(part->second) + " of " + to_string(parts) +
                        (WIFSIGNALED(status) ? " was stopped by signal " + to_string(WTERMSIG(status)) : " failed");
            running.erase(part);
        }
    }
    for (const auto &[process, part] : running)       // of no use without the one that failed
        kill(process, SIGKILL);
    for (const auto &[process, part] : running)
        while (waitpid(process, nullptr, 0) < 0 && errno == EINTR) {}
    return wrong;
}

void end_with(int maker) {
    std::thread([maker] {
        while (getppid() == maker)
            std::this_thread::sleep_for(a_moment);
        _exit(1);
    }).detach();
}

}  // namespace p18
