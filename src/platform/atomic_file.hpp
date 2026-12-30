#pragma once
#include <cstdio>
#include <filesystem>
#include <string>
#ifdef _WIN32
#include "windows_api.hpp"
#else
#include <unistd.h>
#endif

namespace venn {
// Só troca o destino depois de gravar e sincronizar um temporário exclusivo no mesmo volume.
inline bool writeAtomic(const std::filesystem::path& path, const std::string& data) {
#ifdef _WIN32
    auto temporary = path;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetCurrentThreadId()) + L".tmp";
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD count = 0;
    const bool written = data.size() <= MAXDWORD && WriteFile(file, data.data(), DWORD(data.size()), &count, nullptr)
                         && count == data.size() && FlushFileBuffers(file);
    if (CloseHandle(file) && written && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temporary.c_str());
#else
    auto temporary = path.string() + ".XXXXXX";
    const int fd = mkstemp(temporary.data());
    if (fd < 0) return false;
    bool written = false;
    if (auto* file = fdopen(fd, "wb")) {
        written = std::fwrite(data.data(), 1, data.size(), file) == data.size() &&
                  std::fflush(file) == 0 && fsync(fd) == 0;
        if (std::fclose(file) != 0) written = false;
    } else close(fd);
    if (written && std::rename(temporary.c_str(), path.c_str()) == 0) return true;
    std::remove(temporary.c_str());
#endif
    return false;
}
} // namespace venn
