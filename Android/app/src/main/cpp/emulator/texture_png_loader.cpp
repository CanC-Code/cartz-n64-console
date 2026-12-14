#include <jni.h>
#include <unistd.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cctype>
#include <mutex>
#include <atomic>
#include <android/log.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#ifndef _ULTRATYPES_H_
#define _ULTRATYPES_H_
typedef unsigned char      u8;
typedef unsigned short     u16;
typedef unsigned int       u32;
typedef unsigned long long u64;
typedef signed char        s8;
typedef short              s16;
typedef int                s32;
typedef long long          s64;
typedef float              f32;
typedef double             f64;
#endif

extern "C" {

#include <cstdarg>
static void diag_log(const char* tag, const char* fmt, ...) {
    FILE* f = fopen("/data/user/0/com.cartz.console/files/diag.log", "a");
    if (!f) return;
    fprintf(f, "%s: ", tag);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

}

#define LOG_TAG "BKA-PNG"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace fs = std::filesystem;

#ifndef CARTZ_TEXTURE_PNG_LOADER_TYPES
#define CARTZ_TEXTURE_PNG_LOADER_TYPES
struct TextureHeader {
    uint16_t width;
    uint16_t height;
    uint8_t format;
    uint8_t size;
    uint8_t pad[2];
    int32_t numberOfInstances;
    int32_t numberOfCommands;
    int32_t numOfTextures;
    int16_t textureSize;
    uint32_t cmd_phys;
};
struct Gfx {
    uint32_t words[2];
};
#endif



static std::unordered_map<uint32_t, TextureHeader*> g_texture_cache_3d = []() {
    std::unordered_map<uint32_t, TextureHeader*> m;
    m.reserve(4096);
    m.max_load_factor(100.0f);
    return m;
}();
static std::unordered_map<uint32_t, TextureHeader*> g_texture_cache_2d = []() {
    std::unordered_map<uint32_t, TextureHeader*> m;
    m.reserve(4096);
    m.max_load_factor(100.0f);
    return m;
}();
static std::unordered_map<uint32_t, std::string> g_png_paths_3d;
static std::unordered_map<uint32_t, std::string> g_png_paths_2d;

static std::string g_base_path = "/data/data/com.cartz.console/files/extractor/assets/.vanilla/us.v80/";
static std::atomic<bool> g_initialized{false};
static std::mutex g_init_mutex;

static std::string normalize_name(const std::string& name) {
    std::string s = name;
    static const std::string p3 = "ASSET_TEX3D_";
    static const std::string p2 = "ASSET_TEX2D_";
    if (s.compare(0, p3.size(), p3) == 0) s = s.substr(p3.size());
    else if (s.compare(0, p2.size(), p2) == 0) s = s.substr(p2.size());
    std::string out;
    for (char c : s) {
        unsigned char uc = (unsigned char)c;
        if (std::isalnum(uc)) out += (char)std::tolower(uc);
    }
    return out;
}

static std::vector<std::string> read_order_list(const fs::path& json_path) {
    std::vector<std::string> result;
    std::ifstream f(json_path);
    if (!f) return result;
    std::stringstream ss; ss << f.rdbuf();
    const std::string content = ss.str();
    size_t pos = content.find("\"order\"");
    if (pos == std::string::npos) return result;
    pos = content.find('[', pos);
    if (pos == std::string::npos) return result;
    ++pos;
    while (pos < content.size()) {
        while (pos < content.size() && (std::isspace((unsigned char)content[pos]) || content[pos] == ',')) ++pos;
        if (pos >= content.size() || content[pos] == ']') break;
        if (content[pos] != '"') break;
        ++pos;
        size_t end = content.find('"', pos);
        if (end == std::string::npos) break;
        result.push_back(content.substr(pos, end - pos));
        pos = end + 1;
    }
    return result;
}

static void scan_dir(const fs::path& dir, const std::string& strip_marker,
                     std::unordered_map<std::string, std::string>& out) {
    if (!fs::exists(dir)) return;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir,
              fs::directory_options::skip_permission_denied, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) { ec.clear(); continue; }
        const auto& entry = *it;
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() != ".png") continue;
        std::string path_str = entry.path().string();
        auto p = path_str.find(strip_marker);
        if (p == std::string::npos) continue;
        std::string rel = path_str.substr(p + strip_marker.size());
        if (rel.size() > 4 && rel.compare(rel.size() - 4, 4, ".png") == 0) rel.resize(rel.size() - 4);
        std::string key = normalize_name(rel);
        std::string base_key = normalize_name(entry.path().stem().string());
        if (!key.empty()) out[key] = entry.path().string();
        if (!base_key.empty() && base_key != key) out[base_key] = entry.path().string();
    }
}

static void do_init() {
    diag_log("BKA-PNG-INIT", "root=%s", g_base_path.c_str());
    LOGI("Init root=%s", g_base_path.c_str());
    fs::path root(g_base_path);
    std::unordered_map<std::string, std::string> norm_3d, norm_2d;
    scan_dir(root / "textures" / "3d", "/textures/3d/", norm_3d);
    scan_dir(root / "textures" / "2d", "/textures/2d/", norm_2d);
    /* PORT: extraction may still be running on first boot.
       Retry scan_dir until file counts stabilize. */
    {
        size_t p3 = 0, p2 = 0;
        int _retries = 0;
        while (_retries < 30 &&
               (norm_3d.size() != p3 || norm_2d.size() != p2)) {
            p3 = norm_3d.size();
            p2 = norm_2d.size();
            usleep(500000);
            norm_3d.clear(); norm_2d.clear();
            scan_dir(root / "textures" / "3d", "/textures/3d/", norm_3d);
            scan_dir(root / "textures" / "2d", "/textures/2d/", norm_2d);
            _retries++;
        }
        LOGI("scan stable after %d retries: 3D=%zu 2D=%zu",
             _retries, norm_3d.size(), norm_2d.size());
        diag_log("BKA-PNG-STABLE", "retries=%d 3D=%zu 2D=%zu",
                 _retries, norm_3d.size(), norm_2d.size());
    }
    auto order_3d = read_order_list(root / "asset_textures_3d.meta.json");
    auto order_2d = read_order_list(root / "asset_textures_2d.meta.json");
    for (size_t i = 0; i < order_3d.size(); ++i) {
        auto it = norm_3d.find(normalize_name(order_3d[i]));
        if (it != norm_3d.end()) g_png_paths_3d[(uint32_t)i] = it->second;
    }
    if (!order_2d.empty()) {
        std::string _o0 = order_2d[0];
        std::string _n0 = normalize_name(_o0);
        bool _f0 = norm_2d.count(_n0) > 0;
        LOGI("2D[0]='%s' -> norm='%s' -> found=%d", _o0.c_str(), _n0.c_str(), _f0 ? 1 : 0);
    }
    for (size_t i = 0; i < order_2d.size(); ++i) {
        auto it = norm_2d.find(normalize_name(order_2d[i]));
        if (it != norm_2d.end()) g_png_paths_2d[(uint32_t)i] = it->second;
    }
    LOGI("Mapped: 3D %zu/%zu  2D %zu/%zu",
         g_png_paths_3d.size(), order_3d.size(),
         g_png_paths_2d.size(), order_2d.size());
    diag_log("BKA-PNG-MAP-SUMMARY", "3D %zu/%zu 2D %zu/%zu",
         g_png_paths_3d.size(), order_3d.size(),
         g_png_paths_2d.size(), order_2d.size());
}

extern "C" void init_png_texture_loader(const char* base_path) {
    if (base_path && *base_path) g_base_path = base_path;
}

static void ensure_initialized() {
    if (g_initialized.load()) return;
    std::lock_guard<std::mutex> lk(g_init_mutex);
    if (g_initialized.load()) return;
    do_init();
    g_initialized.store(true);
}

// --- Convert RGBA8 to a 16-bit N64 RGBA5551 word ---
static inline uint16_t rgba8_to_n64(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return ((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | (a >= 128 ? 1 : 0);
}

extern "C" uint32_t bka_tex_set_cmd_raw(void *ptr);
extern uint8_t* gN64_RDRAM;
uint32_t g_png_rdram_start = 0x00800000;  /* 8MB — inside 16MB RDRAM */
uint32_t g_png_rdram_end   = 0x00800000;
static uint32_t s_rdram_offset = 0x00800000;
#include <mutex>
static std::mutex s_rdram_mutex;
static void* bka_rdram_alloc(size_t size) {
    std::lock_guard<std::mutex> _lk(s_rdram_mutex);
    if (!gN64_RDRAM) return nullptr;
    size = (size + 15) & ~15;
    if (s_rdram_offset + size > 0x01000000) return nullptr;  /* 16MB RDRAM limit */
    void* p = gN64_RDRAM + s_rdram_offset;
    s_rdram_offset += size;
    g_png_rdram_end = s_rdram_offset;
    return p;
}

/* Round 111: shared 1x1 RGBA16 dummy for any PNG load that would have
 * returned NULL. r110 crash stack: get_text_width ← render_text_string ←
 * render_title_screen ← mode_menu. Font textures resolved to NULL (font.c
 * load_texture(0) stored NULL), then get_text_width derefs it → SIGSEGV.
 * Returning a valid TextureHeader for every miss eliminates the NULL. */
static TextureHeader* get_dummy_texture() {
    static TextureHeader* s_dummy = nullptr;
    if (!s_dummy) {
        size_t hdr = sizeof(TextureHeader);
        size_t pix = 8 * 8 * 2;  /* 8x8 RGBA16 - realistic font size */
        s_dummy = (TextureHeader*)bka_rdram_alloc(hdr + pix);
        if (!s_dummy) return nullptr;
        memset(s_dummy, 0, hdr + pix);
        s_dummy->width             = 8;
        s_dummy->height            = 8;
        s_dummy->format            = 1;
        s_dummy->numberOfInstances = 1;
        s_dummy->numberOfCommands  = 5;
        s_dummy->numOfTextures     = 1;
        s_dummy->textureSize       = (s16)(hdr + pix);
        uint16_t* px = (uint16_t*)((uint8_t*)s_dummy + hdr);
        for (int i = 0; i < 8*8; i++) px[i] = 0x0001;
        /* r113: populate cmd. r110/r111/r112 all crashed at get_text_width+128;
         * dummy->cmd was NULL after memset. Game walks it for char widths. */
        /* r122: do NOT emit cmd for dummy texture — r113-r121 dummy cmd loaded
         * 8x8 garbage into TMEM at RDRAM+0, corrupting texture samples for
         * real texrects. font.c only reads width/height/letter fields for
         * text metrics; cmd unused. Leave s_dummy->cmd = NULL. */
        /* r128: restore cmd with minimal SAFE sub-DL — only ENDDL, no
         * LoadTile. r113-r121 corrupted TMEM (LoadTile at RDRAM+0); r122
         * removed cmd entirely leaving NULL → walker skips texrect draws.
         * r128: valid sub-DL that walker follows and immediately ends. */
        Gfx* cmd = (Gfx*)bka_rdram_alloc(sizeof(Gfx));
        if (cmd) {
            uint32_t* _cw = (uint32_t*)cmd;
            _cw[0] = 0xB8000000u;  /* gSPEndDisplayList */
            _cw[1] = 0;
            s_dummy->cmd_phys = bka_tex_set_cmd_raw(cmd);
            __android_log_print(ANDROID_LOG_ERROR, "BKA-DUMMYTEX",
                "dummy 8x8 %p cmd_phys=0x%08X (r128 enddl-only)", (void*)s_dummy, s_dummy->cmd_phys);
        } else {
            __android_log_print(ANDROID_LOG_ERROR, "BKA-DUMMYTEX",
                "dummy 8x8 %p cmd=NULL (alloc fail)", (void*)s_dummy);
        }
    }
    return s_dummy;
}

static TextureHeader* load_png_texture(uint32_t id,
        std::unordered_map<uint32_t, std::string>& paths,
        std::unordered_map<uint32_t, TextureHeader*>& cache) {
    auto it = cache.find(id);
    if (it != cache.end()) return it->second;
    auto pit = paths.find(id);
    if (pit == paths.end()) return get_dummy_texture();

    int w = 0, h = 0, ch = 0;
    unsigned char* data = stbi_load(pit->second.c_str(), &w, &h, &ch, 4);
    if (!data) { LOGE("stbi_load failed: %s", pit->second.c_str()); return get_dummy_texture(); }

    size_t header_size = sizeof(TextureHeader);
    size_t pixel_size = (size_t)w * (size_t)h * 2;
    TextureHeader* header = (TextureHeader*)bka_rdram_alloc(header_size + pixel_size);
    if (header) memset(header, 0, header_size + pixel_size);
    if (!header) { stbi_image_free(data); return get_dummy_texture(); }

    // RGBA16 format = 1 in DKR's enum (0=RGBA32, 1=RGBA16, 2=I8, etc.)
    header->width              = (u8)w;
    header->height             = (u8)h;
    header->format             = 1;             // RGBA16
    header->numberOfInstances  = 1;
    header->numberOfCommands   = 5;
    header->numOfTextures      = 1;
    header->textureSize        = (s16)(header_size + pixel_size);

    uint16_t* pixels = (uint16_t*)((uint8_t*)header + header_size);

    // --- Build display list to upload texture to TMEM ---
    // The game relies on header->cmd to copy pixels from RDRAM to TMEM.
    // Since we bypass the ROM, we must construct this list manually.
    // Build display list via raw uint32_t writes — works regardless of Gfx struct field names.
    // Build 5-command packed N64 Gfx upload list (5 x 8 bytes = 40 bytes)
    {
        uint32_t* cw = (uint32_t*)bka_rdram_alloc(5 * 8);
        if (cw) {
            uint32_t pixel_addr = bka_tex_set_cmd_raw(pixels);
            uint32_t line_words = (uint32_t)((w * 2 + 7) / 8);
            uint32_t lr_st = (((uint32_t)(w - 1) << 2) << 12) | ((uint32_t)(h - 1) << 2);

            // 1. G_SETTIMG (0xFD): RGBA (0), 16b (2), width = w - 1
            cw[0] = (0xFDu << 24) | (0u << 21) | (2u << 19) | (uint32_t)(w - 1);
            cw[1] = pixel_addr;

            // 2. G_SETTILE (0xF5): RGBA (0), 16b (2), line, tmem=0, tile=0
            cw[2] = (0xF5u << 24) | (0u << 21) | (2u << 19) | (line_words << 9) | 0u;
            cw[3] = 0;

            // 3. G_LOADTILE (0xF4): tile=0, uls=0, ult=0, lrs=(w-1)<<2, lrt=(h-1)<<2
            cw[4] = (0xF4u << 24) | (0u << 12) | 0u;
            cw[5] = lr_st;

            // 4. G_SETTILESIZE (0xF2): tile=0, uls=0, ult=0, lrs=(w-1)<<2, lrt=(h-1)<<2
            cw[6] = (0xF2u << 24) | (0u << 12) | 0u;
            cw[7] = lr_st;

            // 5. G_ENDDL (0xB8)
            cw[8] = (0xB8u << 24);
            cw[9] = 0;

            header->cmd_phys = bka_tex_set_cmd_raw(cw);
        }
    }
    for (int i = 0; i < w * h; ++i) {
        uint8_t r = data[i*4+0], g = data[i*4+1], b = data[i*4+2], a = data[i*4+3];
        pixels[i] = __builtin_bswap16(rgba8_to_n64(r, g, b, a));
    }
    stbi_image_free(data);
    cache[id] = header;
    return header;
}


// PORT: the game sometimes passes byteswapped texture IDs (0x5900 instead of 0x59).
// Try multiple interpretations and use the first that resolves in the map.
static uint32_t resolve_png_id(uint32_t id,
        const std::unordered_map<uint32_t, std::string>& paths) {
    // Exact
    if (paths.find(id) != paths.end()) return id;
    // id >> 8 (common byteswap: high byte is the actual index)
    if ((id & 0xFF) == 0 && (id >> 8) != 0) {
        uint32_t tid = id >> 8;
        if (paths.find(tid) != paths.end()) return tid;
    }
    // 16-bit byteswap
    if (id != 0 && id != 0xFFFF && id != 0xFF) {
        uint32_t tid = ((id & 0xFF) << 8) | ((id >> 8) & 0xFF);
        if (paths.find(tid) != paths.end()) return tid;
    }
    // id & 0xFF (low byte)
    if ((id & 0xFF) != id && (id & 0xFF) != 0) {
        uint32_t tid = id & 0xFF;
        if (paths.find(tid) != paths.end()) return tid;
    }
    return id; // unchanged; caller will miss
}

extern "C" TextureHeader* png_load_texture_3d(uint32_t id) {
    static int _tl3d = 0;
    _tl3d++;
    if (_tl3d <= 100 || (_tl3d % 100) == 0)
        __android_log_print(ANDROID_LOG_ERROR, "BKA-TEXLOAD",
            "3d id=%u n=%d cache_size=%zu", id, _tl3d, g_texture_cache_3d.size());
    ensure_initialized();
    static int _hits = 0;
    static int _misses = 0;
    uint32_t resolved = resolve_png_id(id, g_png_paths_3d);
    TextureHeader* h = load_png_texture(resolved, g_png_paths_3d, g_texture_cache_3d);
    if (h) {
        _hits++;
        static int _dbg = 0;
        if (_dbg++ < 20 || resolved != id) {
            diag_log("BKA-PNG3D-HIT", "id=0x%X resolved=0x%X %ux%u hits=%d misses=%d",
                id, resolved, h->width, h->height, _hits, _misses);
        }
    } else {
        _misses++;
        static int _dbgm = 0;
        if (_dbgm++ < 10) diag_log("BKA-PNG3D-MISS", "id=0x%X hits=%d misses=%d", id, _hits, _misses);
    }
    return h;
}
extern "C" TextureHeader* png_load_texture_2d(uint32_t id) {
    static int _tl2d = 0;
    _tl2d++;
    if (_tl2d <= 100 || (_tl2d % 100) == 0)
        __android_log_print(ANDROID_LOG_ERROR, "BKA-TEXLOAD",
            "2d id=%u n=%d cache_size=%zu", id, _tl2d, g_texture_cache_2d.size());
    ensure_initialized();
    static int _hits = 0, _misses = 0;
    uint32_t resolved = resolve_png_id(id, g_png_paths_2d);
    TextureHeader* h = load_png_texture(resolved, g_png_paths_2d, g_texture_cache_2d);
    if (h) {
        _hits++;
        static int _log = 0;
        if (_log++ < 20 || resolved != id) {
            diag_log("BKA-PNG2D-HIT", "id=0x%X resolved=0x%X %ux%u hits=%d misses=%d",
                id, resolved, h->width, h->height, _hits, _misses);
        }
    } else {
        _misses++;
        static int _logm = 0;
        if (_logm++ < 10) diag_log("BKA-PNG2D-MISS", "id=0x%X hits=%d misses=%d", id, _hits, _misses);
    }
    return h;
}
