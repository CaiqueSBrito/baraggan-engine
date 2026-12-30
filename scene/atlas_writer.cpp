#include <cerrno>
#include <cstddef>
#include <cstdint>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {
bool emit(intptr_t file, const std::byte* data, size_t size) {
    while (size) {
#ifdef _WIN32
        DWORD count;
        if (!WriteFile(reinterpret_cast<HANDLE>(file), data, static_cast<DWORD>(size), &count, nullptr)) {
            return false;
        }
#else
        const auto count = write(static_cast<int>(file), data, size);
        if (count < 0) {
            if (errno == EINTR) continue;
            return false;
        }
#endif
        if (!count) {
            errno = EIO;
            return false;
        }
        data += count;
        size -= count;
    }
    return true;
}
}

// VG10: mapas residentes por canal, mips pequenos por canal, luz, céu e pares sob demanda.
extern "C" int write_atlas(intptr_t file, const std::byte* const* pages, uint32_t layers, uint32_t resident,
                           size_t full, size_t small, const std::byte* light, size_t lightBytes,
                           const std::byte* const* sky, size_t skyBytes) {
    for (unsigned channel = 0; channel < 2; ++channel)
        for (uint32_t i = 0; i < resident; ++i)
            if (!emit(file, pages[2*i + channel], full)) return -1;
    for (unsigned channel = 0; channel < 2; ++channel)
        for (uint32_t i = resident; i < layers; ++i)
            if (!emit(file, pages[2*i + channel] + (full - small), small)) return -1;
    if (!emit(file, light, lightBytes)) return -1;
    for (unsigned i = 0; i < 3; ++i)
        if (!emit(file, sky[i], skyBytes)) return -1;
    for (uint32_t i = 2*resident; i < 2*layers; ++i)
        if (!emit(file, pages[i], full)) return -1;
    return 0;
}
