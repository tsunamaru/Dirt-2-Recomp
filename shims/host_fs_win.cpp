#include "host_fs.h"

#include <windows.h>

namespace shim {

int open_directory(const char* path) {
    const HANDLE h = CreateFileA(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        errno = GetLastError() == ERROR_ACCESS_DENIED ? EACCES : ENOENT;
        return -1;
    }
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(h), _O_RDONLY | _O_NOINHERIT);
    if (fd < 0) CloseHandle(h);
    return fd;
}

uint64_t file_index(int fd) {
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(reinterpret_cast<HANDLE>(_get_osfhandle(fd)), &info)) return 0;
    return uint64_t(info.nFileIndexHigh) << 32 | info.nFileIndexLow;
}

bool host_truncate(int fd, int64_t size) {
    FILE_END_OF_FILE_INFO info;
    info.EndOfFile.QuadPart = size;
    return SetFileInformationByHandle(reinterpret_cast<HANDLE>(_get_osfhandle(fd)), FileEndOfFileInfo, &info, sizeof info);
}

}  // namespace shim
