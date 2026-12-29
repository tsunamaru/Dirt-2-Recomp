// The few POSIX file calls the shims need that Windows spells differently.
// Windows' own API stays in host_fs_win.cpp: windows.h defines macros with the
// names of the constants and imports the shims declare.
#pragma once

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <string>

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#endif

namespace shim {

inline int host_mkdir(const char* path) {
#if defined(_WIN32)
    return ::_mkdir(path);
#else
    return ::mkdir(path, 0755);
#endif
}

#if defined(_WIN32)
// open() for a directory, which the CRT refuses: a descriptor for fstat only.
int open_directory(const char* path);
// What st_ino is elsewhere (the CRT leaves it 0).
uint64_t file_index(int fd);
// Sets the file's size, keeping its position. The CRT's ftruncate() writes zeros
// up to a larger size: 2 GB for the replay file at every race start.
bool host_truncate(int fd, int64_t size);

// The VFS joins and compares host paths with forward slashes, which Windows accepts.
inline std::string host_slashes(std::string p) {
    for (char& c : p)
        if (c == '\\') c = '/';
    return p;
}
#else
inline uint64_t file_index(int fd) {
    struct stat st;
    return ::fstat(fd, &st) == 0 ? uint64_t(st.st_ino) : 0;
}
inline bool host_truncate(int fd, int64_t size) { return ::ftruncate(fd, off_t(size)) == 0; }
inline std::string host_slashes(std::string p) { return p; }
#endif

}  // namespace shim
