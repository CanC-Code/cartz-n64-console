#include "n64_os_types_cpp.h"
#include "cartz/cartz_core.h"
#include <android/log.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#define LOG_TAG "CartZ_PI"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

enum class RomBackingMode {
    NONE = 0,
    CARTZ2,
    RAW_Z64,
    RAW_N64,
    RAW_V64
};

static std::mutex g_cartzMutex;
static CartzStream* g_cartzStream = nullptr;
static CartzInfo g_cartzInfo{};
static FILE* g_rawFp = nullptr;
static uint64_t g_rawSize = 0;
static RomBackingMode g_backingMode = RomBackingMode::NONE;
static std::string g_mountedPath;

static void close_locked() {
    if (g_cartzStream) {
        cartz_stream_close(g_cartzStream);
        g_cartzStream = nullptr;
    }
    if (g_rawFp) {
        std::fclose(g_rawFp);
        g_rawFp = nullptr;
    }
    g_rawSize = 0;
    g_backingMode = RomBackingMode::NONE;
    g_mountedPath.clear();
}

extern "C" bool Cartz_MountRom(const char* rom_path) {
    if (!rom_path || !rom_path[0]) return false;
    std::lock_guard<std::mutex> lock(g_cartzMutex);
    close_locked();

    FILE* probe = std::fopen(rom_path, "rb");
    if (!probe) {
        LOGE("Cartz_MountRom cannot open: %s", rom_path);
        return false;
    }
    uint8_t magic[6] = {0};
    size_t n = std::fread(magic, 1, 6, probe);
    std::fseek(probe, 0, SEEK_END);
    long fsize = std::ftell(probe);
    std::fclose(probe);

    if (n < 4 || fsize <= 0) {
        LOGE("Cartz_MountRom file too small: %s", rom_path);
        return false;
    }

    if (n >= 6 && std::memcmp(magic, "CARTZ2", 6) == 0) {
        CartzInfo info{};
        CartzStream* s = cartz_stream_open(rom_path, &info);
        if (!s) {
            LOGE("Cartz_MountRom failed to open CARTZ2: %s", rom_path);
            return false;
        }
        g_cartzStream = s;
        g_cartzInfo = info;
        g_backingMode = RomBackingMode::CARTZ2;
        g_mountedPath = rom_path;
        LOGI("Mounted .cartz ROM: %s (orig_size=%llu, crc32=%08X, fnv1a=%08X)",
             rom_path,
             (unsigned long long)info.orig_size,
             info.crc32,
             info.fnv1a);
        return true;
    }

    FILE* fp = std::fopen(rom_path, "rb");
    if (!fp) return false;

    uint32_t m32 = ((uint32_t)magic[0] << 24) | ((uint32_t)magic[1] << 16) |
                   ((uint32_t)magic[2] << 8)  | (uint32_t)magic[3];
    if (m32 == 0x40123780u) {
        g_backingMode = RomBackingMode::RAW_N64;
    } else if (m32 == 0x37804012u) {
        g_backingMode = RomBackingMode::RAW_V64;
    } else {
        g_backingMode = RomBackingMode::RAW_Z64;
    }

    g_rawFp = fp;
    g_rawSize = (uint64_t)fsize;
    g_mountedPath = rom_path;
    LOGI("Mounted raw N64 ROM: %s (mode=%d, size=%llu)",
         rom_path, (int)g_backingMode, (unsigned long long)g_rawSize);
    return true;
}

extern "C" void Cartz_UnmountRom(void) {
    std::lock_guard<std::mutex> lock(g_cartzMutex);
    close_locked();
}

extern "C" void ResourceMgr_HandleDma(void* dramAddr, u32 devAddr, u32 size) {
    if (!dramAddr || size == 0) return;
    std::lock_guard<std::mutex> lock(g_cartzMutex);

    if (g_backingMode == RomBackingMode::CARTZ2 && g_cartzStream) {
        if (!cartz_stream_read(g_cartzStream, (uint64_t)devAddr, dramAddr, (size_t)size)) {
            LOGE("cartz_stream_read failed at devAddr=0x%08X size=%u", devAddr, size);
            std::memset(dramAddr, 0, size);
        }
        return;
    }

    if (!g_rawFp || g_backingMode == RomBackingMode::NONE) {
        std::memset(dramAddr, 0, size);
        return;
    }

    uint8_t* dst = static_cast<uint8_t*>(dramAddr);
    uint64_t off = (uint64_t)devAddr;
    if (off >= g_rawSize) {
        std::memset(dst, 0, size);
        return;
    }

    size_t to_read = (size_t)std::min<uint64_t>(size, g_rawSize - off);
    if (to_read < size) {
        std::memset(dst + to_read, 0, size - to_read);
    }

    if (g_backingMode == RomBackingMode::RAW_Z64) {
        if (std::fseek(g_rawFp, (long)off, SEEK_SET) != 0 ||
            std::fread(dst, 1, to_read, g_rawFp) != to_read) {
            std::memset(dst, 0, size);
        }
        return;
    }

    // Byte-swap .n64 (word-swapped) or .v64 (halfword-swapped) into big-endian .z64 layout
    uint64_t aligned_start = off & ~3ULL;
    uint64_t aligned_end = (off + to_read + 3ULL) & ~3ULL;
    size_t span = (size_t)(aligned_end - aligned_start);
    std::vector<uint8_t> tmp(span);
    if (std::fseek(g_rawFp, (long)aligned_start, SEEK_SET) != 0 ||
        std::fread(tmp.data(), 1, span, g_rawFp) != span) {
        std::memset(dst, 0, size);
        return;
    }

    for (size_t i = 0; i < to_read; ++i) {
        uint64_t cur = off + i;
        uint64_t phys = (g_backingMode == RomBackingMode::RAW_N64) ? (cur ^ 3ULL) : (cur ^ 1ULL);
        dst[i] = tmp[(size_t)(phys - aligned_start)];
    }
}
    if (to_read < size) {
        std::memset(dst + to_read, 0, size - to_read);
    }

    if (g_backingMode == RomBackingMode::RAW_Z64) {
        if (std::fseek(g_rawFp, (long)off, SEEK_SET) != 0 ||
            std::fread(dst, 1, to_read, g_rawFp) != to_read) {
            std::memset(dst, 0, size);
        }
        return;
    }

    uint64_t aligned_start = off & ~3ULL;
    uint64_t aligned_end = (off + to_read + 3ULL) & ~3ULL;
    size_t span = (size_t)(aligned_end - aligned_start);
    std::vector<uint8_t> tmp(span);
    if (std::fseek(g_rawFp, (long)aligned_start, SEEK_SET) != 0 ||
        std::fread(tmp.data(), 1, span, g_rawFp) != span) {
        std::memset(dst, 0, size);
        return;
    }

    for (size_t i = 0; i < to_read; ++i) {
        uint64_t cur = off + i;
        uint64_t phys = (g_backingMode == RomBackingMode::RAW_N64) ? (cur ^ 3ULL) : (cur ^ 1ULL);
        dst[i] = tmp[(size_t)(phys - aligned_start)];
    }
}
