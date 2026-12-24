#include "cache/folder.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cache/machine.h"

namespace p18 {

namespace {

const char mark[] = "maker";
constexpr int folder_only = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

std::string parent_of(const std::string &kept) {
    const size_t slash = kept.rfind('/');
    return slash == std::string::npos ? "." : kept.substr(0, slash + 1);
}
std::string name_of(const std::string &path) { return path.substr(path.rfind('/') + 1); }

std::vector<std::string> names_in(int folder) {
    std::vector<std::string> names;
    // a descriptor of its own, as closedir closes it and reading moves it
    const int again = openat(folder, ".", folder_only);
    if (DIR *all = again < 0 ? nullptr : fdopendir(again)) {
        while (const dirent *one = readdir(all))
            if (std::strcmp(one->d_name, ".") && std::strcmp(one->d_name, ".."))
                names.push_back(one->d_name);
        closedir(all);
    } else if (again >= 0) {
        close(again);
    }
    return names;
}

// The file that says whether it is in use goes last, so that a removal that is stopped too is gone on with by the next one.
void remove(int parent, int folder, const std::string &name) {
    for (const std::string &file : names_in(folder))
        if (file != mark)
            unlinkat(folder, file.c_str(), 0);
    unlinkat(folder, mark, 0);
    unlinkat(parent, name.c_str(), AT_REMOVEDIR);
}

// Whether nobody works in the folder; `lock` keeps then all others away from it.
bool stopped(int folder, int *lock) {
    struct stat s;
    if (fstat(folder, &s) || s.st_uid != geteuid())
        return false;
    *lock = openat(folder, mark, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (*lock < 0 || fstat(*lock, &s) || !S_ISREG(s.st_mode) || s.st_uid != geteuid())
        return false;
    // the name before the lock: a maker that is about to lock its file has written none yet, and is not disturbed
    const std::string wanted = running_system();
    std::string found(wanted.size() + 1, 0);
    const ssize_t size = pread(*lock, found.data(), found.size(), 0);
    found.resize(size > 0 ? size_t(size) : 0);
    return !wanted.empty() && found == wanted && !flock(*lock, LOCK_EX | LOCK_NB);
}

}  // namespace

std::string work_folder::make(const std::string &kept) {
    path = kept + ".XXXXXX";
    parent = open(parent_of(kept).c_str(), folder_only & ~O_NOFOLLOW);
    if (parent < 0 || !mkdtemp(path.data())) {
        const std::string why = std::strerror(errno);
        path.clear();
        return kept + ".XXXXXX cannot be made: " + why;
    }
    folder = open(path.c_str(), folder_only);
    // no O_CLOEXEC: what the maker starts writes into the folder too, and holds the lock with it
    lock = folder < 0 ? -1 : openat(folder, mark, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (lock < 0)
        return path + "/" + mark + " cannot be made: " + std::strerror(errno);
    // the name only once the lock is held: with it in the file, a free lock means that the maker is gone
    if (const std::string system = running_system(); !flock(lock, LOCK_EX | LOCK_NB) && write(lock, system.data(), system.size()) < 0)
        return path + "/" + mark + " cannot be written: " + std::strerror(errno);
    return "";
}

work_folder::~work_folder() {
    if (folder >= 0)
        remove(parent, folder, name_of(path));
    else if (!path.empty())
        rmdir(path.c_str());
    for (int file : {lock, folder, parent})
        if (file >= 0)
            close(file);
}

void remove_stopped(const std::string &kept) {
    const int parent = open(parent_of(kept).c_str(), folder_only & ~O_NOFOLLOW);
    if (parent < 0)
        return;
    const std::string begin = name_of(kept) + ".";
    for (const std::string &name : names_in(parent)) {
        if (name.size() != begin.size() + 6 || name.compare(0, begin.size(), begin) != 0)
            continue;
        const int folder = openat(parent, name.c_str(), folder_only);
        int lock = -1;
        if (folder >= 0 && stopped(folder, &lock))
            remove(parent, folder, name);
        for (int file : {lock, folder})
            if (file >= 0)
                close(file);
    }
    close(parent);
}

}  // namespace p18
