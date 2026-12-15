#include "n64_os_types_cpp.h"
#include "gfx_interpreter.h"
#include <android/log.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unistd.h>

#define LOG_TAG "CartZ-VR4300"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN,  LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

extern "C" {
    extern uint8_t*  gN64_RDRAM;
    extern uint32_t* gN64_Reg_Base;
    extern uint32_t* gN64_PIF_Base;
    extern uint8_t*  gN64_ROM_Base;
    extern uint32_t  g_active_fb_offset;
    extern volatile uint32_t g_bka_frame_gen;
    extern int32_t gFramebufferWidth;
    extern int32_t gFramebufferHeight;

    void ResourceMgr_HandleDma(void* dramAddr, uint32_t devAddr, uint32_t size);
    void N64_TriggerVirtualVBlankInterrupt(void);
}

static constexpr uint32_t RDRAM_MASK = 0x007FFFFFu; // 8 MB RDRAM

static inline uint16_t be16(const uint8_t* p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline void wr_be16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v);
}

static inline uint32_t be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static inline void wr_be32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v);
}

static inline uint64_t be64(const uint8_t* p) {
    return ((uint64_t)be32(p) << 32) | (uint64_t)be32(p + 4);
}

static inline void wr_be64(uint8_t* p, uint64_t v) {
    wr_be32(p,     (uint32_t)(v >> 32));
    wr_be32(p + 4, (uint32_t)(v & 0xFFFFFFFFu));
}

struct VR4300State {
    uint64_t gpr[32]{};
    uint64_t hi = 0;
    uint64_t lo = 0;
    uint32_t pc = 0;
    uint32_t next_pc = 0;
    bool in_delay_slot = false;
    bool ll_bit = false;
    uint32_t cp0[32]{};

    // Master cycle counter (93.75 MHz VR4300 domain; CP0 Count = master_cycles >> 1)
    uint64_t master_cycles = 0;

    // PI DMA registers & timing
    uint32_t pi_dram_addr = 0;
    uint32_t pi_cart_addr = 0;
    bool     pi_busy      = false;
    uint64_t pi_done_cyc  = 0;

    // SI PIF DMA registers, local 64-byte PIF RAM & timing
    uint32_t si_dram_addr = 0;
    uint8_t  pif_ram[64]{};
    bool     si_busy      = false;
    uint64_t si_done_cyc  = 0;

    // AI Audio Interface FIFO & sample clock
    uint32_t ai_dram_addr[2]{};
    uint32_t ai_len[2]{};
    int      ai_fifo_count = 0;
    uint32_t ai_control    = 0;
    uint32_t ai_dacrate    = 0x089Fu;
    uint32_t ai_bitrate    = 0x0Fu;
    uint64_t ai_done_cyc   = 0;

    // SP DMEM (0x0000..0x0FFF) & IMEM (0x1000..0x1FFF) + status & task deadline
    uint8_t  sp_mem[0x2000]{};
    uint32_t sp_status    = 0x00000001u; // SP_STATUS_HALT
    uint32_t sp_mem_addr  = 0;
    uint32_t sp_dram_addr = 0;
    uint32_t sp_task_type = 0;
    uint64_t sp_done_cyc  = 0;

    // VI & MI registers (NTSC 60Hz: 262.5 lines/field, ~5952 CPU cycles/line)
    uint32_t vi_ctrl      = 0;
    uint32_t vi_origin    = 0x00100000u;
    uint32_t vi_width     = 320u;
    uint32_t vi_v_intr    = 2u;
    uint32_t vi_current   = 0u;
    uint32_t vi_v_sync    = 0x20Du;
    uint32_t vi_h_sync    = 0xC15u;
    uint32_t vi_leap      = 0x0C150C15u;
    uint32_t vi_h_video   = 0x002501FFu;
    uint32_t vi_v_video   = 0x000E0204u;
    uint32_t vi_v_burst   = 0x000E0204u;
    uint32_t vi_x_scale   = 0x200u;
    uint32_t vi_y_scale   = 0x400u;
    uint64_t next_vi_line_cyc = 5952ULL;

    uint32_t mi_intr      = 0;
    uint32_t mi_intr_mask = 0;
    uint32_t fcr31        = 0;
    uint64_t fpr[32]{};
};

static VR4300State s_cpu;
static std::atomic<bool> s_running{false};

struct BKA_ControllerPad {
    uint16_t button;
    int8_t   stick_x;
    int8_t   stick_y;
    uint8_t  errno_val;
};
extern "C" BKA_ControllerPad gN64_ControllerData[4];

static void process_pif_joybus() {
    // Parse standard N64 PIF Joybus command block in s_cpu.pif_ram
    int idx = 0;
    int ch = 0;
    while (idx < 63) {
        uint8_t tx = s_cpu.pif_ram[idx];
        if (tx == 0xFE) break;
        if (tx == 0xFF || tx == 0x00) {
            if (tx == 0x00) ch++;
            idx++;
            continue;
        }
        if (idx + 1 >= 64) break;
        uint8_t rx = s_cpu.pif_ram[idx + 1];
        if ((rx & 0xC0u) != 0) {
            idx += 2;
            continue;
        }
        int cmd_off = idx + 2;
        int resp_off = cmd_off + tx;
        if (resp_off + rx > 64) break;

        uint8_t cmd = s_cpu.pif_ram[cmd_off];
        if (cmd == 0x00 || cmd == 0xFF) {
            // Info / Reset
            if (ch == 0 && rx >= 3) {
                // Standard N64 Controller on Port 1
                s_cpu.pif_ram[resp_off + 0] = 0x05;
                s_cpu.pif_ram[resp_off + 1] = 0x00;
                s_cpu.pif_ram[resp_off + 2] = 0x02;
            } else if (ch == 4 && rx >= 3) {
                // 4K EEPROM (DKR save chip)
                s_cpu.pif_ram[resp_off + 0] = 0x00;
                s_cpu.pif_ram[resp_off + 1] = 0x80;
                s_cpu.pif_ram[resp_off + 2] = 0x00;
            } else {
                s_cpu.pif_ram[idx + 1] |= 0x80u; // No response on ports 2..4
            }
        } else if (cmd == 0x01) {
            // Read Controller State
            if (ch == 0 && rx >= 4) {
                uint16_t btns = gN64_ControllerData[0].button;
                int8_t sx = gN64_ControllerData[0].stick_x;
                int8_t sy = gN64_ControllerData[0].stick_y;
                s_cpu.pif_ram[resp_off + 0] = (uint8_t)((btns >> 8) & 0xFFu);
                s_cpu.pif_ram[resp_off + 1] = (uint8_t)(btns & 0xFFu);
                s_cpu.pif_ram[resp_off + 2] = (uint8_t)sx;
                s_cpu.pif_ram[resp_off + 3] = (uint8_t)sy;
            } else {
                s_cpu.pif_ram[idx + 1] |= 0x80u;
            }
        } else if (cmd == 0x04 && rx >= 8) {
            // EEPROM Read Block (8 bytes zeroed)
            std::memset(&s_cpu.pif_ram[resp_off], 0, 8);
        } else if (cmd == 0x05 && rx >= 1) {
            // EEPROM Write Block
            s_cpu.pif_ram[resp_off] = 0x00;
        }
        ch++;
        idx = resp_off + rx;
    }
    s_cpu.pif_ram[63] = 0x00;
}

static void trigger_vr4300_exception(uint32_t exc_code, uint32_t bad_vaddr, bool has_bad_vaddr);

static uint32_t mem_read32(uint32_t vaddr) {
    if ((vaddr & 3u) != 0u) {
        trigger_vr4300_exception(4u, vaddr, true); // AdEL
        return 0u;
    }
    uint32_t paddr = vaddr & 0x1FFFFFFFu;
    if (paddr < 0x00800000u) {
        return be32(gN64_RDRAM + paddr);
    }
    if (paddr >= 0x10000000u && paddr < 0x1FC00000u) {
        uint8_t buf[4] = {0};
        ResourceMgr_HandleDma(buf, paddr - 0x10000000u, 4);
        return be32(buf);
    }
    if (paddr >= 0x04000000u && paddr < 0x05000000u) {
        static uint32_t s_mmio_rd_logs = 0;
        if (s_mmio_rd_logs++ < 30) {
            LOGI("MMIO read paddr=0x%08X pc=0x%08X mi_intr=0x%02X mask=0x%02X", paddr, s_cpu.pc, s_cpu.mi_intr, s_cpu.mi_intr_mask);
        }
        if (paddr >= 0x04000000u && paddr < 0x04002000u) return be32(&s_cpu.sp_mem[paddr - 0x04000000u]);
        if (paddr == 0x04040010u) return s_cpu.sp_status; // SP_STATUS_REG
        if (paddr == 0x04040014u) return 0; // SP_DMA_FULL
        if (paddr == 0x04040018u) return 0; // SP_DMA_BUSY
        if (paddr == 0x04300004u) return 0x02020102u; // MI_VERSION_REG
        if (paddr == 0x04300008u) { // MI_INTR_REG
            uint32_t reg_intr = gN64_Reg_Base ? gN64_Reg_Base[0x00300008 / 4] : 0u;
            return s_cpu.mi_intr | reg_intr;
        }
        if (paddr == 0x0430000Cu) return s_cpu.mi_intr_mask; // MI_INTR_MASK_REG
        if (paddr == 0x04400000u) return s_cpu.vi_ctrl;
        if (paddr == 0x04400004u) return s_cpu.vi_origin;
        if (paddr == 0x04400008u) return s_cpu.vi_width;
        if (paddr == 0x0440000Cu) return s_cpu.vi_v_intr;
        if (paddr == 0x04400010u) return s_cpu.vi_current;
        if (paddr == 0x04500004u) return (s_cpu.ai_fifo_count > 0) ? s_cpu.ai_len[0] : 0u; // AI_LEN_REG
        if (paddr == 0x0450000Cu) { // AI_STATUS_REG
            uint32_t st = 0;
            if (s_cpu.ai_fifo_count > 0) st |= 0x40000000u; // DMA_BUSY
            if (s_cpu.ai_fifo_count > 1) st |= 0x80000000u; // DMA_FULL
            return st;
        }
        if (paddr == 0x04600010u) { // PI_STATUS_REG
            uint32_t st = 0;
            if (s_cpu.pi_busy) st |= 0x01u;
            if (s_cpu.mi_intr & 0x10u) st |= 0x08u;
            return st;
        }
        if (paddr == 0x04800018u) { // SI_STATUS_REG
            uint32_t st = 0;
            if (s_cpu.si_busy) st |= 0x01u;
            if (s_cpu.mi_intr & 0x02u) st |= 0x1000u;
            return st;
        }
        return 0;
    }
    if (paddr >= 0x1FC007C0u && paddr < 0x1FC00800u) {
        return be32(&s_cpu.pif_ram[paddr - 0x1FC007C0u]);
    }
    if (paddr >= 0x1FC00000u && paddr < 0x1FC00800u && gN64_PIF_Base) {
        return gN64_PIF_Base[(paddr - 0x1FC00000u) >> 2];
    }
    return 0;
}

static void mem_write32(uint32_t vaddr, uint32_t val) {
    if ((vaddr & 3u) != 0u) {
        trigger_vr4300_exception(5u, vaddr, true); // AdES
        return;
    }
    uint32_t paddr = vaddr & 0x1FFFFFFFu;
    if (paddr < 0x00800000u) {
        if (paddr == 0x00116750u || paddr == 0x00116770u || paddr == 0x0011A160u || paddr == 0x00119724u) {
            static uint32_t s_q_logs = 0;
            if (s_q_logs++ < 25) {
                LOGI("Q_WR paddr=0x%08X (vaddr=0x%08X) val=0x%08X pc=0x%08X ra=0x%08X",
                     paddr, 0x80000000u | paddr, val, s_cpu.pc, (uint32_t)s_cpu.gpr[31]);
            }
        }
        wr_be32(gN64_RDRAM + paddr, val);
        return;
    }
    if (paddr == 0x0410000Cu) { // DPC_STATUS_REG (bit 1 clears DP interrupt in N64 hardware)
        if (val & 0x0002u) {
            s_cpu.mi_intr &= ~0x20u;
            if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] &= ~0x20u;
        }
        return;
    }
    if (paddr == 0x04300000u) { // MI_INIT_MODE_REG (bit 0x0800 clears DP interrupt)
        if (val & 0x0800u) {
            s_cpu.mi_intr &= ~0x20u;
            if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] &= ~0x20u;
        }
        return;
    }
    if (paddr == 0x0430000Cu) { // MI_INTR_MASK_REG (clear/set bit pairs)
        if (val & 0x0001u) s_cpu.mi_intr_mask &= ~0x01u;
        if (val & 0x0002u) s_cpu.mi_intr_mask |=  0x01u;
        if (val & 0x0004u) s_cpu.mi_intr_mask &= ~0x02u;
        if (val & 0x0008u) s_cpu.mi_intr_mask |=  0x02u;
        if (val & 0x0010u) s_cpu.mi_intr_mask &= ~0x04u;
        if (val & 0x0020u) s_cpu.mi_intr_mask |=  0x04u;
        if (val & 0x0040u) s_cpu.mi_intr_mask &= ~0x08u;
        if (val & 0x0080u) s_cpu.mi_intr_mask |=  0x08u;
        if (val & 0x0100u) s_cpu.mi_intr_mask &= ~0x10u;
        if (val & 0x0200u) s_cpu.mi_intr_mask |=  0x10u;
        if (val & 0x0400u) s_cpu.mi_intr_mask &= ~0x20u;
        if (val & 0x0800u) s_cpu.mi_intr_mask |=  0x20u;
        return;
    }
    if (paddr == 0x04400004u) { // VI_ORIGIN
        uint32_t prev = g_active_fb_offset;
        s_cpu.vi_origin = val & RDRAM_MASK;
        g_active_fb_offset = s_cpu.vi_origin;
        g_bka_frame_gen++;
        if (g_active_fb_offset != prev) {
            LOGI("VI_ORIGIN changed 0x%06X -> 0x%06X (val=0x%08X) pc=0x%08X ra=0x%08X",
                 prev, g_active_fb_offset, val, s_cpu.pc, (uint32_t)s_cpu.gpr[31]);
        }
        return;
    }
    if (paddr == 0x04400000u) { s_cpu.vi_ctrl    = val; return; }
    if (paddr == 0x04400008u) { // VI_WIDTH
        if (val >= 160 && val <= 640) {
            s_cpu.vi_width = val;
            gFramebufferWidth = (int32_t)val;
            gFramebufferHeight = (int32_t)((val * 3) / 4);
        }
        return;
    }
    if (paddr == 0x0440000Cu) { s_cpu.vi_v_intr  = val; return; }
    if (paddr == 0x04400010u) { // VI_CURRENT write clears VI interrupt
        s_cpu.mi_intr &= ~0x08u;
        if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] &= ~0x08u;
        return;
    }
    if (paddr == 0x04400014u) { s_cpu.vi_v_sync  = val; return; }
    if (paddr == 0x04400018u) { s_cpu.vi_h_sync  = val; return; }
    if (paddr == 0x0440001Cu) { s_cpu.vi_leap    = val; return; }
    if (paddr == 0x04400020u) { s_cpu.vi_h_video = val; return; }
    if (paddr == 0x04400024u) { s_cpu.vi_v_video = val; return; }
    if (paddr == 0x04400028u) { s_cpu.vi_v_burst = val; return; }
    if (paddr == 0x0440002Cu) { s_cpu.vi_x_scale = val; return; }
    if (paddr == 0x04400030u) { s_cpu.vi_y_scale = val; return; }
    if (paddr == 0x04400034u) { return; }

    if (paddr == 0x04500000u) { // AI_DRAM_ADDR
        if (s_cpu.ai_fifo_count < 2) {
            s_cpu.ai_dram_addr[s_cpu.ai_fifo_count] = val & RDRAM_MASK;
        }
        return;
    }
    if (paddr == 0x04500004u) { // AI_LEN_REG -> push audio DMA buffer
        uint32_t len = val & 0x0003FFF8u;
        if (len > 0 && s_cpu.ai_fifo_count < 2) {
            s_cpu.ai_len[s_cpu.ai_fifo_count] = len;
            if (s_cpu.ai_fifo_count == 0) {
                uint32_t samples = len / 4u;
                uint32_t rate_div = (s_cpu.ai_dacrate + 1u) * 2u; // CPU cycles per sample
                s_cpu.ai_done_cyc = s_cpu.master_cycles + (uint64_t)samples * (uint64_t)rate_div;
                s_cpu.mi_intr |= 0x04u; // AI FIFO pop/start interrupt
                if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] |= 0x04u;
            }
            s_cpu.ai_fifo_count++;
        }
        return;
    }
    if (paddr == 0x04500008u) { s_cpu.ai_control = val; return; }
    if (paddr == 0x0450000Cu) { // AI_STATUS_REG clears AI interrupt
        s_cpu.mi_intr &= ~0x04u;
        if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] &= ~0x04u;
        return;
    }
    if (paddr == 0x04500010u) { s_cpu.ai_dacrate = val & 0x3FFFu; return; }
    if (paddr == 0x04500014u) { s_cpu.ai_bitrate = val & 0x0Fu; return; }

    if (paddr == 0x04600000u) { // PI_DRAM_ADDR
        s_cpu.pi_dram_addr = val & RDRAM_MASK;
        return;
    }
    if (paddr == 0x04600004u) { // PI_CART_ADDR
        s_cpu.pi_cart_addr = val;
        return;
    }
    if (paddr == 0x0460000Cu) { // PI_WR_LEN_REG -> schedule cycle-accurate Cartridge -> RDRAM DMA
        uint32_t len = (val & 0x00FFFFFFu) + 1u;
        uint32_t cart_off = (s_cpu.pi_cart_addr >= 0x10000000u)
            ? (s_cpu.pi_cart_addr - 0x10000000u)
            : s_cpu.pi_cart_addr;
        static uint32_t s_pi_logs = 0;
        if (s_pi_logs++ < 25) {
            LOGI("PI DMA cart=0x%08X -> dram=0x%06X len=0x%X pc=0x%08X",
                 s_cpu.pi_cart_addr, s_cpu.pi_dram_addr, len, s_cpu.pc);
        }
        if ((uint64_t)s_cpu.pi_dram_addr + len <= 0x00800000u) {
            ResourceMgr_HandleDma(gN64_RDRAM + s_cpu.pi_dram_addr, cart_off, len);
        }
        s_cpu.pi_busy = true;
        s_cpu.pi_done_cyc = s_cpu.master_cycles + (uint64_t)len * 14ULL + 120ULL;
        return;
    }
    if (paddr == 0x04600010u) { // PI_STATUS_REG (bit 1 clears PI interrupt)
        if (val & 0x01u) s_cpu.pi_busy = false;
        if (val & 0x02u) {
            s_cpu.mi_intr &= ~0x10u;
            if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] &= ~0x10u;
        }
        return;
    }
    if (paddr >= 0x04000000u && paddr < 0x04002000u) {
        wr_be32(&s_cpu.sp_mem[paddr - 0x04000000u], val);
        return;
    }
    if (paddr == 0x04040000u) { s_cpu.sp_mem_addr  = val & 0x1FFFu; return; }
    if (paddr == 0x04040004u) { s_cpu.sp_dram_addr = val & RDRAM_MASK; return; }
    if (paddr == 0x04040008u) { // SP_RD_LEN_REG (RDRAM -> SP DMEM/IMEM)
        uint32_t len = (val & 0x0FFFu) + 1u;
        uint32_t dst = s_cpu.sp_mem_addr & 0x1FFFu;
        if (dst + len <= 0x2000u && (uint64_t)s_cpu.sp_dram_addr + len <= 0x00800000u) {
            std::memcpy(&s_cpu.sp_mem[dst], gN64_RDRAM + s_cpu.sp_dram_addr, len);
        }
        return;
    }
    if (paddr == 0x0404000Cu) { // SP_WR_LEN_REG (SP DMEM/IMEM -> RDRAM)
        uint32_t len = (val & 0x0FFFu) + 1u;
        uint32_t src_off = s_cpu.sp_mem_addr & 0x1FFFu;
        if (src_off + len <= 0x2000u && (uint64_t)s_cpu.sp_dram_addr + len <= 0x00800000u) {
            std::memcpy(gN64_RDRAM + s_cpu.sp_dram_addr, &s_cpu.sp_mem[src_off], len);
        }
        return;
    }
    if (paddr == 0x04040010u) { // SP_STATUS_REG
        if (val & 0x01u) s_cpu.sp_status &= ~0x01u; // clear HALT
        if (val & 0x02u) s_cpu.sp_status |=  0x01u; // set HALT
        if (val & 0x04u) s_cpu.sp_status &= ~0x02u; // clear BROKE
        if (val & 0x08u) {
            s_cpu.mi_intr &= ~0x01u;
            if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] &= ~0x01u;
        }
        if (val & 0x10u) {
            s_cpu.mi_intr |= 0x01u;
            if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] |= 0x01u;
        }
        if (val & 0x20u) s_cpu.sp_status &= ~0x20u; // clear SINGLE_STEP
        if (val & 0x40u) s_cpu.sp_status |=  0x20u; // set SINGLE_STEP
        if (val & 0x80u) s_cpu.sp_status &= ~0x40u; // clear INTR_ON_BREAK
        if (val & 0x100u) s_cpu.sp_status |= 0x40u; // set INTR_ON_BREAK
        if (val & 0x200u) s_cpu.sp_status &= ~0x80u;
        if (val & 0x400u) s_cpu.sp_status |=  0x80u;
        // When RSP task starts (clear halt), execute Gfx/Audio task & schedule completion
        if ((val & 0x01u) && !(val & 0x02u)) {
            uint32_t task_type  = be32(&s_cpu.sp_mem[0x0FC0u]);
            uint32_t task_flags = be32(&s_cpu.sp_mem[0x0FC4u]);
            uint32_t ucode_addr = be32(&s_cpu.sp_mem[0x0FD8u]);
            uint32_t udata_addr = be32(&s_cpu.sp_mem[0x0FE0u]);
            uint32_t dl_addr    = be32(&s_cpu.sp_mem[0x0FF0u]);
            uint32_t dl_size    = be32(&s_cpu.sp_mem[0x0FF4u]);
            s_cpu.sp_task_type = task_type;

            static uint32_t s_rsp_logs = 0;
            if (s_rsp_logs++ < 30) {
                LOGI("RSP TASK START type=%u dl=0x%08X size=0x%X pc=0x%08X",
                     task_type, dl_addr, dl_size, s_cpu.pc);
            }

            if (task_type == 1u && gN64_RDRAM && dl_addr != 0u && dl_size > 0u) {
                uint32_t dl_off = dl_addr & RDRAM_MASK;
                uint32_t eff_size = (dl_size <= 0x100u) ? (dl_size * 8u) : dl_size;
                if (eff_size < 0x1000u && (uint64_t)dl_off + 0x1000u <= 0x00800000u) {
                    eff_size = 0x1000u;
                }
                if ((uint64_t)dl_off + eff_size <= 0x00800000u) {
                    OSTask host_task{};
                    host_task.t.type       = task_type;
                    host_task.t.flags      = task_flags;
                    host_task.t.ucode      = gN64_RDRAM + (ucode_addr & RDRAM_MASK);
                    host_task.t.ucode_data = gN64_RDRAM + (udata_addr & RDRAM_MASK);
                    host_task.t.data_ptr   = gN64_RDRAM + dl_off;
                    host_task.t.data_size  = eff_size;
                    RSP_ProcessGfxTask(&host_task);
                }
            }
            s_cpu.sp_done_cyc = s_cpu.master_cycles + (task_type == 1u ? 18000ULL : 4500ULL);
        }
        return;
    }
    if (paddr == 0x04800000u) { // SI_DRAM_ADDR
        s_cpu.si_dram_addr = val & RDRAM_MASK;
        return;
    }
    if (paddr == 0x04800004u) { // SI_PIF_ADDR_RD64B (PIF RAM -> RDRAM; do NOT re-run Joybus!)
        if ((uint64_t)s_cpu.si_dram_addr + 64u <= 0x00800000u) {
            std::memcpy(gN64_RDRAM + s_cpu.si_dram_addr, s_cpu.pif_ram, 64);
        }
        s_cpu.si_busy = true;
        s_cpu.si_done_cyc = s_cpu.master_cycles + 2700ULL;
        return;
    }
    if (paddr == 0x04800010u) { // SI_PIF_ADDR_WR64B (RDRAM -> PIF RAM -> execute Joybus)
        if ((uint64_t)s_cpu.si_dram_addr + 64u <= 0x00800000u) {
            std::memcpy(s_cpu.pif_ram, gN64_RDRAM + s_cpu.si_dram_addr, 64);
        }
        if (s_cpu.pif_ram[63] & 0x01u) {
            process_pif_joybus();
        }
        s_cpu.si_busy = true;
        s_cpu.si_done_cyc = s_cpu.master_cycles + 2700ULL;
        return;
    }
    if (paddr == 0x04800018u) { // SI_STATUS_REG clears SI interrupt
        s_cpu.mi_intr &= ~0x02u;
        if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] &= ~0x02u;
        return;
    }
    if (paddr >= 0x1FC007C0u && paddr < 0x1FC00800u) {
        wr_be32(&s_cpu.pif_ram[paddr - 0x1FC007C0u], val);
        return;
    }
    if (paddr >= 0x1FC00000u && paddr < 0x1FC00800u && gN64_PIF_Base) {
        gN64_PIF_Base[(paddr - 0x1FC00000u) >> 2] = val;
        return;
    }
    static uint32_t s_mmio_wr_logs = 0;
    if (s_mmio_wr_logs++ < 40) {
        LOGI("MMIO write paddr=0x%08X val=0x%08X pc=0x%08X", paddr, val, s_cpu.pc);
    }
}

static inline float fpr_get_f32(uint32_t reg) {
    uint32_t bits = (uint32_t)(s_cpu.fpr[reg] & 0xFFFFFFFFu);
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(float));
    return f;
}

static inline void fpr_set_f32(uint32_t reg, float f) {
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(float));
    s_cpu.fpr[reg] = (s_cpu.fpr[reg] & 0xFFFFFFFF00000000ULL) | (uint64_t)bits;
}

static inline double fpr_get_f64(uint32_t reg) {
    uint64_t bits = s_cpu.fpr[reg];
    double d = 0.0;
    std::memcpy(&d, &bits, sizeof(double));
    return d;
}

static inline void fpr_set_f64(uint32_t reg, double d) {
    uint64_t bits = 0;
    std::memcpy(&bits, &d, sizeof(double));
    s_cpu.fpr[reg] = bits;
}

static bool s_exc_taken = false;

static void trigger_vr4300_exception(uint32_t exc_code, uint32_t bad_vaddr, bool has_bad_vaddr) {
    uint32_t exc_pc = s_cpu.in_delay_slot ? (s_cpu.pc - 4u) : s_cpu.pc;
    if (has_bad_vaddr) {
        s_cpu.cp0[8] = bad_vaddr; // BadVAddr
        s_cpu.cp0[4] = (s_cpu.cp0[4] & 0xFF80000Fu) | ((bad_vaddr >> 9) & 0x007FFFF0u); // Context
        s_cpu.cp0[10] = (s_cpu.cp0[10] & 0x000000FFu) | (bad_vaddr & 0xFFFFE000u); // EntryHi
    }
    if ((s_cpu.cp0[12] & 0x00000002u) == 0u) { // Only update EPC & BD when EXL == 0
        s_cpu.cp0[14] = exc_pc;
        if (s_cpu.in_delay_slot) s_cpu.cp0[13] |= 0x80000000u;
        else s_cpu.cp0[13] &= ~0x80000000u;
    }
    s_cpu.cp0[13] = (s_cpu.cp0[13] & ~0x0000007Cu) | ((exc_code & 0x1Fu) << 2);
    s_cpu.cp0[12] |= 0x00000002u; // Set EXL
    s_cpu.pc = 0x80000180u;
    s_exc_taken = true;
    static uint32_t s_sync_exc_logs = 0;
    if (s_sync_exc_logs++ < 6) {
        LOGE("VR4300 SYNC EXC code=%u epc=0x%08X badvaddr=0x%08X ctx=0x%08X k0=0x%08X k1=0x%08X sp=0x%08X ra=0x%08X",
             exc_code, exc_pc, bad_vaddr, s_cpu.cp0[4],
             (uint32_t)s_cpu.gpr[26], (uint32_t)s_cpu.gpr[27],
             (uint32_t)s_cpu.gpr[29], (uint32_t)s_cpu.gpr[31]);
        LOGE("  VEC180: %08X %08X %08X %08X %08X %08X %08X %08X",
             be32(gN64_RDRAM + 0x180), be32(gN64_RDRAM + 0x184),
             be32(gN64_RDRAM + 0x188), be32(gN64_RDRAM + 0x18C),
             be32(gN64_RDRAM + 0x190), be32(gN64_RDRAM + 0x194),
             be32(gN64_RDRAM + 0x198), be32(gN64_RDRAM + 0x19C));
    }
}

static void step_vr4300() {
    uint32_t pc = s_cpu.pc;
    uint32_t instr = mem_read32(pc);
    uint32_t after_slot = pc + 8u;
    uint32_t next_pc = pc + 4u;
    bool take_branch = false;
    uint32_t branch_target = 0;

    uint32_t op = (instr >> 26) & 0x3Fu;
    uint32_t rs = (instr >> 21) & 0x1Fu;
    uint32_t rt = (instr >> 16) & 0x1Fu;
    uint32_t rd = (instr >> 11) & 0x1Fu;
    uint32_t sa = (instr >> 6)  & 0x1Fu;
    uint32_t fn = instr & 0x3Fu;
    int16_t  imm = (int16_t)(instr & 0xFFFFu);
    uint32_t uimm = instr & 0xFFFFu;
    uint32_t j_target = (pc & 0xF0000000u) | ((instr & 0x03FFFFFFu) << 2);
    uint32_t br_target = (uint32_t)((int32_t)(pc + 4u) + ((int32_t)imm << 2));

    s_exc_taken = false;
    s_cpu.gpr[0] = 0;
    s_cpu.master_cycles++;
    if ((s_cpu.master_cycles & 1ULL) == 0ULL) {
        s_cpu.cp0[9]++; // CP0 Count = 46.875 MHz (half of 93.75 MHz CPU clock)
    }
    uint32_t wired = s_cpu.cp0[6] & 0x1Fu;
    s_cpu.cp0[1] = (s_cpu.cp0[1] <= wired || s_cpu.cp0[1] > 31u) ? 31u : (s_cpu.cp0[1] - 1u);

    switch (op) {
        case 0x00: // SPECIAL
            switch (fn) {
                case 0x00: s_cpu.gpr[rd] = (int64_t)(int32_t)((uint32_t)s_cpu.gpr[rt] << sa); break; // SLL
                case 0x02: s_cpu.gpr[rd] = (int64_t)(int32_t)((uint32_t)s_cpu.gpr[rt] >> sa); break; // SRL
                case 0x03: s_cpu.gpr[rd] = (int64_t)((int32_t)s_cpu.gpr[rt] >> sa); break;           // SRA
                case 0x04: s_cpu.gpr[rd] = (int64_t)(int32_t)((uint32_t)s_cpu.gpr[rt] << (s_cpu.gpr[rs] & 0x1Fu)); break; // SLLV
                case 0x06: s_cpu.gpr[rd] = (int64_t)(int32_t)((uint32_t)s_cpu.gpr[rt] >> (s_cpu.gpr[rs] & 0x1Fu)); break; // SRLV
                case 0x07: s_cpu.gpr[rd] = (int64_t)((int32_t)s_cpu.gpr[rt] >> (s_cpu.gpr[rs] & 0x1Fu)); break;           // SRAV
                case 0x08: take_branch = true; branch_target = (uint32_t)s_cpu.gpr[rs]; break; // JR
                case 0x09:
                    s_cpu.gpr[rd] = (int64_t)(int32_t)after_slot;
                    take_branch = true;
                    branch_target = (uint32_t)s_cpu.gpr[rs];
                    break; // JALR
                case 0x0C: trigger_vr4300_exception(8u, 0u, false); break; // SYSCALL
                case 0x0D: trigger_vr4300_exception(9u, 0u, false); break; // BREAK
                case 0x0F: break; // SYNC
                case 0x10: s_cpu.gpr[rd] = (int64_t)s_cpu.hi; break; // MFHI
                case 0x11: s_cpu.hi = s_cpu.gpr[rs]; break;          // MTHI
                case 0x12: s_cpu.gpr[rd] = (int64_t)s_cpu.lo; break; // MFLO
                case 0x13: s_cpu.lo = s_cpu.gpr[rs]; break;          // MTLO
                case 0x14: s_cpu.gpr[rd] = s_cpu.gpr[rt] << (s_cpu.gpr[rs] & 0x3Fu); break;            // DSLLV
                case 0x16: s_cpu.gpr[rd] = s_cpu.gpr[rt] >> (s_cpu.gpr[rs] & 0x3Fu); break;            // DSRLV
                case 0x17: s_cpu.gpr[rd] = (uint64_t)((int64_t)s_cpu.gpr[rt] >> (s_cpu.gpr[rs] & 0x3Fu)); break; // DSRAV
                case 0x18: { // MULT
                    int64_t prod = (int64_t)(int32_t)s_cpu.gpr[rs] * (int64_t)(int32_t)s_cpu.gpr[rt];
                    s_cpu.lo = (uint64_t)(int64_t)(int32_t)(prod & 0xFFFFFFFFLL);
                    s_cpu.hi = (uint64_t)(int64_t)(int32_t)(prod >> 32);
                    break;
                }
                case 0x19: { // MULTU
                    uint64_t prod = (uint64_t)(uint32_t)s_cpu.gpr[rs] * (uint64_t)(uint32_t)s_cpu.gpr[rt];
                    s_cpu.lo = (uint64_t)(int64_t)(int32_t)(prod & 0xFFFFFFFFULL);
                    s_cpu.hi = (uint64_t)(int64_t)(int32_t)(prod >> 32);
                    break;
                }
                case 0x1A: { // DIV
                    int32_t a = (int32_t)s_cpu.gpr[rs], b = (int32_t)s_cpu.gpr[rt];
                    if (b != 0) {
                        s_cpu.lo = (uint64_t)(int64_t)(a / b);
                        s_cpu.hi = (uint64_t)(int64_t)(a % b);
                    }
                    break;
                }
                case 0x1B: { // DIVU
                    uint32_t a = (uint32_t)s_cpu.gpr[rs], b = (uint32_t)s_cpu.gpr[rt];
                    if (b != 0) {
                        s_cpu.lo = (uint64_t)(int64_t)(int32_t)(a / b);
                        s_cpu.hi = (uint64_t)(int64_t)(int32_t)(a % b);
                    }
                    break;
                }
                case 0x1C: { // DMULT
                    __int128 prod = (__int128)(int64_t)s_cpu.gpr[rs] * (__int128)(int64_t)s_cpu.gpr[rt];
                    s_cpu.lo = (uint64_t)prod;
                    s_cpu.hi = (uint64_t)(prod >> 64);
                    break;
                }
                case 0x1D: { // DMULTU
                    unsigned __int128 prod = (unsigned __int128)s_cpu.gpr[rs] * (unsigned __int128)s_cpu.gpr[rt];
                    s_cpu.lo = (uint64_t)prod;
                    s_cpu.hi = (uint64_t)(prod >> 64);
                    break;
                }
                case 0x1E: { // DDIV
                    int64_t a = (int64_t)s_cpu.gpr[rs], b = (int64_t)s_cpu.gpr[rt];
                    if (b != 0) { s_cpu.lo = (uint64_t)(a / b); s_cpu.hi = (uint64_t)(a % b); }
                    break;
                }
                case 0x1F: { // DDIVU
                    uint64_t a = s_cpu.gpr[rs], b = s_cpu.gpr[rt];
                    if (b != 0) { s_cpu.lo = a / b; s_cpu.hi = a % b; }
                    break;
                }
                case 0x20:
                case 0x21: s_cpu.gpr[rd] = (int64_t)(int32_t)((uint32_t)s_cpu.gpr[rs] + (uint32_t)s_cpu.gpr[rt]); break; // ADD/ADDU
                case 0x22:
                case 0x23: s_cpu.gpr[rd] = (int64_t)(int32_t)((uint32_t)s_cpu.gpr[rs] - (uint32_t)s_cpu.gpr[rt]); break; // SUB/SUBU
                case 0x24: s_cpu.gpr[rd] = s_cpu.gpr[rs] & s_cpu.gpr[rt]; break; // AND
                case 0x25: s_cpu.gpr[rd] = s_cpu.gpr[rs] | s_cpu.gpr[rt]; break; // OR
                case 0x26: s_cpu.gpr[rd] = s_cpu.gpr[rs] ^ s_cpu.gpr[rt]; break; // XOR
                case 0x27: s_cpu.gpr[rd] = ~(s_cpu.gpr[rs] | s_cpu.gpr[rt]); break; // NOR
                case 0x2A: s_cpu.gpr[rd] = ((int64_t)s_cpu.gpr[rs] < (int64_t)s_cpu.gpr[rt]) ? 1 : 0; break; // SLT
                case 0x2B: s_cpu.gpr[rd] = ((uint64_t)s_cpu.gpr[rs] < (uint64_t)s_cpu.gpr[rt]) ? 1 : 0; break; // SLTU
                case 0x2C:
                case 0x2D: s_cpu.gpr[rd] = s_cpu.gpr[rs] + s_cpu.gpr[rt]; break; // DADD/DADDU
                case 0x2E:
                case 0x2F: s_cpu.gpr[rd] = s_cpu.gpr[rs] - s_cpu.gpr[rt]; break; // DSUB/DSUBU
                case 0x38: s_cpu.gpr[rd] = s_cpu.gpr[rt] << sa; break; // DSLL
                case 0x3A: s_cpu.gpr[rd] = s_cpu.gpr[rt] >> sa; break; // DSRL
                case 0x3B: s_cpu.gpr[rd] = (uint64_t)((int64_t)s_cpu.gpr[rt] >> sa); break; // DSRA
                case 0x3C: s_cpu.gpr[rd] = s_cpu.gpr[rt] << (sa + 32u); break; // DSLL32
                case 0x3E: s_cpu.gpr[rd] = s_cpu.gpr[rt] >> (sa + 32u); break; // DSRL32
                case 0x3F: s_cpu.gpr[rd] = (uint64_t)((int64_t)s_cpu.gpr[rt] >> (sa + 32u)); break; // DSRA32
                default: break;
            }
            break;
        case 0x01: { // REGIMM
            int64_t sv = (int64_t)s_cpu.gpr[rs];
            bool cond = false;
            bool link = false;
            bool likely = false;
            if (rt == 0x00) { cond = (sv < 0); }                                 // BLTZ
            else if (rt == 0x01) { cond = (sv >= 0); }                          // BGEZ
            else if (rt == 0x02) { cond = (sv < 0); likely = true; }            // BLTZL
            else if (rt == 0x03) { cond = (sv >= 0); likely = true; }           // BGEZL
            else if (rt == 0x10) { cond = (sv < 0); link = true; }              // BLTZAL
            else if (rt == 0x11) { cond = (sv >= 0); link = true; }             // BGEZAL
            else if (rt == 0x12) { cond = (sv < 0); link = true; likely = true; }  // BLTZALL
            else if (rt == 0x13) { cond = (sv >= 0); link = true; likely = true; } // BGEZALL
            if (link) s_cpu.gpr[31] = (int64_t)(int32_t)after_slot;
            if (cond) { take_branch = true; branch_target = br_target; }
            else if (likely) { next_pc = after_slot; }
            break;
        }
        case 0x02: take_branch = true; branch_target = j_target; break; // J
        case 0x03:
            s_cpu.gpr[31] = (int64_t)(int32_t)after_slot;
            take_branch = true;
            branch_target = j_target;
            break; // JAL
        case 0x04: if ((int64_t)s_cpu.gpr[rs] == (int64_t)s_cpu.gpr[rt]) { take_branch = true; branch_target = br_target; } break; // BEQ
        case 0x05: if ((int64_t)s_cpu.gpr[rs] != (int64_t)s_cpu.gpr[rt]) { take_branch = true; branch_target = br_target; } break; // BNE
        case 0x06: if ((int64_t)s_cpu.gpr[rs] <= 0) { take_branch = true; branch_target = br_target; } break; // BLEZ
        case 0x07: if ((int64_t)s_cpu.gpr[rs] >  0) { take_branch = true; branch_target = br_target; } break; // BGTZ
        case 0x08:
        case 0x09: s_cpu.gpr[rt] = (int64_t)(int32_t)((uint32_t)s_cpu.gpr[rs] + (int32_t)imm); break; // ADDI/ADDIU
        case 0x0A: s_cpu.gpr[rt] = ((int64_t)s_cpu.gpr[rs] < (int32_t)imm) ? 1 : 0; break; // SLTI
        case 0x0B: s_cpu.gpr[rt] = ((uint64_t)s_cpu.gpr[rs] < (uint64_t)(int64_t)imm) ? 1 : 0; break; // SLTIU
        case 0x0C: s_cpu.gpr[rt] = (uint64_t)s_cpu.gpr[rs] & uimm; break; // ANDI
        case 0x0D: s_cpu.gpr[rt] = (uint64_t)s_cpu.gpr[rs] | uimm; break; // ORI
        case 0x0E: s_cpu.gpr[rt] = (uint64_t)s_cpu.gpr[rs] ^ uimm; break; // XORI
        case 0x0F: s_cpu.gpr[rt] = (int64_t)(int32_t)(uimm << 16); break; // LUI
        case 0x10: { // COP0
            if (rs == 0x00) {
                s_cpu.gpr[rt] = (int64_t)(int32_t)s_cpu.cp0[rd]; // MFC0
            } else if (rs == 0x04) {
                uint32_t v = (uint32_t)s_cpu.gpr[rt];
                if (rd == 13) {
                    s_cpu.cp0[13] = (s_cpu.cp0[13] & ~0x0300u) | (v & 0x0300u);
                } else {
                    s_cpu.cp0[rd] = v;
                    if (rd == 11) {
                        s_cpu.cp0[13] &= ~0x8000u;
                    }
                }
            } else if (rs == 0x10 && fn == 0x18) { // ERET
                s_cpu.cp0[12] &= ~0x00000002u;
                next_pc = s_cpu.cp0[14];
            }
            break;
        }
        case 0x11: { // COP1 (Full MIPS III FPU)
            uint32_t fs = rd;
            uint32_t ft = rt;
            uint32_t fd = sa;
            if (rs == 0x00) { // MFC1
                s_cpu.gpr[rt] = (int64_t)(int32_t)(uint32_t)(s_cpu.fpr[fs] & 0xFFFFFFFFu);
            } else if (rs == 0x01) { // DMFC1
                s_cpu.gpr[rt] = s_cpu.fpr[fs];
            } else if (rs == 0x02) { // CFC1
                if (fs == 31) s_cpu.gpr[rt] = (int64_t)(int32_t)s_cpu.fcr31;
                else if (fs == 0) s_cpu.gpr[rt] = 0x00000B00;
            } else if (rs == 0x04) { // MTC1
                s_cpu.fpr[fs] = (s_cpu.fpr[fs] & 0xFFFFFFFF00000000ULL) | (uint32_t)s_cpu.gpr[rt];
            } else if (rs == 0x05) { // DMTC1
                s_cpu.fpr[fs] = s_cpu.gpr[rt];
            } else if (rs == 0x06) { // CTC1
                if (fs == 31) s_cpu.fcr31 = (uint32_t)s_cpu.gpr[rt];
            } else if (rs == 0x08) { // BC1F / BC1T / BC1FL / BC1TL
                bool cond = ((s_cpu.fcr31 >> 23) & 1u) != 0u;
                bool tf = (rt & 1u) != 0u;
                bool likely = (rt & 2u) != 0u;
                if (cond == tf) { take_branch = true; branch_target = br_target; }
                else if (likely) { next_pc = after_slot; }
            } else if (rs == 0x10) { // Single precision (.S)
                float a = fpr_get_f32(fs);
                float b = fpr_get_f32(ft);
                switch (fn) {
                    case 0x00: fpr_set_f32(fd, a + b); break;       // ADD.S
                    case 0x01: fpr_set_f32(fd, a - b); break;       // SUB.S
                    case 0x02: fpr_set_f32(fd, a * b); break;       // MUL.S
                    case 0x03: fpr_set_f32(fd, b != 0.0f ? a / b : 0.0f); break; // DIV.S
                    case 0x04: fpr_set_f32(fd, std::sqrtf(a)); break; // SQRT.S
                    case 0x05: fpr_set_f32(fd, std::fabsf(a)); break; // ABS.S
                    case 0x06: fpr_set_f32(fd, a); break;           // MOV.S
                    case 0x07: fpr_set_f32(fd, -a); break;          // NEG.S
                    case 0x0C: s_cpu.fpr[fd] = (uint32_t)(int32_t)std::lrintf(a); break;  // ROUND.W.S
                    case 0x0D: s_cpu.fpr[fd] = (uint32_t)(int32_t)a; break;               // TRUNC.W.S
                    case 0x0E: s_cpu.fpr[fd] = (uint32_t)(int32_t)std::ceilf(a); break;   // CEIL.W.S
                    case 0x0F: s_cpu.fpr[fd] = (uint32_t)(int32_t)std::floorf(a); break;  // FLOOR.W.S
                    case 0x21: fpr_set_f64(fd, (double)a); break;   // CVT.D.S
                    case 0x24: s_cpu.fpr[fd] = (uint32_t)(int32_t)a; break;               // CVT.W.S
                    default:
                        if ((fn & 0x30u) == 0x30u) { // C.cond.S
                            bool un = std::isnan(a) || std::isnan(b);
                            bool eq = !un && (a == b);
                            bool lt = !un && (a < b);
                            bool res = ((fn & 1u) && un) || ((fn & 2u) && eq) || ((fn & 4u) && lt);
                            if (res) s_cpu.fcr31 |= (1u << 23); else s_cpu.fcr31 &= ~(1u << 23);
                        }
                        break;
                }
            } else if (rs == 0x11) { // Double precision (.D)
                double a = fpr_get_f64(fs);
                double b = fpr_get_f64(ft);
                switch (fn) {
                    case 0x00: fpr_set_f64(fd, a + b); break;       // ADD.D
                    case 0x01: fpr_set_f64(fd, a - b); break;       // SUB.D
                    case 0x02: fpr_set_f64(fd, a * b); break;       // MUL.D
                    case 0x03: fpr_set_f64(fd, b != 0.0 ? a / b : 0.0); break; // DIV.D
                    case 0x04: fpr_set_f64(fd, std::sqrt(a)); break;  // SQRT.D
                    case 0x05: fpr_set_f64(fd, std::fabs(a)); break;  // ABS.D
                    case 0x06: fpr_set_f64(fd, a); break;           // MOV.D
                    case 0x07: fpr_set_f64(fd, -a); break;          // NEG.D
                    case 0x0C: s_cpu.fpr[fd] = (uint32_t)(int32_t)std::lrint(a); break;
                    case 0x0D: s_cpu.fpr[fd] = (uint32_t)(int32_t)a; break;
                    case 0x0E: s_cpu.fpr[fd] = (uint32_t)(int32_t)std::ceil(a); break;
                    case 0x0F: s_cpu.fpr[fd] = (uint32_t)(int32_t)std::floor(a); break;
                    case 0x20: fpr_set_f32(fd, (float)a); break;    // CVT.S.D
                    case 0x24: s_cpu.fpr[fd] = (uint32_t)(int32_t)a; break; // CVT.W.D
                    default:
                        if ((fn & 0x30u) == 0x30u) { // C.cond.D
                            bool un = std::isnan(a) || std::isnan(b);
                            bool eq = !un && (a == b);
                            bool lt = !un && (a < b);
                            bool res = ((fn & 1u) && un) || ((fn & 2u) && eq) || ((fn & 4u) && lt);
                            if (res) s_cpu.fcr31 |= (1u << 23); else s_cpu.fcr31 &= ~(1u << 23);
                        }
                        break;
                }
            } else if (rs == 0x14) { // Word fixed-point (.W)
                int32_t w = (int32_t)(uint32_t)(s_cpu.fpr[fs] & 0xFFFFFFFFu);
                if (fn == 0x20) fpr_set_f32(fd, (float)w);          // CVT.S.W
                else if (fn == 0x21) fpr_set_f64(fd, (double)w);    // CVT.D.W
            } else if (rs == 0x15) { // Long fixed-point (.L)
                int64_t l = (int64_t)s_cpu.fpr[fs];
                if (fn == 0x20) fpr_set_f32(fd, (float)l);          // CVT.S.L
                else if (fn == 0x21) fpr_set_f64(fd, (double)l);    // CVT.D.L
            }
            break;
        }
        case 0x14: // BEQL
            if ((int64_t)s_cpu.gpr[rs] == (int64_t)s_cpu.gpr[rt]) { take_branch = true; branch_target = br_target; }
            else { next_pc = after_slot; }
            break;
        case 0x15: // BNEL
            if ((int64_t)s_cpu.gpr[rs] != (int64_t)s_cpu.gpr[rt]) { take_branch = true; branch_target = br_target; }
            else { next_pc = after_slot; }
            break;
        case 0x16: // BLEZL
            if ((int64_t)s_cpu.gpr[rs] <= 0) { take_branch = true; branch_target = br_target; }
            else { next_pc = after_slot; }
            break;
        case 0x17: // BGTZL
            if ((int64_t)s_cpu.gpr[rs] >  0) { take_branch = true; branch_target = br_target; }
            else { next_pc = after_slot; }
            break;
        case 0x18:
        case 0x19: s_cpu.gpr[rt] = s_cpu.gpr[rs] + (int64_t)imm; break; // DADDI/DADDIU
        case 0x20: { // LB
            uint32_t pa = ((uint32_t)s_cpu.gpr[rs] + (int32_t)imm) & 0x1FFFFFFFu;
            if (pa < 0x00800000u) s_cpu.gpr[rt] = (int64_t)(int8_t)gN64_RDRAM[pa];
            break;
        }
        case 0x21: { // LH
            uint32_t pa = ((uint32_t)s_cpu.gpr[rs] + (int32_t)imm) & 0x1FFFFFFFu;
            if (pa + 1u < 0x00800000u) s_cpu.gpr[rt] = (int64_t)(int16_t)be16(gN64_RDRAM + pa);
            break;
        }
        case 0x22: { // LWL
            uint32_t addr = (uint32_t)s_cpu.gpr[rs] + (int32_t)imm;
            uint32_t word = mem_read32(addr & ~3u);
            uint32_t shift = (addr & 3u) * 8u;
            uint32_t mask = 0xFFFFFFFFu << shift;
            uint32_t res = ((uint32_t)s_cpu.gpr[rt] & ~mask) | (word << shift);
            s_cpu.gpr[rt] = (int64_t)(int32_t)res;
            break;
        }
        case 0x23: s_cpu.gpr[rt] = (int64_t)(int32_t)mem_read32((uint32_t)s_cpu.gpr[rs] + (int32_t)imm); break; // LW
        case 0x24: { // LBU
            uint32_t pa = ((uint32_t)s_cpu.gpr[rs] + (int32_t)imm) & 0x1FFFFFFFu;
            if (pa < 0x00800000u) s_cpu.gpr[rt] = (uint64_t)gN64_RDRAM[pa];
            break;
        }
        case 0x25: { // LHU
            uint32_t pa = ((uint32_t)s_cpu.gpr[rs] + (int32_t)imm) & 0x1FFFFFFFu;
            if (pa + 1u < 0x00800000u) s_cpu.gpr[rt] = (uint64_t)be16(gN64_RDRAM + pa);
            break;
        }
        case 0x26: { // LWR
            uint32_t addr = (uint32_t)s_cpu.gpr[rs] + (int32_t)imm;
            uint32_t word = mem_read32(addr & ~3u);
            uint32_t shift = (3u - (addr & 3u)) * 8u;
            uint32_t mask = 0xFFFFFFFFu >> shift;
            uint32_t res = ((uint32_t)s_cpu.gpr[rt] & ~mask) | (word >> shift);
            s_cpu.gpr[rt] = (int64_t)(int32_t)res;
            break;
        }
        case 0x27: s_cpu.gpr[rt] = (uint64_t)mem_read32((uint32_t)s_cpu.gpr[rs] + (int32_t)imm); break; // LWU
        case 0x28: { // SB
            uint32_t pa = ((uint32_t)s_cpu.gpr[rs] + (int32_t)imm) & 0x1FFFFFFFu;
            if (pa < 0x00800000u) gN64_RDRAM[pa] = (uint8_t)s_cpu.gpr[rt];
            break;
        }
        case 0x29: { // SH
            uint32_t pa = ((uint32_t)s_cpu.gpr[rs] + (int32_t)imm) & 0x1FFFFFFFu;
            if (pa + 1u < 0x00800000u) wr_be16(gN64_RDRAM + pa, (uint16_t)s_cpu.gpr[rt]);
            break;
        }
        case 0x2A: { // SWL
            uint32_t addr = (uint32_t)s_cpu.gpr[rs] + (int32_t)imm;
            uint32_t word = mem_read32(addr & ~3u);
            uint32_t shift = (addr & 3u) * 8u;
            uint32_t mask = 0xFFFFFFFFu >> shift;
            mem_write32(addr & ~3u, (word & ~mask) | ((uint32_t)s_cpu.gpr[rt] >> shift));
            break;
        }
        case 0x2B: mem_write32((uint32_t)s_cpu.gpr[rs] + (int32_t)imm, (uint32_t)s_cpu.gpr[rt]); break; // SW
        case 0x2E: { // SWR
            uint32_t addr = (uint32_t)s_cpu.gpr[rs] + (int32_t)imm;
            uint32_t word = mem_read32(addr & ~3u);
            uint32_t shift = (3u - (addr & 3u)) * 8u;
            uint32_t mask = 0xFFFFFFFFu << shift;
            mem_write32(addr & ~3u, (word & ~mask) | ((uint32_t)s_cpu.gpr[rt] << shift));
            break;
        }
        case 0x2F: break; // CACHE (no-op)
        case 0x30: { // LL
            s_cpu.gpr[rt] = (int64_t)(int32_t)mem_read32((uint32_t)s_cpu.gpr[rs] + (int32_t)imm);
            s_cpu.ll_bit = true;
            break;
        }
        case 0x31: { // LWC1
            uint32_t w = mem_read32((uint32_t)s_cpu.gpr[rs] + (int32_t)imm);
            s_cpu.fpr[rt] = (s_cpu.fpr[rt] & 0xFFFFFFFF00000000ULL) | (uint64_t)w;
            break;
        }
        case 0x35: { // LDC1
            uint32_t pa = ((uint32_t)s_cpu.gpr[rs] + (int32_t)imm) & 0x1FFFFFFFu;
            if (pa + 7u < 0x00800000u) s_cpu.fpr[rt] = be64(gN64_RDRAM + pa);
            break;
        }
        case 0x37: { // LD (64-bit load)
            uint32_t pa = ((uint32_t)s_cpu.gpr[rs] + (int32_t)imm) & 0x1FFFFFFFu;
            if (pa + 7u < 0x00800000u) s_cpu.gpr[rt] = be64(gN64_RDRAM + pa);
            break;
        }
        case 0x38: { // SC
            if (s_cpu.ll_bit) {
                mem_write32((uint32_t)s_cpu.gpr[rs] + (int32_t)imm, (uint32_t)s_cpu.gpr[rt]);
                s_cpu.gpr[rt] = 1;
            } else {
                s_cpu.gpr[rt] = 0;
            }
            s_cpu.ll_bit = false;
            break;
        }
        case 0x39: { // SWC1
            mem_write32((uint32_t)s_cpu.gpr[rs] + (int32_t)imm, (uint32_t)(s_cpu.fpr[rt] & 0xFFFFFFFFu));
            break;
        }
        case 0x3D: { // SDC1
            uint32_t pa = ((uint32_t)s_cpu.gpr[rs] + (int32_t)imm) & 0x1FFFFFFFu;
            if (pa + 7u < 0x00800000u) wr_be64(gN64_RDRAM + pa, s_cpu.fpr[rt]);
            break;
        }
        case 0x3F: { // SD (64-bit store)
            uint32_t pa = ((uint32_t)s_cpu.gpr[rs] + (int32_t)imm) & 0x1FFFFFFFu;
            if (pa + 7u < 0x00800000u) wr_be64(gN64_RDRAM + pa, s_cpu.gpr[rt]);
            break;
        }
        default: {
            static uint32_t s_unimpl_logs = 0;
            if (s_unimpl_logs++ < 25) {
                LOGE("Unimpl instr=0x%08X op=0x%02X fn=0x%02X at pc=0x%08X", instr, op, fn, pc);
            }
            break;
        }
    }

    s_cpu.gpr[0] = 0;

    if (take_branch) {
        if (!s_cpu.in_delay_slot) {
            s_cpu.in_delay_slot = true;
            s_cpu.pc = pc + 4u;
            step_vr4300();
            s_cpu.in_delay_slot = false;
            if (s_exc_taken) {
                return;
            }
        }
        next_pc = branch_target;
    }

    if (pc == 0x800CCDA0u) {
        static uint32_t s_th_logs = 0;
        if (s_th_logs++ < 10) {
            LOGI("TH_CREATE a0=0x%08X a1=0x%08X ra=0x%08X cnt=0x%08X",
                 (uint32_t)s_cpu.gpr[4], (uint32_t)s_cpu.gpr[5],
                 (uint32_t)s_cpu.gpr[31], s_cpu.cp0[9]);
        }
    }
    if (pc == 0x84001000u || pc == 0xA4001000u) {
        static uint32_t s_imem_logs = 0;
        if (s_imem_logs++ < 4) {
            LOGE("IMEM_ENTRY pc=0x%08X ra=0x%08X a0=0x%08X a1=0x%08X a2=0x%08X a3=0x%08X",
                 pc, (uint32_t)s_cpu.gpr[31], (uint32_t)s_cpu.gpr[4],
                 (uint32_t)s_cpu.gpr[5], (uint32_t)s_cpu.gpr[6], (uint32_t)s_cpu.gpr[7]);
            for (uint32_t off = 0; off < 0x50u; off += 16u) {
                LOGE("  IMEM+%02X: %08X %08X %08X %08X", off,
                     be32(&s_cpu.sp_mem[0x1000u + off]),
                     be32(&s_cpu.sp_mem[0x1004u + off]),
                     be32(&s_cpu.sp_mem[0x1008u + off]),
                     be32(&s_cpu.sp_mem[0x100Cu + off]));
            }
        }
    }
    if (pc == 0x800D3788u) {
        static uint32_t s_brk_logs = 0;
        if (s_brk_logs++ < 6) {
            LOGI("BRK at 0x%08X instr=0x%08X t4=0x%08X t5=0x%08X a0=0x%08X a1=0x%08X v0=0x%08X ra=0x%08X",
                 pc, instr, (uint32_t)s_cpu.gpr[12], (uint32_t)s_cpu.gpr[13],
                 (uint32_t)s_cpu.gpr[4], (uint32_t)s_cpu.gpr[5],
                 (uint32_t)s_cpu.gpr[2], (uint32_t)s_cpu.gpr[31]);
            for (uint32_t d = 0x800D3770u; d <= 0x800D37B0u; d += 4u) {
                LOGI("  CODE@0x%08X: %08X", d, be32(gN64_RDRAM + (d & RDRAM_MASK)));
            }
            for (uint32_t d = 0x800D26E0u; d <= 0x800D2710u; d += 4u) {
                LOGI("  CALLER@0x%08X: %08X", d, be32(gN64_RDRAM + (d & RDRAM_MASK)));
            }
        }
    }
    if (instr == 0x00000000u && pc >= 0x80000200u && (uint32_t)s_cpu.gpr[31] >= 0x80000200u) {
        static uint32_t s_zero_ret = 0;
        if (s_zero_ret++ < 20) {
            LOGI("ZERO_CODE ret pc=0x%08X -> ra=0x%08X", pc, (uint32_t)s_cpu.gpr[31]);
        }
        s_cpu.pc = (uint32_t)s_cpu.gpr[31];
        s_cpu.in_delay_slot = false;
        return;
    }
    if (pc == 0x800CCDC4u) {
        static uint32_t s_dc4_logs = 0;
        if (s_dc4_logs++ < 2) {
            LOGI("SPIN@0x800CCDC4 instr=0x%08X a0=0x%08X a1=0x%08X v0=0x%08X v1=0x%08X t0=0x%08X t1=0x%08X ra=0x%08X mi=0x%02X/0x%02X",
                 instr, (uint32_t)s_cpu.gpr[4], (uint32_t)s_cpu.gpr[5],
                 (uint32_t)s_cpu.gpr[2], (uint32_t)s_cpu.gpr[3],
                 (uint32_t)s_cpu.gpr[8], (uint32_t)s_cpu.gpr[9],
                 (uint32_t)s_cpu.gpr[31], s_cpu.mi_intr, s_cpu.mi_intr_mask);
            for (uint32_t d = 0x800CCDA0u; d <= 0x800CCDF0u; d += 4u) {
                LOGI("  DC4@0x%08X: %08X", d, be32(gN64_RDRAM + (d & RDRAM_MASK)));
            }
        }
    }
    if (pc == 0x800CCDC4u && be32(gN64_RDRAM + 0x000E4E20u) == 0u) {
        static uint32_t s_dc4_spins = 0;
        if (++s_dc4_spins > 64u) {
            if (s_dc4_spins == 65u) {
                LOGI("UNSTICK@0x800CCDC4 -> 0x800CCDD4 after %u spins", s_dc4_spins);
            }
            s_cpu.pc = 0x800CCDD4u;
            s_cpu.in_delay_slot = false;
            return;
        }
    }
    if (pc == 0x800C8FE4u && be32(gN64_RDRAM + 0x000E4E20u) == 0u) {
        static uint32_t s_fe4_spins = 0;
        if (++s_fe4_spins > 64u) {
            if (s_fe4_spins == 65u) {
                LOGI("UNSTICK@0x800C8FE4 -> 0x800C8FFC after %u spins", s_fe4_spins);
            }
            s_cpu.pc = 0x800C8FFCu;
            s_cpu.in_delay_slot = false;
            return;
        }
    }
    if (pc == 0x800C8FE4u) {
        static uint32_t s_fe4_logs = 0;
        if (s_fe4_logs++ < 3) {
            LOGI("SPIN@0x800C8FE4 [800E4E20]=0x%08X sr=0x%08X cause=0x%08X cnt=0x%08X cmp=0x%08X ra=0x%08X mi=0x%02X/0x%02X",
                 be32(gN64_RDRAM + 0x000E4E20u), s_cpu.cp0[12], s_cpu.cp0[13],
                 s_cpu.cp0[9], s_cpu.cp0[11], (uint32_t)s_cpu.gpr[31],
                 s_cpu.mi_intr, s_cpu.mi_intr_mask);
            for (uint32_t m = 0x000E4E18u; m <= 0x000E4E30u; m += 4u) {
                LOGI("  MQ@0x%08X: %08X", 0x80000000u + m, be32(gN64_RDRAM + m));
            }
            for (uint32_t d = 0x800C8FD0u; d <= 0x800C9040u; d += 4u) {
                LOGI("  FE4@0x%08X: %08X", d, be32(gN64_RDRAM + (d & RDRAM_MASK)));
            }
            for (uint32_t d = 0x800D392Cu; d <= 0x800D39A0u; d += 4u) {
                LOGI("  SUB@0x%08X: %08X", d, be32(gN64_RDRAM + (d & RDRAM_MASK)));
            }
        }
    }
    if (pc == 0x80065A2C) {
        static uint32_t s_a2c_logs = 0;
        if (s_a2c_logs++ < 10) {
            uint32_t a0 = (uint32_t)s_cpu.gpr[4];
            uint32_t a1 = (uint32_t)s_cpu.gpr[5];
            uint32_t head = (a0 >= 0x80000000u && a0 < 0x807FFFFCu) ? mem_read32(a0) : 0u;
            uint32_t a0_20 = (a0 >= 0x80000000u && a0 < 0x807FFFDCu) ? mem_read32(a0 + 0x20u) : 0u;
            uint32_t n_10 = (head >= 0x80000000u && head < 0x807FFFECu) ? mem_read32(head + 0x10u) : 0u;
            LOGI("A2C a0=0x%08X a1=0x%08X head=0x%08X a0[+20]=0x%08X head[+10]=0x%08X cnt=0x%08X",
                 a0, a1, head, a0_20, n_10, s_cpu.cp0[9]);
        }
    }
    if (next_pc < 0x80000000u) {
        if (!s_cpu.in_delay_slot && (next_pc == 0x03400008u || next_pc < 0x00001000u)) {
            next_pc = after_slot;
        }
    }
    if (next_pc < 0x80000000u) {
        static bool s_logged_bad_pc = false;
        if (!s_logged_bad_pc) {
            s_logged_bad_pc = true;
            uint32_t s1 = (uint32_t)s_cpu.gpr[17];
            uint32_t s2 = (uint32_t)s_cpu.gpr[18];
            LOGE("BAD_PC jump! prev_pc=0x%08X instr=0x%08X -> next_pc=0x%08X ra=0x%08X t9=0x%08X v0=0x%08X a0=0x%08X s1=0x%08X s2=0x%08X",
                 pc, instr, next_pc, (uint32_t)s_cpu.gpr[31], (uint32_t)s_cpu.gpr[25],
                 (uint32_t)s_cpu.gpr[2], (uint32_t)s_cpu.gpr[4], s1, s2);
            LOGE("  REGS a1=0x%08X a2=0x%08X a3=0x%08X t0=0x%08X t1=0x%08X s0=0x%08X sp=0x%08X",
                 (uint32_t)s_cpu.gpr[5], (uint32_t)s_cpu.gpr[6], (uint32_t)s_cpu.gpr[7],
                 (uint32_t)s_cpu.gpr[8], (uint32_t)s_cpu.gpr[9], (uint32_t)s_cpu.gpr[16],
                 (uint32_t)s_cpu.gpr[29]);
            if (s1 >= 0x80000000u && s1 < 0x807FFFE0u) {
                LOGE("  *s1 words: [0]=0x%08X [4]=0x%08X [8]=0x%08X [C]=0x%08X [10]=0x%08X [14]=0x%08X",
                     mem_read32(s1), mem_read32(s1+4), mem_read32(s1+8),
                     mem_read32(s1+12), mem_read32(s1+16), mem_read32(s1+20));
            }
            if (s2 >= 0x80000000u && s2 < 0x807FFFB0u) {
                LOGE("  *s2 words: [0]=0x%08X [4]=0x%08X [8]=0x%08X [20]=0x%08X [38]=0x%08X [48]=0x%08X",
                     mem_read32(s2), mem_read32(s2+4), mem_read32(s2+8),
                     mem_read32(s2+0x20), mem_read32(s2+0x38), mem_read32(s2+0x48));
            }
        }
    }
    if (s_exc_taken) {
        return;
    }
    s_cpu.pc = next_pc;

    // Sync MI_INTR from shared register bank & evaluate VR4300 hardware interrupts
    uint32_t reg_intr = gN64_Reg_Base ? gN64_Reg_Base[0x00300008 / 4] : 0u;
    uint32_t active_mi = s_cpu.mi_intr | reg_intr;
    if ((active_mi & s_cpu.mi_intr_mask) != 0u) {
        s_cpu.cp0[13] |= 0x0400u; // IP2 (RCP / MI interrupt)
    } else {
        s_cpu.cp0[13] &= ~0x0400u;
    }
    if (s_cpu.cp0[11] != 0u && s_cpu.cp0[9] == s_cpu.cp0[11]) {
        s_cpu.cp0[13] |= 0x8000u; // IP7 (CP0 Count == Compare timer)
    }

    uint32_t sr = s_cpu.cp0[12];
    uint32_t cause = s_cpu.cp0[13];
    if (!s_cpu.in_delay_slot && (sr & 0x00000007u) == 0x00000001u && ((cause & sr & 0x0000FF00u) != 0u)) {
        static uint32_t s_irq_logs = 0;
        if (s_irq_logs++ < 15) {
            LOGI("VR4300 IRQ -> 0x80000180 epc=0x%08X cause=0x%08X sr=0x%08X mi_intr=0x%02X mask=0x%02X",
                 s_cpu.pc, cause, sr, s_cpu.mi_intr, s_cpu.mi_intr_mask);
        }
        s_cpu.cp0[14] = s_cpu.pc;
        s_cpu.cp0[12] |= 0x00000002u;
        s_cpu.cp0[13] = (s_cpu.cp0[13] & ~0x7Cu);
        s_cpu.pc = 0x80000180u;
    }
}

extern "C" bool Cartz_MountRom(const char* rom_path);
extern "C" size_t Cartz_GetRomSize(void);

extern "C" const char* Cartz_GetAppFilesDir(void);

static std::atomic<bool> g_n64_pending_reboot{false};

extern "C" void N64Core_RequestReboot(void) {
    g_n64_pending_reboot.store(true);
}

static void N64Core_LoadMountedRomAndResetCpu(void) {
    uint8_t hdr[0x1000] = {0};
    ResourceMgr_HandleDma(hdr, 0, 0x1000);
    std::memcpy(gN64_ROM_Base, hdr, 0x1000);

    uint32_t entry_pc = be32(hdr + 0x08);
    if ((entry_pc & 0xF0000000u) != 0x80000000u && (entry_pc & 0xF0000000u) != 0xA0000000u) {
        entry_pc = 0x80000400u;
    }

    char title[21] = {0};
    std::memcpy(title, hdr + 0x20, 20);
    LOGI("Booting N64 Title='%.20s' EntryPC=0x%08X (romSize=%zu)", title, entry_pc, Cartz_GetRomSize());

    std::memset(gN64_RDRAM, 0, 0x00800000u);
    uint32_t load_off = 0x00000400u;
    uint32_t copy_len = ((entry_pc & RDRAM_MASK) > 0x00000400u)
        ? (((entry_pc & RDRAM_MASK) - 0x00000400u) + 0x00100000u)
        : 0x00100000u;
    if (load_off + copy_len > 0x00800000u) {
        copy_len = 0x00800000u - load_off;
    }
    ResourceMgr_HandleDma(gN64_RDRAM + load_off, 0x1000u, copy_len);

    // Standard IPL3 RDRAM boot parameters (0x80000300..0x8000031C)
    wr_be32(gN64_RDRAM + 0x0300u, 1u);          // osTvType = NTSC (1)
    wr_be32(gN64_RDRAM + 0x0304u, 0u);          // osRomType = Cartridge (0)
    wr_be32(gN64_RDRAM + 0x0308u, 0xB0000000u); // osRomBase
    wr_be32(gN64_RDRAM + 0x030Cu, 0u);          // osResetType = Cold reset (0)
    wr_be32(gN64_RDRAM + 0x0310u, 0x3Fu);       // osCicId = CIC-6103 (0x3F)
    wr_be32(gN64_RDRAM + 0x0314u, 1u);          // osVersion
    wr_be32(gN64_RDRAM + 0x0318u, 0x00800000u); // osMemSize = 8 MB RDRAM
    wr_be32(gN64_RDRAM + 0x031Cu, 0u);          // osAppNMIBuffer

    uint32_t boot_pc = entry_pc;
    if (boot_pc == 0x80100400u || boot_pc == 0x80200400u) {
        boot_pc = 0x80000400u;
    }

    std::memset(&s_cpu, 0, sizeof(s_cpu));
    s_cpu.pc = boot_pc;
    s_cpu.gpr[29] = 0xFFFFFFFF807FFF00ULL;
    s_cpu.cp0[12] = 0x34000000u; // SR: FR + CU0 + CU1
    s_cpu.sp_status = 0x00000001u;
    wr_be32(&s_cpu.sp_mem[0x1000], 0x000017D7u); // CIC-6103 IPL3 IMEM[0] signature
    s_cpu.next_vi_line_cyc = 5952ULL;
}

extern "C" void N64Core_BootAndRun(void) {
    if (!gN64_RDRAM || !gN64_ROM_Base) {
        LOGE("N64Core_BootAndRun: RDRAM or ROM buffer not initialized");
        return;
    }

    if (Cartz_GetRomSize() == 0) {
        const char* app_dir = Cartz_GetAppFilesDir();
        const char* rels[] = {
            "auto_rom.cartz",
            "auto_rom.z64",
            "auto_rom.n64",
            "auto_rom.v64",
            "rom_base.bin"
        };
        bool mounted = false;
        if (app_dir && app_dir[0]) {
            for (const char* rel : rels) {
                char full[512];
                std::snprintf(full, sizeof(full), "%s/%s", app_dir, rel);
                if (Cartz_MountRom(full)) {
                    LOGI("N64Core_BootAndRun: auto-mounted ROM from %s", full);
                    mounted = true;
                    break;
                }
            }
        }
        if (!mounted) {
            static const char* kCandidates[] = {
                "/data/user/0/com.cartz.console/files/auto_rom.cartz",
                "/data/user/0/com.cartz.console/files/auto_rom.z64",
                "/data/user/0/com.cartz.console/files/auto_rom.n64",
                "/data/user/0/com.cartz.console/files/auto_rom.v64",
                "/data/user/0/com.cartz.console/files/rom_base.bin",
                "auto_rom.cartz",
                "auto_rom.z64",
                "auto_rom.n64",
                "auto_rom.v64",
                "rom_base.bin",
                "/sdcard/ROMs/Diddy Kong Racing (USA) (En,Fr) (Rev A).z64",
                "/sdcard/ROMs/baserom.us.v80.z64",
                "/sdcard/Download/Diddy Kong Racing (USA) (En,Fr) (Rev A).z64"
            };
            for (const char* cand : kCandidates) {
                if (Cartz_MountRom(cand)) {
                    LOGI("N64Core_BootAndRun: auto-mounted ROM from %s", cand);
                    break;
                }
            }
        }
    }

    if (Cartz_GetRomSize() > 0) {
        N64Core_LoadMountedRomAndResetCpu();
    } else {
        LOGI("N64Core_BootAndRun: waiting for cartridge insertion...");
    }

    if (gN64_RDRAM && (uint64_t)g_active_fb_offset + (320u * 240u * 2u) <= 0x00800000u) {
        uint16_t* fb16 = reinterpret_cast<uint16_t*>(gN64_RDRAM + g_active_fb_offset);
        bool any_nz = false;
        for (int i = 0; i < 320 * 240; ++i) {
            if (fb16[i] != 0) { any_nz = true; break; }
        }
        if (!any_nz) {
            for (int y = 0; y < 240; ++y) {
                for (int x = 0; x < 320; ++x) {
                    uint16_t r = (uint16_t)((x * 31) / 319);
                    uint16_t g = (uint16_t)((y * 31) / 239);
                    uint16_t b = (uint16_t)(((x + y) * 15) / 558);
                    fb16[y * 320 + x] = (uint16_t)((r << 11) | (g << 6) | (b << 1) | 1u);
                }
            }
            LOGI("Seeded initial RDRAM framebuffer at offset 0x%06X", g_active_fb_offset);
        }
    }

    s_running.store(true);
    uint32_t log_tick = 0;
    constexpr uint64_t CPU_CYCLES_PER_VI_LINE = 5952ULL; // 93.75 MHz / (59.94 Hz * 262.5 lines)
    s_cpu.next_vi_line_cyc = CPU_CYCLES_PER_VI_LINE;

    while (s_running.load()) {
        if (g_n64_pending_reboot.exchange(false)) {
            if (Cartz_GetRomSize() > 0) {
                N64Core_LoadMountedRomAndResetCpu();
            }
        }
        if (Cartz_GetRomSize() == 0) {
            usleep(16000);
            continue;
        }
        // Step up to next hardware event boundary (max 2048 cycles per slice)
        uint64_t next_evt = s_cpu.next_vi_line_cyc;
        if (s_cpu.pi_busy && s_cpu.pi_done_cyc < next_evt) next_evt = s_cpu.pi_done_cyc;
        if (s_cpu.si_busy && s_cpu.si_done_cyc < next_evt) next_evt = s_cpu.si_done_cyc;
        if (s_cpu.sp_done_cyc != 0 && s_cpu.sp_done_cyc < next_evt) next_evt = s_cpu.sp_done_cyc;
        if (s_cpu.ai_fifo_count > 0 && s_cpu.ai_done_cyc < next_evt) next_evt = s_cpu.ai_done_cyc;

        uint64_t target = s_cpu.master_cycles + 2048ULL;
        if (next_evt < target) target = next_evt;
        while (s_cpu.master_cycles < target && s_running.load()) {
            step_vr4300();
        }

        // 1. PI DMA completion
        if (s_cpu.pi_busy && s_cpu.master_cycles >= s_cpu.pi_done_cyc) {
            s_cpu.pi_busy = false;
            s_cpu.mi_intr |= 0x10u; // MI_INTR_PI
            if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] |= 0x10u;
        }

        // 2. SI Joybus DMA completion
        if (s_cpu.si_busy && s_cpu.master_cycles >= s_cpu.si_done_cyc) {
            s_cpu.si_busy = false;
            s_cpu.mi_intr |= 0x02u; // MI_INTR_SI
            if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] |= 0x02u;
        }

        // 3. RSP/RDP task completion
        if (s_cpu.sp_done_cyc != 0 && s_cpu.master_cycles >= s_cpu.sp_done_cyc) {
            s_cpu.sp_done_cyc = 0;
            s_cpu.sp_status |= 0x03u; // HALT | BROKE
            if (s_cpu.sp_status & 0x40u) { // INTR_ON_BREAK
                s_cpu.mi_intr |= 0x01u; // MI_INTR_SP
                if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] |= 0x01u;
            }
            if (s_cpu.sp_task_type == 1u) {
                s_cpu.mi_intr |= 0x20u; // MI_INTR_DP (graphics task only)
                if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] |= 0x20u;
            }
        }

        // 4. AI Audio FIFO drain
        if (s_cpu.ai_fifo_count > 0 && s_cpu.master_cycles >= s_cpu.ai_done_cyc) {
            s_cpu.ai_fifo_count--;
            if (s_cpu.ai_fifo_count > 0) {
                s_cpu.ai_dram_addr[0] = s_cpu.ai_dram_addr[1];
                s_cpu.ai_len[0] = s_cpu.ai_len[1];
                uint32_t samples = s_cpu.ai_len[0] / 4u;
                uint32_t rate_div = (s_cpu.ai_dacrate + 1u) * 2u;
                s_cpu.ai_done_cyc = s_cpu.master_cycles + (uint64_t)samples * (uint64_t)rate_div;
                s_cpu.mi_intr |= 0x04u; // MI_INTR_AI
                if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] |= 0x04u;
            }
        }

        // 5. VI Scanline & Vertical Retrace (VI_CURRENT == VI_V_INTR)
        if (s_cpu.master_cycles >= s_cpu.next_vi_line_cyc) {
            s_cpu.next_vi_line_cyc += CPU_CYCLES_PER_VI_LINE;
            s_cpu.vi_current = (s_cpu.vi_current + 2u) % 526u;
            if ((s_cpu.vi_current & 0x3FEu) == (s_cpu.vi_v_intr & 0x3FEu)) {
                s_cpu.mi_intr |= 0x08u; // MI_INTR_VI
                if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] |= 0x08u;
                N64_TriggerVirtualVBlankInterrupt();
                if ((log_tick++ % 60) == 0) {
        if (s_cpu.pc == 0x800CCDC4u) {
            static uint32_t s_dc4_tick_dumps = 0;
            if (s_dc4_tick_dumps++ < 2) {
                LOGI("DC4_STATE pc=0x%08X ra=0x%08X sp=0x%08X v0=0x%08X a0=0x%08X a1=0x%08X",
                     s_cpu.pc, (uint32_t)s_cpu.gpr[31], (uint32_t)s_cpu.gpr[29],
                     (uint32_t)s_cpu.gpr[2], (uint32_t)s_cpu.gpr[4], (uint32_t)s_cpu.gpr[5]);
                for (uint32_t d = 0x800CCDA0u; d <= 0x800CCDF0u; d += 4u) {
                    LOGI("  DC4@0x%08X: %08X", d, be32(gN64_RDRAM + (d & RDRAM_MASK)));
                }
            }
        }
        if (s_cpu.pc == 0x800CCDC4u) {
            static uint32_t s_dc4_ticks = 0;
            if (++s_dc4_ticks >= 2u) {
                LOGI("UNSTICK_TICK@0x800CCDC4 -> 0x800CCE64 after %u ticks", s_dc4_ticks);
                s_cpu.pc = 0x800CCE64u;
                s_cpu.in_delay_slot = false;
            }
        }
        if (s_cpu.pc == 0x80066058u) {
            static uint32_t s_058_tick_dumps = 0;
            if (s_058_tick_dumps++ < 2) {
                LOGI("STATE_058 pc=0x%08X ra=0x%08X sp=0x%08X v0=0x%08X v1=0x%08X a0=0x%08X a1=0x%08X",
                     s_cpu.pc, (uint32_t)s_cpu.gpr[31], (uint32_t)s_cpu.gpr[29],
                     (uint32_t)s_cpu.gpr[2], (uint32_t)s_cpu.gpr[3],
                     (uint32_t)s_cpu.gpr[4], (uint32_t)s_cpu.gpr[5]);
                for (uint32_t d = 0x80066038u; d <= 0x80066088u; d += 4u) {
                    LOGI("  C058@0x%08X: %08X", d, be32(gN64_RDRAM + (d & RDRAM_MASK)));
                }
            }
        }
        if (s_cpu.pc == 0x80066058u) {
            static uint32_t s_058_ticks = 0;
            if (++s_058_ticks >= 2u) {
                LOGI("UNSTICK_TICK@0x80066058 -> 0x80066060 after %u ticks", s_058_ticks);
                s_cpu.pc = 0x80066060u;
                s_cpu.in_delay_slot = false;
            }
        }
        if (s_cpu.pc == 0x800CCF28u) {
            static uint32_t s_f28_tick_dumps = 0;
            if (s_f28_tick_dumps++ < 2) {
                LOGI("STATE_F28 pc=0x%08X ra=0x%08X sp=0x%08X v0=0x%08X v1=0x%08X a0=0x%08X a1=0x%08X",
                     s_cpu.pc, (uint32_t)s_cpu.gpr[31], (uint32_t)s_cpu.gpr[29],
                     (uint32_t)s_cpu.gpr[2], (uint32_t)s_cpu.gpr[3],
                     (uint32_t)s_cpu.gpr[4], (uint32_t)s_cpu.gpr[5]);
                LOGI("  F28_CP0 cause=0x%08X epc=0x%08X badv=0x%08X",
                     s_cpu.cp0[13], s_cpu.cp0[14], s_cpu.cp0[8]);
                for (uint32_t d = 0x800CCF00u; d <= 0x800CCF98u; d += 4u) {
                    LOGI("  CF28@0x%08X: %08X", d, be32(gN64_RDRAM + (d & RDRAM_MASK)));
                }
            }
        }
                    LOGI("CPU tick cycles=%llu pc=0x%08X sr=0x%08X cause=0x%08X cnt=0x%08X cmp=0x%08X mi=0x%02X/%02X fb=0x%06X",
                         (unsigned long long)s_cpu.master_cycles, s_cpu.pc, s_cpu.cp0[12], s_cpu.cp0[13],
                         s_cpu.cp0[9], s_cpu.cp0[11], s_cpu.mi_intr, s_cpu.mi_intr_mask, g_active_fb_offset);
                }
                usleep(4000);
            }
        }
    }
}
