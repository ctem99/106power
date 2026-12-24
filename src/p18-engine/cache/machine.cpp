#include "cache/machine.h"

#include <llvm/Support/Threading.h>

#include <algorithm>
#include <fstream>
#include <sstream>

#include <unistd.h>
#ifdef __APPLE__
#include <libproc.h>
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif

namespace p18 {

unsigned processors() { return std::max(1u, llvm::hardware_concurrency().compute_thread_count()); }

#ifdef __APPLE__

std::string running_system() {
    char name[64];
    size_t size = sizeof name;
    return sysctlbyname("kern.bootsessionuuid", name, &size, nullptr, 0) || !size ? "" : std::string(name, size - 1);
}

u64 free_memory() {
    vm_statistics_data_t all;
    mach_msg_type_number_t count = HOST_VM_INFO_COUNT;
    if (host_statistics(mach_host_self(), HOST_VM_INFO, reinterpret_cast<host_info_t>(&all), &count) != KERN_SUCCESS)
        return 0;
    return (u64{all.free_count} + all.inactive_count) * u64(getpagesize());
}

u64 memory_of(int process) {
    proc_taskinfo info;
    return proc_pidinfo(process, PROC_PIDTASKINFO, 0, &info, sizeof info) == int(sizeof info) ? info.pti_resident_size : 0;
}

#else

static std::string line_of(const std::string &path) {
    std::ifstream file(path);
    std::string line;
    std::getline(file, line);
    return line;
}

// The number behind a name at the start of a line, as /proc/meminfo and memory.stat have them.
static bool number_of(const std::string &path, const std::string &name, u64 *value) {
    std::ifstream file(path);
    for (std::string line; std::getline(file, line);)
        if (line.compare(0, name.size(), name) == 0)
            return bool(std::istringstream(line.substr(name.size())) >> *value);
    return false;
}

static bool number_in(const std::string &path, u64 *value) { return bool(std::istringstream(line_of(path)) >> *value); }

std::string running_system() { return line_of("/proc/sys/kernel/random/boot_id"); }

u64 free_memory() {
    u64 least = 0;
    if (!number_of("/proc/meminfo", "MemAvailable:", &least))
        return 0;
    least *= 1024;
    std::ifstream file("/proc/self/cgroup");
    std::string group;
    while (std::getline(file, group) && group.compare(0, 3, "0::") != 0)
        group.clear();
    if (group.empty())
        return least;
    for (group = "/sys/fs/cgroup" + group.substr(3);; group.resize(group.rfind('/'))) {
        while (group.back() == '/')
            group.pop_back();
        u64 used = 0, old = 0;
        if (number_in(group + "/memory.current", &used)) {
            // file pages not used lately are given back before anything else, so they count as free
            number_of(group + "/memory.stat", "inactive_file ", &old);
            used -= std::min(used, old);
            for (const char *limit : {"/memory.max", "/memory.high"})
                if (u64 most; number_in(group + limit, &most))      // "max" when there is none
                    least = std::min(least, most - std::min(most, used));
        }
        if (group == "/sys/fs/cgroup" || group.empty())
            return std::max<u64>(least, 1);
    }
}

u64 memory_of(int process) {
    u64 all = 0, here = 0;
    std::istringstream(line_of("/proc/" + std::to_string(process) + "/statm")) >> all >> here;
    return here * u64(sysconf(_SC_PAGESIZE));
}

#endif

}  // namespace p18
