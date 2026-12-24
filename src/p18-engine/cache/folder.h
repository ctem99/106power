// The folder in which a kept file is made: <kept file>.XXXXXX, beside it, on the same disk, so that the whole file can be
// renamed into its place.
//
// A maker that is stopped leaves its folder, and the next making of the same kept file removes it. What says that nobody
// works in a folder any more is its file "maker": the maker and all that it starts hold one lock on it (flock), which the
// system takes back when the last of them has ended, however that came about, and it has the name of the running system
// (machine.h), without which a free lock says nothing: another machine that has the folder over a network need not see the
// lock. So a folder stays whose maker cannot be told to be gone:
//   - one made by another machine, or by this one before it was started again, which looks the same;
//   - one with no such file, or an empty one: a maker that was stopped in the moment before it had written it, a system
//     whose name is not known, or files that cannot be locked;
//   - one of another user.
#pragma once
#include <string>

namespace p18 {

class work_folder {
public:
    work_folder() = default;
    work_folder(const work_folder &) = delete;
    ~work_folder();                                   // removes it, with what is in it
    std::string make(const std::string &kept);        // what went wrong, "" when nothing

    std::string path;

private:
    int parent = -1, folder = -1, lock = -1;
};

// Removes the folders of this kept file that nobody works in any more.
void remove_stopped(const std::string &kept);

}  // namespace p18
