#include "cartz_core.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>

static constexpr uint8_t MAGIC_V2[6] = {'C','A','R','T','Z','2'};
static constexpr size_t  HEADER_SIZE = 32;
static constexpr uint8_t FLAG_TRIM_FF = 0x08;
static constexpr uint8_t FLAG_TRIM_00 = 0x10;
static constexpr uint8_t FLAG_N64_V64 = 0x20;
static constexpr uint8_t FLAG_N64_N64 = 0x40;

#pragma pack(push, 1)
struct PageEntry {
    uint32_t offset;      // Relative to payload start
    uint16_t stored_size; // 0 means 65536 bytes (raw full page)
    uint8_t  mode;        // CartzPageMode
    uint8_t  page_hash;   // Fast 8-bit integrity check
};
#pragma pack(pop)
static_assert(sizeof(PageEntry) == 8, "PageEntry must be 8 bytes");

// ---- Checksums (Self-contained IEEE 802.3 CRC32 & FNV-1a) ----
static uint32_t compute_crc32(const uint8_t* data, size_t len) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        init = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i)
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

static uint32_t compute_fnv1a(const uint8_t* data, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; ++i) {
        h ^= data[i];
        h *= 16777619u;
    }
    return h;
}

static uint8_t compute_page_hash8(const uint8_t* data, size_t len) {
    uint32_t h = compute_fnv1a(data, len);
    return static_cast<uint8_t>((h ^ (h >> 8) ^ (h >> 16) ^ (h >> 24)) & 0xFFu);
}

static void write_u16(uint8_t* p, uint16_t v) {
    p[0] = v & 0xFFu; p[1] = (v >> 8) & 0xFFu;
}
static void write_u32(uint8_t* p, uint32_t v) {
    p[0] = v & 0xFFu; p[1] = (v >> 8) & 0xFFu;
    p[2] = (v >> 16) & 0xFFu; p[3] = (v >> 24) & 0xFFu;
}
static uint16_t read_u16(const uint8_t* p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static uint32_t read_u32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// ---- N64 Endianness Normalization ----
static void swap_v64(uint8_t* b, size_t n) {
    for (size_t i = 0; i + 1 < n; i += 2) std::swap(b[i], b[i + 1]);
}
static void swap_n64_le(uint8_t* b, size_t n) {
    for (size_t i = 0; i + 3 < n; i += 4) {
        std::swap(b[i], b[i + 3]);
        std::swap(b[i + 1], b[i + 2]);
    }
}

// ---- System Detection ----
static uint8_t ext_to_sys(const std::string& ext) {
    if (ext == "gb") return 1;
    if (ext == "gbc") return 2;
    if (ext == "gba") return 3;
    if (ext == "nes" || ext == "fds" || ext == "unf") return 4;
    if (ext == "snes" || ext == "sfc" || ext == "smc") return 5;
    if (ext == "n64" || ext == "z64" || ext == "v64") return 6;
    if (ext == "md" || ext == "gen" || ext == "smd" || ext == "32x") return 7;
    if (ext == "sms") return 8;
    if (ext == "gg") return 9;
    if (ext == "nds") return 10;
    if (ext == "pce") return 11;
    if (ext == "ngp" || ext == "ngc") return 12;
    if (ext == "ws" || ext == "wsc") return 13;
    if (ext == "lnx") return 14;
    if (ext == "a26" || ext == "a78") return 15;
    return 0;
}

static std::string clean_ascii(const uint8_t* p, size_t n) {
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        if (p[i] == 0) break;
        if (p[i] >= 32 && p[i] < 127 && p[i] != '"' && p[i] != '\\') s.push_back((char)p[i]);
    }
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

static void detect_rom(const uint8_t* d, size_t len, const std::string& ext, uint8_t& sys, std::string& title, std::string& out_ext) {
    sys = ext_to_sys(ext);
    out_ext = ext.empty() ? "bin" : ext;
    if (len >= 4 && d[0]==0x4E && d[1]==0x45 && d[2]==0x53 && d[3]==0x1A) {
        sys = 4; out_ext = (ext == "unf") ? "unf" : "nes";
    } else if (len >= 4 && ((d[0]==0x80&&d[1]==0x37&&d[2]==0x12&&d[3]==0x40)||(d[0]==0x37&&d[1]==0x80&&d[2]==0x40&&d[3]==0x12)||(d[0]==0x40&&d[1]==0x12&&d[2]==0x37&&d[3]==0x80))) {
        sys = 6; out_ext = (ext=="v64"||ext=="n64") ? ext : "z64";
        if (len >= 0x34) {
            uint8_t h[0x34];
            std::memcpy(h, d, 0x34);
            if (h[0]==0x37) swap_v64(h, 0x34);
            else if (h[0]==0x40) swap_n64_le(h, 0x34);
            title = clean_ascii(h + 0x20, 20);
        }
    } else if (len >= 0x150 && d[0x104]==0xCE && d[0x105]==0xED && d[0x106]==0x66 && d[0x107]==0x66) {
        sys = (d[0x143] & 0x80) ? 2 : 1;
        out_ext = (sys == 2) ? "gbc" : "gb";
        title = clean_ascii(d + 0x134, 15);
    } else if (len >= 0xC0 && d[0x04]==0x24 && d[0x05]==0xFF && d[0x06]==0xAE && d[0x07]==0x51) {
        sys = 3; out_ext = "gba";
        title = clean_ascii(d + 0xA0, 12);
    } else if (len >= 0x160 && d[0xC0]==0x24 && d[0xC1]==0xFF && d[0xC2]==0xAE && d[0xC3]==0x51 && ext=="nds") {
        sys = 10; out_ext = "nds";
        title = clean_ascii(d, 12);
    } else if (len >= 0x150 && std::memcmp(d+0x100, "SEGA", 4) == 0) {
        sys = 7; out_ext = (ext=="gen"||ext=="32x") ? ext : "md";
        title = clean_ascii(d + 0x120, 48);
    } else if (len >= 0x8000 && std::memcmp(d+0x7FF0, "TMR SEGA", 8) == 0) {
        sys = (ext=="gg") ? 9 : 8; out_ext = (sys==9) ? "gg" : "sms";
    } else if (len >= 4 && std::memcmp(d, "LYNX", 4) == 0) {
        sys = 14; out_ext = "lnx";
        if (len >= 0x2A) title = clean_ascii(d+0x0A, 32);
    }
}

// ---- Reversible Cartridge Domain Filters ----
static void filter_word32_forward(const uint8_t* src, size_t n, std::vector<uint8_t>& dst) {
    dst.resize(n);
    size_t words = n / 4;
    for (size_t i = 0; i < words; ++i) {
        uint32_t w = ((uint32_t)src[i*4] << 24) | ((uint32_t)src[i*4+1] << 16) |
                     ((uint32_t)src[i*4+2] << 8) | (uint32_t)src[i*4+3];
        uint32_t op = w >> 26;
        if (op == 2u || op == 3u) { // MIPS J / JAL relative target delta
            uint32_t target = w & 0x03FFFFFFu;
            uint32_t rel = (target - (uint32_t)i) & 0x03FFFFFFu;
            w = (op << 26) | rel;
        }
        dst[i]             = (uint8_t)(w >> 24);
        dst[words + i]     = (uint8_t)(w >> 16);
        dst[words * 2 + i] = (uint8_t)(w >> 8);
        dst[words * 3 + i] = (uint8_t)(w & 0xFFu);
    }
    for (size_t rem = words * 4; rem < n; ++rem) dst[rem] = src[rem];
}

static void filter_word32_inverse(const uint8_t* src, size_t n, uint8_t* dst) {
    size_t words = n / 4;
    for (size_t i = 0; i < words; ++i) {
        uint32_t w = ((uint32_t)src[i] << 24) | ((uint32_t)src[words + i] << 16) |
                     ((uint32_t)src[words * 2 + i] << 8) | (uint32_t)src[words * 3 + i];
        uint32_t op = w >> 26;
        if (op == 2u || op == 3u) {
            uint32_t rel = w & 0x03FFFFFFu;
            uint32_t target = (rel + (uint32_t)i) & 0x03FFFFFFu;
            w = (op << 26) | target;
        }
        dst[i*4]     = (uint8_t)(w >> 24);
        dst[i*4 + 1] = (uint8_t)(w >> 16);
        dst[i*4 + 2] = (uint8_t)(w >> 8);
        dst[i*4 + 3] = (uint8_t)(w & 0xFFu);
    }
    for (size_t rem = words * 4; rem < n; ++rem) dst[rem] = src[rem];
}

static void filter_dpcm16_forward(const uint8_t* src, size_t n, std::vector<uint8_t>& dst) {
    dst.resize(n);
    size_t samples = n / 2;
    uint16_t prev = 0;
    for (size_t i = 0; i < samples; ++i) {
        uint16_t cur = ((uint16_t)src[i*2] << 8) | (uint16_t)src[i*2 + 1];
        uint16_t diff = (uint16_t)(cur - prev);
        dst[i*2]     = (uint8_t)(diff >> 8);
        dst[i*2 + 1] = (uint8_t)(diff & 0xFFu);
        prev = cur;
    }
    if (n & 1) dst[n - 1] = src[n - 1];
}

static void filter_dpcm16_inverse(const uint8_t* src, size_t n, uint8_t* dst) {
    size_t samples = n / 2;
    uint16_t prev = 0;
    for (size_t i = 0; i < samples; ++i) {
        uint16_t diff = ((uint16_t)src[i*2] << 8) | (uint16_t)src[i*2 + 1];
        uint16_t cur = (uint16_t)(prev + diff);
        dst[i*2]     = (uint8_t)(cur >> 8);
        dst[i*2 + 1] = (uint8_t)(cur & 0xFFu);
        prev = cur;
    }
    if (n & 1) dst[n - 1] = src[n - 1];
}

// ---- Custom CARTZ2 Codec: 64KB Sliding-Window LZ77 + 12-bit rANS Entropy Coder ----
static constexpr uint32_t RANS_BITS  = 12;
static constexpr uint32_t RANS_SCALE = 1u << RANS_BITS; // 4096
static constexpr uint32_t RANS_L     = 1u << 23;

static void lz77_encode(const uint8_t* src, size_t n, std::vector<uint8_t>& out) {
    // Byte-aligned LZ77 token stream:
    // Control byte: bit 7 == 0 -> literal run of (ctrl + 1) bytes (1..128)
    //               bit 7 == 1 -> match: len = ((ctrl & 0x7F) + 3) (3..130), followed by 2-byte LE offset (1..65535)
    out.clear();
    out.reserve(n);
    std::vector<int32_t> head(65536, -1);
    std::vector<int32_t> prev(n, -1);

    size_t pos = 0;
    size_t lit_start = 0;

    auto flush_literals = [&](size_t end_pos) {
        while (lit_start < end_pos) {
            size_t chunk = std::min<size_t>(128, end_pos - lit_start);
            out.push_back((uint8_t)(chunk - 1));
            out.insert(out.end(), src + lit_start, src + lit_start + chunk);
            lit_start += chunk;
        }
    };

    while (pos < n) {
        size_t best_len = 0;
        size_t best_off = 0;
        if (pos + 3 <= n) {
            uint32_t h = ((uint32_t)src[pos] * 2654435761u ^ ((uint32_t)src[pos+1] << 8) ^ src[pos+2]) & 0xFFFFu;
            int32_t cur = head[h];
            prev[pos] = cur;
            head[h] = (int32_t)pos;

            int chain = 0;
            size_t max_len = std::min<size_t>(130, n - pos);
            while (cur >= 0 && (pos - (size_t)cur) <= 65535 && chain < 32) {
                if (src[cur + best_len] == src[pos + best_len]) {
                    size_t l = 0;
                    while (l < max_len && src[cur + l] == src[pos + l]) ++l;
                    if (l >= 3 && l > best_len) {
                        best_len = l;
                        best_off = pos - (size_t)cur;
                        if (best_len == max_len) break;
                    }
                }
                cur = prev[cur];
                ++chain;
            }
        }

        if (best_len >= 3) {
            flush_literals(pos);
            out.push_back((uint8_t)(0x80u | (best_len - 3)));
            out.push_back((uint8_t)(best_off & 0xFFu));
            out.push_back((uint8_t)((best_off >> 8) & 0xFFu));
            for (size_t k = 1; k < best_len; ++k) {
                if (pos + k + 3 <= n) {
                    uint32_t h = ((uint32_t)src[pos+k] * 2654435761u ^ ((uint32_t)src[pos+k+1] << 8) ^ src[pos+k+2]) & 0xFFFFu;
                    prev[pos + k] = head[h];
                    head[h] = (int32_t)(pos + k);
                }
            }
            pos += best_len;
            lit_start = pos;
        } else {
            ++pos;
        }
    }
    flush_literals(n);
}

static bool lz77_decode(const uint8_t* src, size_t src_len, uint8_t* dst, size_t dst_len) {
    size_t sp = 0, dp = 0;
    while (sp < src_len) {
        uint8_t ctrl = src[sp++];
        if ((ctrl & 0x80u) == 0) {
            size_t run = (size_t)(ctrl & 0x7Fu) + 1;
            if (sp + run > src_len || dp + run > dst_len) return false;
            std::memcpy(dst + dp, src + sp, run);
            sp += run;
            dp += run;
        } else {
            size_t mlen = (size_t)(ctrl & 0x7Fu) + 3;
            if (sp + 2 > src_len || dp + mlen > dst_len) return false;
            size_t off = (size_t)src[sp] | ((size_t)src[sp + 1] << 8);
            sp += 2;
            if (off == 0 || off > dp) return false;
            for (size_t i = 0; i < mlen; ++i) {
                dst[dp] = dst[dp - off];
                ++dp;
            }
        }
    }
    return dp == dst_len;
}

static void normalize_freqs(const uint32_t raw_freq[256], uint16_t freq[256], uint16_t cum[256]) {
    uint64_t total = 0;
    for (int i = 0; i < 256; ++i) total += raw_freq[i];
    if (total == 0) {
        std::memset(freq, 0, 256 * sizeof(uint16_t));
        std::memset(cum, 0, 256 * sizeof(uint16_t));
        return;
    }
    uint32_t sum = 0;
    int max_sym = 0;
    for (int i = 0; i < 256; ++i) {
        if (raw_freq[i] == 0) {
            freq[i] = 0;
        } else {
            uint32_t f = (uint32_t)(((uint64_t)raw_freq[i] * RANS_SCALE) / total);
            if (f == 0) f = 1;
            freq[i] = (uint16_t)f;
            sum += f;
            if (freq[i] > freq[max_sym]) max_sym = i;
        }
    }
    while (sum > RANS_SCALE) {
        if (freq[max_sym] > 1) { freq[max_sym]--; sum--; }
        else {
            for (int i = 0; i < 256 && sum > RANS_SCALE; ++i)
                if (freq[i] > 1) { freq[i]--; sum--; }
        }
    }
    while (sum < RANS_SCALE) {
        freq[max_sym]++;
        sum++;
    }
    uint16_t c = 0;
    for (int i = 0; i < 256; ++i) {
        cum[i] = c;
        c += freq[i];
    }
}

static bool rans_compress(const uint8_t* src, size_t n, std::vector<uint8_t>& out) {
    if (n == 0) return false;
    uint32_t raw_freq[256] = {0};
    for (size_t i = 0; i < n; ++i) raw_freq[src[i]]++;

    uint16_t freq[256], cum[256];
    normalize_freqs(raw_freq, freq, cum);

    // Sparse frequency table header: [count_non_zero (uint8)] + count * [sym (uint8), freq (uint16 LE)]
    uint16_t nz = 0;
    for (int i = 0; i < 256; ++i) if (freq[i] > 0) nz++;
    if (nz == 0 || nz == 256) return false; // 256 distinct uniform symbols won't compress

    std::vector<uint8_t> bit_bytes;
    bit_bytes.reserve(n);
    uint32_t x = RANS_L;
    for (size_t i = n; i > 0; --i) {
        uint8_t s = src[i - 1];
        uint32_t f = freq[s];
        uint32_t x_max = ((RANS_L >> RANS_BITS) << 8) * f;
        while (x >= x_max) {
            bit_bytes.push_back((uint8_t)(x & 0xFFu));
            x >>= 8;
        }
        x = ((x / f) << RANS_BITS) + (x % f) + cum[s];
    }

    out.clear();
    out.reserve(1 + nz * 3 + 8 + bit_bytes.size());
    out.push_back((uint8_t)nz);
    for (int i = 0; i < 256; ++i) {
        if (freq[i] > 0) {
            out.push_back((uint8_t)i);
            out.push_back((uint8_t)(freq[i] & 0xFFu));
            out.push_back((uint8_t)((freq[i] >> 8) & 0xFFu));
        }
    }
    uint8_t tmp4[4];
    write_u32(tmp4, (uint32_t)n);
    out.insert(out.end(), tmp4, tmp4 + 4);
    write_u32(tmp4, x);
    out.insert(out.end(), tmp4, tmp4 + 4);
    for (size_t i = bit_bytes.size(); i > 0; --i)
        out.push_back(bit_bytes[i - 1]);

    return out.size() < n;
}

static bool rans_decompress(const uint8_t* src, size_t src_len, std::vector<uint8_t>& dst) {
    if (src_len < 10) return false;
    uint16_t nz = src[0];
    if (nz == 0) return false;
    size_t pos = 1 + (size_t)nz * 3;
    if (pos + 8 > src_len) return false;

    uint16_t freq[256] = {0}, cum[256] = {0};
    uint8_t lut[RANS_SCALE];
    uint32_t c = 0;
    for (uint16_t k = 0; k < nz; ++k) {
        uint8_t sym = src[1 + k * 3];
        uint16_t f = (uint16_t)src[1 + k * 3 + 1] | ((uint16_t)src[1 + k * 3 + 2] << 8);
        if (f == 0 || c + f > RANS_SCALE) return false;
        freq[sym] = f;
        cum[sym] = (uint16_t)c;
        std::memset(lut + c, sym, f);
        c += f;
    }
    if (c != RANS_SCALE) return false;

    uint32_t out_n = read_u32(src + pos);
    uint32_t x = read_u32(src + pos + 4);
    pos += 8;
    if (out_n > 262144u) return false;

    dst.resize(out_n);
    for (uint32_t i = 0; i < out_n; ++i) {
        uint32_t slot = x & (RANS_SCALE - 1u);
        uint8_t s = lut[slot];
        dst[i] = s;
        x = (uint32_t)freq[s] * (x >> RANS_BITS) + slot - (uint32_t)cum[s];
        while (x < RANS_L && pos < src_len) {
            x = (x << 8) | src[pos++];
        }
    }
    return true;
}

static void compress_lz_rans(const uint8_t* src, size_t n, std::vector<uint8_t>& out) {
    std::vector<uint8_t> tokens;
    lz77_encode(src, n, tokens);
    std::vector<uint8_t> entropy;
    if (rans_compress(tokens.data(), tokens.size(), entropy)) {
        out.resize(1 + entropy.size());
        out[0] = 1; // flag: rANS applied over LZ77 tokens
        std::memcpy(out.data() + 1, entropy.data(), entropy.size());
    } else {
        out.resize(1 + tokens.size());
        out[0] = 0; // flag: raw LZ77 tokens
        std::memcpy(out.data() + 1, tokens.data(), tokens.size());
    }
}

static bool decompress_lz_rans(const uint8_t* src, size_t src_len, uint8_t* dst, size_t dst_len) {
    if (src_len < 1) return false;
    if (src[0] == 1) {
        std::vector<uint8_t> tokens;
        if (!rans_decompress(src + 1, src_len - 1, tokens)) return false;
        return lz77_decode(tokens.data(), tokens.size(), dst, dst_len);
    }
    return lz77_decode(src + 1, src_len - 1, dst, dst_len);
}


// ---- Logic Sub-Square-Root Grammar Codec (MODE_LOGIC_GRAMMAR = 5) ----
// Factors 32-bit instructions/commands into (16-bit Action/Register Skeleton, 16-bit Context Operand)
// and induces a Re-Pair grammar of recurring logic sequences ("Sub-Square Roots").
static void compress_logic_grammar(const uint8_t* src, size_t n, std::vector<uint8_t>& out) {
    size_t words = n / 4;
    if (words < 256) { out.clear(); return; }

    std::vector<uint32_t> seq(words);
    std::vector<uint16_t> orig_skel(words), orig_ctx(words);
    std::vector<uint32_t> b_cnt(65536, 0);
    for (size_t i = 0; i < words; ++i) {
        uint16_t sk = (uint16_t)(((uint32_t)src[i*4] << 8) | (uint32_t)src[i*4 + 1]);
        uint16_t cx = (uint16_t)(((uint32_t)src[i*4 + 2] << 8) | (uint32_t)src[i*4 + 3]);
        seq[i] = sk;
        orig_skel[i] = sk;
        orig_ctx[i] = cx;
        b_cnt[sk]++;
    }
    std::vector<uint32_t> b_off(65536, 0);
    uint32_t run = 0;
    for (size_t k = 0; k < 65536; ++k) { b_off[k] = run; run += b_cnt[k]; }
    std::vector<uint8_t> ctx_hi(words), ctx_lo(words);
    for (size_t i = 0; i < words; ++i) {
        uint32_t pos_idx = b_off[orig_skel[i]]++;
        ctx_hi[pos_idx] = (uint8_t)(orig_ctx[i] >> 8);
        ctx_lo[pos_idx] = (uint8_t)(orig_ctx[i] & 0xFFu);
    }

    struct Rule { uint32_t a, b; };
    std::vector<Rule> rules;
    rules.reserve(256);

    // Fast flat hash table for bigram counts (symbol domain < 0x10200)
    std::vector<uint32_t> pair_key(16384, 0xFFFFFFFFu);
    std::vector<uint16_t> pair_cnt(16384, 0);

    for (uint32_t iter = 0; iter < 256; ++iter) {
        if (seq.size() < 32) break;
        std::fill(pair_key.begin(), pair_key.end(), 0xFFFFFFFFu);
        std::fill(pair_cnt.begin(), pair_cnt.end(), 0);

        uint32_t best_a = 0, best_b = 0;
        uint16_t best_c = 0;

        for (size_t i = 0; i + 1 < seq.size(); ++i) {
            uint32_t a = seq[i], b = seq[i + 1];
            uint32_t k = ((a & 0x1FFFFu) << 15) ^ (b & 0x1FFFFu);
            uint32_t h = (a * 2654435761u ^ (b * 40503u)) & 16383u;
            for (int probe = 0; probe < 16; ++probe) {
                uint32_t slot = (h + probe) & 16383u;
                if (pair_key[slot] == 0xFFFFFFFFu) {
                    pair_key[slot] = k;
                    pair_cnt[slot] = 1;
                    break;
                } else if (pair_key[slot] == k) {
                    uint16_t c = ++pair_cnt[slot];
                    if (c > best_c) { best_c = c; best_a = a; best_b = b; }
                    break;
                }
            }
        }

        if (best_c < 6) break;
        uint32_t sym = 0x10000u + (uint32_t)rules.size();
        rules.push_back({best_a, best_b});

        size_t w = 0;
        for (size_t r = 0; r < seq.size(); ) {
            if (r + 1 < seq.size() && seq[r] == best_a && seq[r + 1] == best_b) {
                seq[w++] = sym;
                r += 2;
            } else {
                seq[w++] = seq[r++];
            }
        }
        seq.resize(w);
    }

    if (rules.empty()) { out.clear(); return; }

    size_t flag_bytes = (seq.size() + 7) / 8;
    std::vector<uint8_t> sym_lo(seq.size()), sym_hi(seq.size()), sym_flg(flag_bytes, 0);
    for (size_t i = 0; i < seq.size(); ++i) {
        sym_lo[i] = (uint8_t)(seq[i] & 0xFFu);
        sym_hi[i] = (uint8_t)((seq[i] >> 8) & 0xFFu);
        if (seq[i] >= 0x10000u) sym_flg[i >> 3] |= (uint8_t)(1u << (i & 7u));
    }

    std::vector<uint8_t> c_slo, c_shi, c_sflg, c_chi, c_clo;
    compress_lz_rans(sym_lo.data(), sym_lo.size(), c_slo);
    compress_lz_rans(sym_hi.data(), sym_hi.size(), c_shi);
    compress_lz_rans(sym_flg.data(), sym_flg.size(), c_sflg);
    compress_lz_rans(ctx_hi.data(), ctx_hi.size(), c_chi);
    compress_lz_rans(ctx_lo.data(), ctx_lo.size(), c_clo);

    out.clear();
    uint8_t hdr[24];
    write_u16(hdr + 0, (uint16_t)rules.size());
    write_u16(hdr + 2, (uint16_t)seq.size());
    write_u32(hdr + 4, (uint32_t)c_slo.size());
    write_u32(hdr + 8, (uint32_t)c_shi.size());
    write_u32(hdr + 12, (uint32_t)c_sflg.size());
    write_u32(hdr + 16, (uint32_t)c_chi.size());
    write_u32(hdr + 20, (uint32_t)c_clo.size());
    out.insert(out.end(), hdr, hdr + 24);

    for (const auto& r : rules) {
        uint8_t rb[5];
        write_u16(rb + 0, (uint16_t)(r.a & 0xFFFFu));
        write_u16(rb + 2, (uint16_t)(r.b & 0xFFFFu));
        rb[4] = (uint8_t)(((r.a >= 0x10000u) ? 1u : 0u) | ((r.b >= 0x10000u) ? 2u : 0u));
        out.insert(out.end(), rb, rb + 5);
    }

    out.insert(out.end(), c_slo.begin(), c_slo.end());
    out.insert(out.end(), c_shi.begin(), c_shi.end());
    out.insert(out.end(), c_sflg.begin(), c_sflg.end());
    out.insert(out.end(), c_chi.begin(), c_chi.end());
    out.insert(out.end(), c_clo.begin(), c_clo.end());
    for (size_t rem = words * 4; rem < n; ++rem) out.push_back(src[rem]);
}

static bool decompress_logic_grammar(const uint8_t* src, size_t src_len, uint8_t* dst, size_t dst_len) {
    size_t words = dst_len / 4;
    size_t tail_len = dst_len - words * 4;
    if (src_len < 24 + tail_len) return false;

    uint16_t rule_cnt = read_u16(src + 0);
    uint16_t tok_cnt  = read_u16(src + 2);
    uint32_t l_slo    = read_u32(src + 4);
    uint32_t l_shi    = read_u32(src + 8);
    uint32_t l_sflg   = read_u32(src + 12);
    uint32_t l_chi    = read_u32(src + 16);
    uint32_t l_clo    = read_u32(src + 20);

    size_t pos = 24 + (size_t)rule_cnt * 5;
    if (pos + l_slo + l_shi + l_sflg + l_chi + l_clo + tail_len != src_len) return false;

    struct Rule { uint32_t a, b; };
    std::vector<Rule> rules(rule_cnt);
    for (uint16_t i = 0; i < rule_cnt; ++i) {
        const uint8_t* rb = src + 24 + i * 5;
        uint32_t a = read_u16(rb + 0) | ((rb[4] & 1u) ? 0x10000u : 0u);
        uint32_t b = read_u16(rb + 2) | ((rb[4] & 2u) ? 0x10000u : 0u);
        if (a >= 0x10000u + i || b >= 0x10000u + i) return false; // Acyclic DAG check
        rules[i] = {a, b};
    }

    size_t flag_bytes = ((size_t)tok_cnt + 7) / 8;
    std::vector<uint8_t> sym_lo(tok_cnt), sym_hi(tok_cnt), sym_flg(flag_bytes), ctx_hi(words), ctx_lo(words);
    if (!decompress_lz_rans(src + pos, l_slo, sym_lo.data(), tok_cnt)) return false;
    pos += l_slo;
    if (!decompress_lz_rans(src + pos, l_shi, sym_hi.data(), tok_cnt)) return false;
    pos += l_shi;
    if (!decompress_lz_rans(src + pos, l_sflg, sym_flg.data(), flag_bytes)) return false;
    pos += l_sflg;
    if (!decompress_lz_rans(src + pos, l_chi, ctx_hi.data(), words)) return false;
    pos += l_chi;
    if (!decompress_lz_rans(src + pos, l_clo, ctx_lo.data(), words)) return false;
    pos += l_clo;

    // Iterative stack expansion of logic grammar tokens into skeleton array
    std::vector<uint16_t> skel_out(words);
    std::vector<uint32_t> b_cnt(65536, 0);
    size_t w_idx = 0;
    uint32_t stack[512];
    for (uint16_t t = 0; t < tok_cnt; ++t) {
        uint32_t root = (uint32_t)sym_lo[t] | ((uint32_t)sym_hi[t] << 8) |
                        ((sym_flg[t >> 3] & (1u << (t & 7u))) ? 0x10000u : 0u);
        int sp = 0;
        stack[sp++] = root;
        while (sp > 0) {
            uint32_t s = stack[--sp];
            if (s < 0x10000u) {
                if (w_idx >= words) return false;
                uint16_t sk = (uint16_t)s;
                skel_out[w_idx++] = sk;
                b_cnt[sk]++;
            } else {
                uint32_t r_idx = s - 0x10000u;
                if (r_idx >= rule_cnt || sp + 2 > 512) return false;
                stack[sp++] = rules[r_idx].b;
                stack[sp++] = rules[r_idx].a;
            }
        }
    }
    if (w_idx != words) return false;
    std::vector<uint32_t> b_off(65536, 0);
    uint32_t run = 0;
    for (size_t k = 0; k < 65536; ++k) { b_off[k] = run; run += b_cnt[k]; }
    for (size_t i = 0; i < words; ++i) {
        uint16_t sk = skel_out[i];
        uint32_t pos_idx = b_off[sk]++;
        dst[i * 4 + 0] = (uint8_t)(sk >> 8);
        dst[i * 4 + 1] = (uint8_t)(sk & 0xFFu);
        dst[i * 4 + 2] = ctx_hi[pos_idx];
        dst[i * 4 + 3] = ctx_lo[pos_idx];
    }
    if (tail_len > 0) std::memcpy(dst + words * 4, src + pos, tail_len);
    return true;
}

static bool decode_page(const uint8_t* comp, size_t comp_len, uint8_t mode, uint8_t* dst, size_t page_len) {
    if (mode == CARTZ_MODE_RAW) {
        if (comp_len != page_len) return false;
        std::memcpy(dst, comp, page_len);
        return true;
    }
    if (mode == CARTZ_MODE_CONST) {
        if (comp_len != 1) return false;
        std::memset(dst, comp[0], page_len);
        return true;
    }
    if (mode == CARTZ_MODE_LZ_RANS) {
        return decompress_lz_rans(comp, comp_len, dst, page_len);
    }
    if (mode == CARTZ_MODE_WORD32_RANS) {
        std::vector<uint8_t> filtered(page_len);
        if (!decompress_lz_rans(comp, comp_len, filtered.data(), page_len)) return false;
        filter_word32_inverse(filtered.data(), page_len, dst);
        return true;
    }
    if (mode == CARTZ_MODE_DPCM16_RANS) {
        std::vector<uint8_t> filtered(page_len);
        if (!decompress_lz_rans(comp, comp_len, filtered.data(), page_len)) return false;
        filter_dpcm16_inverse(filtered.data(), page_len, dst);
        return true;
    }
    if (mode == CARTZ_MODE_LOGIC_GRAMMAR) {
        return decompress_logic_grammar(comp, comp_len, dst, page_len);
    }
    return false;
}

// ---- Public Pack / Unpack ----
extern "C" bool cartz2_pack(
    const uint8_t* raw, size_t raw_len,
    const char* filename,
    uint8_t** out_buf, size_t* out_len,
    CartzInfo* out_info
) {
    std::string fname = filename ? filename : "rom.bin";
    std::string ext = "bin", stem = fname;
    auto dot = fname.find_last_of('.');
    if (dot != std::string::npos) {
        stem = fname.substr(0, dot);
        ext = fname.substr(dot + 1);
        for (auto& c : ext) c = (char)tolower(c);
    }

    uint8_t sys = 0;
    std::string title, out_ext;
    detect_rom(raw, raw_len, ext, sys, title, out_ext);

    uint32_t orig_size = (uint32_t)raw_len;
    uint32_t crc = compute_crc32(raw, raw_len);
    uint32_t fnv = compute_fnv1a(raw, raw_len);

    uint8_t flags = 0;
    std::vector<uint8_t> work(raw, raw + raw_len);
    if (sys == 6 && work.size() >= 4) {
        if (work[0]==0x37 && work[1]==0x80 && work[2]==0x40 && work[3]==0x12) {
            swap_v64(work.data(), work.size()); flags |= FLAG_N64_V64;
        } else if (work[0]==0x40 && work[1]==0x12 && work[2]==0x37 && work[3]==0x80) {
            swap_n64_le(work.data(), work.size()); flags |= FLAG_N64_N64;
        }
    }

    size_t trim_end = work.size();
    if (trim_end > 256) {
        uint8_t last = work.back();
        if (last == 0xFF || last == 0x00) {
            size_t idx = trim_end;
            while (idx > 256 && work[idx - 1] == last) --idx;
            if (trim_end - idx >= 64) {
                trim_end = idx;
                flags |= (last == 0xFF) ? FLAG_TRIM_FF : FLAG_TRIM_00;
            }
        }
    }
    uint32_t trimmed_size = (uint32_t)trim_end;
    uint32_t page_count = (trimmed_size == 0) ? 0 : ((trimmed_size + CARTZ2_PAGE_SIZE - 1u) / CARTZ2_PAGE_SIZE);

    std::vector<PageEntry> table(page_count);
    std::vector<uint8_t> payload;
    payload.reserve(trimmed_size);

    for (uint32_t p = 0; p < page_count; ++p) {
        size_t off = (size_t)p * CARTZ2_PAGE_SIZE;
        size_t plen = std::min<size_t>(CARTZ2_PAGE_SIZE, trimmed_size - off);
        const uint8_t* page = work.data() + off;

        table[p].offset = (uint32_t)payload.size();
        table[p].page_hash = compute_page_hash8(page, plen);

        // 1. Constant-fill check
        bool is_const = true;
        for (size_t i = 1; i < plen; ++i) {
            if (page[i] != page[0]) { is_const = false; break; }
        }
        if (is_const && plen > 1) {
            table[p].mode = CARTZ_MODE_CONST;
            table[p].stored_size = 1;
            payload.push_back(page[0]);
            continue;
        }

        // 2. Fast high-entropy gate (skip pre-compressed blocks like Rareware 1172)
        uint32_t hist[256] = {0};
        for (size_t i = 0; i < plen; ++i) hist[page[i]]++;
        uint32_t max_bin = 0;
        for (int i = 0; i < 256; ++i) max_bin = std::max(max_bin, hist[i]);

        uint8_t best_mode = CARTZ_MODE_RAW;
        const uint8_t* best_ptr = page;
        size_t best_len = plen;
        std::vector<uint8_t> cand_lz, cand_w32, cand_dpcm, cand_logic, tmp_filter;

        // Only run LZ+rANS candidates if page exhibits symbol skew
        if (plen >= 64 && max_bin > (plen / 128u)) {
            compress_lz_rans(page, plen, cand_lz);
            if (cand_lz.size() < best_len) {
                best_mode = CARTZ_MODE_LZ_RANS;
                best_ptr = cand_lz.data();
                best_len = cand_lz.size();
            }

            if (plen >= 256 && (sys == 6 || sys == 3 || sys == 10)) {
                filter_word32_forward(page, plen, tmp_filter);
                compress_lz_rans(tmp_filter.data(), plen, cand_w32);
                if (cand_w32.size() < best_len) {
                    best_mode = CARTZ_MODE_WORD32_RANS;
                    best_ptr = cand_w32.data();
                    best_len = cand_w32.size();
                }
            }

            if (plen >= 256) {
                filter_dpcm16_forward(page, plen, tmp_filter);
                compress_lz_rans(tmp_filter.data(), plen, cand_dpcm);
                if (cand_dpcm.size() < best_len) {
                    best_mode = CARTZ_MODE_DPCM16_RANS;
                    best_ptr = cand_dpcm.data();
                    best_len = cand_dpcm.size();
                }
            }

            if (plen >= 1024 && (sys == 6 || sys == 3 || sys == 10 || sys == 7)) {
                compress_logic_grammar(page, plen, cand_logic);
                if (!cand_logic.empty() && cand_logic.size() < best_len) {
                    best_mode = CARTZ_MODE_LOGIC_GRAMMAR;
                    best_ptr = cand_logic.data();
                    best_len = cand_logic.size();
                }
            }
        }

        table[p].mode = best_mode;
        table[p].stored_size = (best_len == CARTZ2_PAGE_SIZE) ? 0 : (uint16_t)best_len;
        payload.insert(payload.end(), best_ptr, best_ptr + best_len);
    }

    std::string restored_name = (dot != std::string::npos) ? fname : (stem + "." + out_ext);
    std::string meta = "{\"name\":\"" + restored_name + "\",\"title\":\"" + title + "\",\"ext\":\"" + out_ext + "\"}";

    size_t table_bytes = table.size() * sizeof(PageEntry);
    size_t total_size = HEADER_SIZE + meta.size() + table_bytes + payload.size();
    uint8_t* buf = (uint8_t*)std::malloc(total_size);
    if (!buf) return false;

    std::memset(buf, 0, HEADER_SIZE);
    std::memcpy(buf, MAGIC_V2, 6);
    buf[6] = sys;
    buf[7] = flags;
    write_u32(buf + 8, orig_size);
    write_u32(buf + 12, trimmed_size);
    write_u32(buf + 16, crc);
    write_u32(buf + 20, fnv);
    write_u16(buf + 24, (uint16_t)meta.size());
    write_u32(buf + 26, page_count);

    std::memcpy(buf + HEADER_SIZE, meta.data(), meta.size());
    if (table_bytes > 0)
        std::memcpy(buf + HEADER_SIZE + meta.size(), table.data(), table_bytes);
    if (!payload.empty())
        std::memcpy(buf + HEADER_SIZE + meta.size() + table_bytes, payload.data(), payload.size());

    *out_buf = buf;
    *out_len = total_size;
    if (out_info) {
        std::memset(out_info, 0, sizeof(CartzInfo));
        out_info->sys_id = sys;
        out_info->flags = flags;
        out_info->orig_size = orig_size;
        out_info->trimmed_size = trimmed_size;
        out_info->page_count = page_count;
        out_info->crc32 = crc;
        out_info->fnv1a = fnv;
        std::snprintf(out_info->name, sizeof(out_info->name), "%s", restored_name.c_str());
        std::snprintf(out_info->title, sizeof(out_info->title), "%s", title.c_str());
        std::snprintf(out_info->ext, sizeof(out_info->ext), "%s", out_ext.c_str());
    }
    return true;
}

static void parse_meta_json(const std::string& meta_str, CartzInfo& info) {
    auto extract = [&](const char* key, char* dst, size_t max_len) {
        std::string needle = std::string("\"") + key + "\":\"";
        auto p = meta_str.find(needle);
        if (p != std::string::npos) {
            auto q = meta_str.find('"', p + needle.size());
            if (q != std::string::npos) {
                std::string val = meta_str.substr(p + needle.size(), q - (p + needle.size()));
                std::snprintf(dst, max_len, "%s", val.c_str());
            }
        }
    };
    std::snprintf(info.name, sizeof(info.name), "restored.bin");
    extract("name", info.name, sizeof(info.name));
    extract("title", info.title, sizeof(info.title));
    extract("ext", info.ext, sizeof(info.ext));
}

extern "C" bool cartz2_unpack(
    const uint8_t* blob, size_t blob_len,
    uint8_t** out_buf, size_t* out_len,
    CartzInfo* out_info,
    char* err_buf, size_t err_buf_len
) {
    auto fail = [&](const char* msg) {
        if (err_buf && err_buf_len > 0) std::snprintf(err_buf, err_buf_len, "%s", msg);
        return false;
    };

    if (blob_len < HEADER_SIZE || std::memcmp(blob, MAGIC_V2, 6) != 0)
        return fail("ERROR: Invalid CARTZ2 header.");

    CartzInfo info{};
    info.sys_id = blob[6];
    info.flags = blob[7];
    info.orig_size = read_u32(blob + 8);
    info.trimmed_size = read_u32(blob + 12);
    info.crc32 = read_u32(blob + 16);
    info.fnv1a = read_u32(blob + 20);
    uint16_t meta_len = read_u16(blob + 24);
    info.page_count = read_u32(blob + 26);

    size_t meta_end = HEADER_SIZE + meta_len;
    size_t table_bytes = (size_t)info.page_count * sizeof(PageEntry);
    size_t payload_start = meta_end + table_bytes;
    if (payload_start > blob_len || info.trimmed_size > info.orig_size)
        return fail("ERROR: Truncated CARTZ2 index table.");

    std::string meta_str(reinterpret_cast<const char*>(blob + HEADER_SIZE), meta_len);
    parse_meta_json(meta_str, info);

    const PageEntry* table = reinterpret_cast<const PageEntry*>(blob + meta_end);
    const uint8_t* payload = blob + payload_start;
    size_t payload_len = blob_len - payload_start;

    uint8_t* restored = (uint8_t*)std::malloc(info.orig_size ? info.orig_size : 1);
    if (!restored) return fail("ERROR: Out of memory.");
    if (info.orig_size > info.trimmed_size) {
        std::memset(restored + info.trimmed_size, (info.flags & FLAG_TRIM_FF) ? 0xFF : 0x00, info.orig_size - info.trimmed_size);
    }

    for (uint32_t p = 0; p < info.page_count; ++p) {
        size_t rom_off = (size_t)p * CARTZ2_PAGE_SIZE;
        size_t page_len = std::min<size_t>(CARTZ2_PAGE_SIZE, info.trimmed_size - rom_off);
        size_t comp_len = (table[p].stored_size == 0) ? CARTZ2_PAGE_SIZE : table[p].stored_size;
        if ((size_t)table[p].offset + comp_len > payload_len) {
            std::free(restored);
            return fail("ERROR: Corrupted page offset.");
        }
        if (!decode_page(payload + table[p].offset, comp_len, table[p].mode, restored + rom_off, page_len)) {
            std::free(restored);
            return fail("ERROR: Page decode failure.");
        }
        if (compute_page_hash8(restored + rom_off, page_len) != table[p].page_hash) {
            std::free(restored);
            return fail("ERROR: Page hash mismatch.");
        }
    }

    if (info.sys_id == 6 && info.orig_size >= 4) {
        if (info.flags & FLAG_N64_V64) swap_v64(restored, info.orig_size);
        else if (info.flags & FLAG_N64_N64) swap_n64_le(restored, info.orig_size);
    }

    if (compute_crc32(restored, info.orig_size) != info.crc32 ||
        compute_fnv1a(restored, info.orig_size) != info.fnv1a) {
        std::free(restored);
        return fail("ERROR: Bit-exact CRC32/FNV-1a verification failed!");
    }

    *out_buf = restored;
    *out_len = info.orig_size;
    if (out_info) *out_info = info;
    return true;
}

extern "C" void cartz_free(void* ptr) {
    std::free(ptr);
}

// ---- Aligned Emulator Core Random-Access Streaming Reader ----
struct CacheSlot {
    int32_t  page_idx = -1;
    uint64_t lru_tick = 0;
    uint8_t  data[CARTZ2_PAGE_SIZE];
};

struct CartzStream {
    FILE*                  fp = nullptr;
    CartzInfo              info{};
    size_t                 payload_base = 0;
    std::vector<PageEntry> table;
    CacheSlot              cache[CARTZ2_CACHE_SLOTS];
    uint64_t               tick = 0;
};

static bool stream_read_at(FILE* fp, size_t offset, void* dst, size_t len) {
    if (std::fseek(fp, (long)offset, SEEK_SET) != 0) return false;
    return std::fread(dst, 1, len, fp) == len;
}

extern "C" CartzStream* cartz_stream_open_fd(int fd, CartzInfo* out_info) {
    int dup_fd = dup(fd);
    if (dup_fd < 0) return nullptr;
    FILE* fp = fdopen(dup_fd, "rb");
    if (!fp) { close(dup_fd); return nullptr; }

    uint8_t hdr[HEADER_SIZE];
    if (!stream_read_at(fp, 0, hdr, HEADER_SIZE) || std::memcmp(hdr, MAGIC_V2, 6) != 0) {
        std::fclose(fp);
        return nullptr;
    }

    auto* s = new CartzStream();
    s->fp = fp;
    s->info.sys_id = hdr[6];
    s->info.flags = hdr[7];
    s->info.orig_size = read_u32(hdr + 8);
    s->info.trimmed_size = read_u32(hdr + 12);
    s->info.crc32 = read_u32(hdr + 16);
    s->info.fnv1a = read_u32(hdr + 20);
    uint16_t meta_len = read_u16(hdr + 24);
    s->info.page_count = read_u32(hdr + 26);

    if (meta_len > 0) {
        std::string meta(meta_len, '\0');
        stream_read_at(fp, HEADER_SIZE, &meta[0], meta_len);
        parse_meta_json(meta, s->info);
    }

    s->table.resize(s->info.page_count);
    size_t table_bytes = s->table.size() * sizeof(PageEntry);
    if (table_bytes > 0 && !stream_read_at(fp, HEADER_SIZE + meta_len, s->table.data(), table_bytes)) {
        delete s;
        std::fclose(fp);
        return nullptr;
    }
    s->payload_base = HEADER_SIZE + meta_len + table_bytes;
    if (out_info) *out_info = s->info;
    return s;
}

extern "C" CartzStream* cartz_stream_open_path(const char* path, CartzInfo* out_info) {
    FILE* fp = std::fopen(path, "rb");
    if (!fp) return nullptr;
    int fd = fileno(fp);
    CartzStream* s = cartz_stream_open_fd(fd, out_info);
    std::fclose(fp);
    return s;
}

extern "C" size_t cartz_stream_read(CartzStream* s, uint32_t rom_offset, void* dst, size_t len) {
    if (!s || !dst || rom_offset >= s->info.orig_size) return 0;
    size_t avail = std::min<size_t>(len, s->info.orig_size - rom_offset);
    uint8_t* out = static_cast<uint8_t*>(dst);
    size_t copied = 0;

    while (copied < avail) {
        uint32_t cur_off = rom_offset + (uint32_t)copied;
        uint32_t page_idx = cur_off / CARTZ2_PAGE_SIZE;
        uint32_t in_page = cur_off % CARTZ2_PAGE_SIZE;
        size_t chunk = std::min<size_t>(avail - copied, CARTZ2_PAGE_SIZE - in_page);

        if (cur_off >= s->info.trimmed_size) {
            std::memset(out + copied, (s->info.flags & FLAG_TRIM_FF) ? 0xFF : 0x00, chunk);
            copied += chunk;
            continue;
        }

        // Check LRU page cache
        int slot = -1;
        for (uint32_t i = 0; i < CARTZ2_CACHE_SLOTS; ++i) {
            if (s->cache[i].page_idx == (int32_t)page_idx) { slot = (int)i; break; }
        }
        if (slot < 0) {
            uint64_t oldest = UINT64_MAX;
            for (uint32_t i = 0; i < CARTZ2_CACHE_SLOTS; ++i) {
                if (s->cache[i].lru_tick < oldest) { oldest = s->cache[i].lru_tick; slot = (int)i; }
            }
            const PageEntry& pe = s->table[page_idx];
            size_t page_len = std::min<size_t>(CARTZ2_PAGE_SIZE, s->info.trimmed_size - page_idx * CARTZ2_PAGE_SIZE);
            size_t comp_len = (pe.stored_size == 0) ? CARTZ2_PAGE_SIZE : pe.stored_size;
            std::vector<uint8_t> comp(comp_len);
            if (!stream_read_at(s->fp, s->payload_base + pe.offset, comp.data(), comp_len) ||
                !decode_page(comp.data(), comp_len, pe.mode, s->cache[slot].data, page_len)) {
                break;
            }
            if (s->info.sys_id == 6) {
                if (s->info.flags & FLAG_N64_V64) swap_v64(s->cache[slot].data, page_len);
                else if (s->info.flags & FLAG_N64_N64) swap_n64_le(s->cache[slot].data, page_len);
            }
            s->cache[slot].page_idx = (int32_t)page_idx;
        }
        s->cache[slot].lru_tick = ++s->tick;
        std::memcpy(out + copied, s->cache[slot].data + in_page, chunk);
        copied += chunk;
    }
    return copied;
}

extern "C" void cartz_stream_close(CartzStream* s) {
    if (!s) return;
    if (s->fp) std::fclose(s->fp);
    delete s;
}
