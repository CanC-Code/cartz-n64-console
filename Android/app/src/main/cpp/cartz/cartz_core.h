#pragma once
#include <cstddef>
#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

// CARTZ2 Binary Container Constants
#define CARTZ2_PAGE_SIZE 65536u
#define CARTZ2_CACHE_SLOTS 8u

typedef enum {
    CARTZ_MODE_RAW         = 0,
    CARTZ_MODE_CONST       = 1,
    CARTZ_MODE_LZ_RANS     = 2,
    CARTZ_MODE_WORD32_RANS = 3,
    CARTZ_MODE_DPCM16_RANS   = 4,
    CARTZ_MODE_LOGIC_GRAMMAR = 5
} CartzPageMode;

typedef struct {
    uint8_t  sys_id;
    uint8_t  flags;
    uint32_t orig_size;
    uint32_t trimmed_size;
    uint32_t page_count;
    uint32_t crc32;
    uint32_t fnv1a;
    char     name[128];
    char     title[64];
    char     ext[16];
} CartzInfo;

typedef struct CartzStream CartzStream;

// Full-buffer pack / unpack APIs (used by cartz-studio & batch tools)
bool cartz2_pack(
    const uint8_t* raw, size_t raw_len,
    const char* filename,
    uint8_t** out_buf, size_t* out_len,
    CartzInfo* out_info
);

bool cartz2_unpack(
    const uint8_t* blob, size_t blob_len,
    uint8_t** out_buf, size_t* out_len,
    CartzInfo* out_info,
    char* err_buf, size_t err_buf_len
);

void cartz_free(void* ptr);

// Aligned Emulator Core Streaming API (O(1) random-access ROM bus reads)
CartzStream* cartz_stream_open_fd(int fd, CartzInfo* out_info);
CartzStream* cartz_stream_open_path(const char* path, CartzInfo* out_info);
size_t       cartz_stream_read(CartzStream* s, uint32_t rom_offset, void* dst, size_t len);
void         cartz_stream_close(CartzStream* s);

#ifdef __cplusplus
}
#endif
