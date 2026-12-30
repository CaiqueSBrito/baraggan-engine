#pragma once

#include <filesystem>
#include <span>
#ifdef _WIN32
#include "windows_api.hpp"
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace venn {
// Pacotes publicados por substituição: a vista continua apontando para a mesma versão até o último uso.
class MappedFile {
public:
    explicit MappedFile(const std::filesystem::path& path, size_t limit = SIZE_MAX) {
#ifdef _WIN32
        const auto file = CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ | FILE_SHARE_DELETE,
                                      nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        if (file == INVALID_HANDLE_VALUE) return;
        LARGE_INTEGER size{};
        if (GetFileSizeEx(file,&size) && size.QuadPart > 0 && uint64_t(size.QuadPart) <= limit) {
            if (const auto mapping = CreateFileMappingW(file,nullptr,PAGE_READONLY,0,0,nullptr)) {
                if (const auto data = MapViewOfFile(mapping,FILE_MAP_READ,0,0,0))
                    bytes = {static_cast<const unsigned char*>(data),size_t(size.QuadPart)};
                CloseHandle(mapping);
            }
        }
        CloseHandle(file);
#else
        const int file = ::open(path.c_str(),O_RDONLY | O_CLOEXEC);
        if (file < 0) return;
        struct stat info{};
        if (::fstat(file,&info) == 0 && info.st_size > 0 && uint64_t(info.st_size) <= limit) {
            auto data = ::mmap(nullptr,size_t(info.st_size),PROT_READ,MAP_PRIVATE,file,0);
            if (data != MAP_FAILED) bytes = {static_cast<const unsigned char*>(data),size_t(info.st_size)};
        }
        ::close(file);
#endif
    }
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    ~MappedFile() {
        if (bytes.empty()) return;
#ifdef _WIN32
        UnmapViewOfFile(bytes.data());
#else
        ::munmap(const_cast<unsigned char*>(bytes.data()),bytes.size());
#endif
    }
    std::span<const unsigned char> view() const { return bytes; }
private:
    std::span<const unsigned char> bytes;
};
}
