#include "n64_os_types_cpp.h"
#include <android/log.h>
#include <atomic>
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

struct VR4300State {
    uint64_t gpr[32]{};
    uint64_t hi = 0;
    uint64_t lo = 0;
    uint32_t pc = 0;
    uint32_t next_pc = 0;
    bool in_delay_slot = false;
    uint32_t cp0[32]{};

    // PI DMA registers
    uint32_t pi_dram_addr = 0;
    uint32_t pi_cart_addr = 0;

    // VI & MI registers
    uint32_t vi_origin    = 0x00100000u;
    uint32_t vi_width     = 320u;
    uint32_t mi_intr      = 0;
    uint32_t mi_intr_mask = 0;
    uint32_t fcr31        = 0;
    uint64_t fpr[32]{};
};

static VR4300State s_cpu;
static std::atomic<bool> s_running{false};

static uint32_t mem_read32(uint32_t vaddr) {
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
        if (paddr == 0x04300008u) { // MI_INTR_REG
            uint32_t reg_intr = gN64_Reg_Base ? gN64_Reg_Base[0x00300008 / 4] : 0u;
            return s_cpu.mi_intr | reg_intr;
        }
        if (paddr == 0x0430000Cu) return s_cpu.mi_intr_mask; // MI_INTR_MASK_REG
        if (paddr == 0x04400004u) return s_cpu.vi_origin;
        if (paddr == 0x04400008u) return s_cpu.vi_width;
        if (paddr == 0x04400010u) return ((s_cpu.cp0[9] >> 10) % 262u) & ~1u; // VI_CURRENT scanline
        if (paddr == 0x04600010u) return 0; // PI_STATUS idle
        return 0;
    }
    if (paddr >= 0x1FC00000u && paddr < 0x1FC00800u && gN64_PIF_Base) {
        return gN64_PIF_Base[(paddr - 0x1FC00000u) >> 2];
    }
    return 0;
}

static void mem_write32(uint32_t vaddr, uint32_t val) {
    uint32_t paddr = vaddr & 0x1FFFFFFFu;
    if (paddr < 0x00800000u) {
        wr_be32(gN64_RDRAM + paddr, val);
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
        s_cpu.vi_origin = val & RDRAM_MASK;
        g_active_fb_offset = s_cpu.vi_origin;
        g_bka_frame_gen++;
        LOGI("VI_ORIGIN write val=0x%08X -> fb_offset=0x%06X", val, g_active_fb_offset);
        return;
    }
    if (paddr == 0x04400008u) { // VI_WIDTH
        if (val >= 160 && val <= 640) {
            s_cpu.vi_width = val;
            gFramebufferWidth = (int32_t)val;
            gFramebufferHeight = (int32_t)((val * 3) / 4);
        }
        return;
    }
    if (paddr == 0x04400010u) { // VI_CURRENT write clears VI interrupt
        s_cpu.mi_intr &= ~0x08u;
        if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] &= ~0x08u;
        return;
    }
    if (paddr == 0x04600000u) { // PI_DRAM_ADDR
        s_cpu.pi_dram_addr = val & RDRAM_MASK;
        return;
    }
    if (paddr == 0x04600004u) { // PI_CART_ADDR
        s_cpu.pi_cart_addr = val;
        return;
    }
    if (paddr == 0x0460000Cu) { // PI_WR_LEN_REG -> trigger Cartridge -> RDRAM DMA
        uint32_t len = (val & 0x00FFFFFFu) + 1u;
        uint32_t cart_off = (s_cpu.pi_cart_addr >= 0x10000000u)
            ? (s_cpu.pi_cart_addr - 0x10000000u)
            : s_cpu.pi_cart_addr;
        if ((uint64_t)s_cpu.pi_dram_addr + len <= 0x00800000u) {
            ResourceMgr_HandleDma(gN64_RDRAM + s_cpu.pi_dram_addr, cart_off, len);
        }
        s_cpu.mi_intr |= 0x10u; // MI_INTR_PI
        if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] |= 0x10u;
        return;
    }
    if (paddr == 0x04600010u) { // PI_STATUS_REG (bit 1 clears PI interrupt)
        if (val & 0x02u) {
            s_cpu.mi_intr &= ~0x10u;
            if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] &= ~0x10u;
        }
        return;
    }
    if (paddr == 0x04040010u) { // SP_STATUS_REG (bit 3 clears SP interrupt, bit 4 sets it)
        if (val & 0x08u) {
            s_cpu.mi_intr &= ~0x01u;
            if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] &= ~0x01u;
        }
        if (val & 0x10u) {
            s_cpu.mi_intr |= 0x01u;
            if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] |= 0x01u;
        }
        return;
    }
    if (paddr == 0x0410000Cu) { // DPC_STATUS_REG
        s_cpu.mi_intr &= ~0x20u;
        if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] &= ~0x20u;
        return;
    }
    if (paddr == 0x0450000Cu) { // AI_STATUS_REG clears AI interrupt
        s_cpu.mi_intr &= ~0x04u;
        if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] &= ~0x04u;
        return;
    }
    if (paddr == 0x04800018u) { // SI_STATUS_REG clears SI interrupt
        s_cpu.mi_intr &= ~0x02u;
        if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] &= ~0x02u;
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

static inline uint16_t be16(const uint8_t* p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline void wr_be16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v);
}

static inline uint64_t be64(const uint8_t* p) {
    return ((uint64_t)be32(p) << 32) | (uint64_t)be32(p + 4);
}

static inline void wr_be64(uint8_t* p, uint64_t v) {
    wr_be32(p,     (uint32_t)(v >> 32));
    wr_be32(p + 4, (uint32_t)(v & 0xFFFFFFFFu));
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

    s_cpu.gpr[0] = 0;
    s_cpu.cp0[9]++; // CP0 Count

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
                case 0x10: s_cpu.gpr[rd] = (int64_t)s_cpu.hi; break; // MFHI
                case 0x12: s_cpu.gpr[rd] = (int64_t)s_cpu.lo; break; // MFLO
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
                case 0x20:
                case 0x21: s_cpu.gpr[rd] = (int64_t)(int32_t)((uint32_t)s_cpu.gpr[rs] + (uint32_t)s_cpu.gpr[rt]); break; // ADD/ADDU
                case 0x22:
                case 0x23: s_cpu.gpr[rd] = (int64_t)(int32_t)((uint32_t)s_cpu.gpr[rs] - (uint32_t)s_cpu.gpr[rt]); break; // SUB/SUBU
                case 0x24: s_cpu.gpr[rd] = s_cpu.gpr[rs] & s_cpu.gpr[rt]; break; // AND
                case 0x25: s_cpu.gpr[rd] = s_cpu.gpr[rs] | s_cpu.gpr[rt]; break; // OR
                case 0x26: s_cpu.gpr[rd] = s_cpu.gpr[rs] ^ s_cpu.gpr[rt]; break; // XOR
                case 0x2A: s_cpu.gpr[rd] = ((int64_t)s_cpu.gpr[rs] < (int64_t)s_cpu.gpr[rt]) ? 1 : 0; break; // SLT
                case 0x2B: s_cpu.gpr[rd] = ((uint64_t)s_cpu.gpr[rs] < (uint64_t)s_cpu.gpr[rt]) ? 1 : 0; break; // SLTU
                case 0x2C:
                case 0x2D: s_cpu.gpr[rd] = s_cpu.gpr[rs] + s_cpu.gpr[rt]; break; // DADD/DADDU
                case 0x2E:
                case 0x2F: s_cpu.gpr[rd] = s_cpu.gpr[rs] - s_cpu.gpr[rt]; break; // DSUB/DSUBU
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
                    // Only IP0/IP1 (bits 8..9) are software-writable in Cause
                    s_cpu.cp0[13] = (s_cpu.cp0[13] & ~0x0300u) | (v & 0x0300u);
                } else {
                    s_cpu.cp0[rd] = v;
                    if (rd == 11) {
                        // Writing Compare clears timer interrupt IP7 (bit 15)
                        s_cpu.cp0[13] &= ~0x8000u;
                    }
                }
            } else if (rs == 0x10 && fn == 0x18) { // ERET
                s_cpu.cp0[12] &= ~0x00000002u; // Clear EXL
                next_pc = s_cpu.cp0[14];       // Jump to EPC
            }
            break;
        }
        case 0x11: { // COP1 (FPU control regs for osInitialize)
            if (rs == 0x02 && rd == 31) {
                s_cpu.gpr[rt] = (int64_t)(int32_t)s_cpu.fcr31; // CFC1
            } else if (rs == 0x06 && rd == 31) {
                s_cpu.fcr31 = (uint32_t)s_cpu.gpr[rt];         // CTC1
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
        case 0x2B: mem_write32((uint32_t)s_cpu.gpr[rs] + (int32_t)imm, (uint32_t)s_cpu.gpr[rt]); break; // SW
        case 0x2F: break; // CACHE (no-op)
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
        // Execute delay slot instruction at pc + 4 before jumping
        uint32_t slot_pc = pc + 4u;
        uint32_t slot_instr = mem_read32(slot_pc);
        if (slot_instr != 0) {
            uint32_t sop = (slot_instr >> 26) & 0x3Fu;
            uint32_t srs = (slot_instr >> 21) & 0x1Fu;
            uint32_t srt = (slot_instr >> 16) & 0x1Fu;
            uint32_t srd = (slot_instr >> 11) & 0x1Fu;
            uint32_t ssa = (slot_instr >> 6)  & 0x1Fu;
            uint32_t sfn = slot_instr & 0x3Fu;
            int16_t  simm = (int16_t)(slot_instr & 0xFFFFu);
            uint32_t suimm = slot_instr & 0xFFFFu;
            if (sop == 0x00) {
                if (sfn == 0x00) s_cpu.gpr[srd] = (int64_t)(int32_t)((uint32_t)s_cpu.gpr[srt] << ssa);
                else if (sfn == 0x21 || sfn == 0x20) s_cpu.gpr[srd] = (int64_t)(int32_t)((uint32_t)s_cpu.gpr[srs] + (uint32_t)s_cpu.gpr[srt]);
                else if (sfn == 0x23 || sfn == 0x22) s_cpu.gpr[srd] = (int64_t)(int32_t)((uint32_t)s_cpu.gpr[srs] - (uint32_t)s_cpu.gpr[srt]);
                else if (sfn == 0x25) s_cpu.gpr[srd] = s_cpu.gpr[srs] | s_cpu.gpr[srt];
            } else if (sop == 0x09 || sop == 0x08) {
                s_cpu.gpr[srt] = (int64_t)(int32_t)((uint32_t)s_cpu.gpr[srs] + (int32_t)simm);
            } else if (sop == 0x0D) {
                s_cpu.gpr[srt] = (uint64_t)s_cpu.gpr[srs] | suimm;
            } else if (sop == 0x0F) {
                s_cpu.gpr[srt] = (int64_t)(int32_t)(suimm << 16);
            } else if (sop == 0x23) {
                s_cpu.gpr[srt] = (int64_t)(int32_t)mem_read32((uint32_t)s_cpu.gpr[srs] + (int32_t)simm);
            } else if (sop == 0x2B) {
                mem_write32((uint32_t)s_cpu.gpr[srs] + (int32_t)simm, (uint32_t)s_cpu.gpr[srt]);
            }
            s_cpu.gpr[0] = 0;
        }
        next_pc = branch_target;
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
    // IE (bit 0) == 1, EXL (bit 1) == 0, ERL (bit 2) == 0, and (Cause.IP & SR.IM) != 0
    if ((sr & 0x00000007u) == 0x00000001u && ((cause & sr & 0x0000FF00u) != 0u)) {
        static uint32_t s_irq_logs = 0;
        if (s_irq_logs++ < 15) {
            LOGI("VR4300 IRQ -> 0x80000180 epc=0x%08X cause=0x%08X sr=0x%08X mi_intr=0x%02X mask=0x%02X",
                 s_cpu.pc, cause, sr, s_cpu.mi_intr, s_cpu.mi_intr_mask);
        }
        s_cpu.cp0[14] = s_cpu.pc;                      // EPC = next instruction to execute
        s_cpu.cp0[12] |= 0x00000002u;                  // Set EXL
        s_cpu.cp0[13] = (s_cpu.cp0[13] & ~0x7Cu);      // ExcCode = 0 (Interrupt)
        s_cpu.pc = 0x80000180u;                        // General exception vector
    }
}

extern "C" void N64Core_BootAndRun(void) {
    if (!gN64_RDRAM || !gN64_ROM_Base) {
        LOGE("N64Core_BootAndRun: RDRAM or ROM buffer not initialized");
        return;
    }

    uint8_t hdr[0x1000] = {0};
    ResourceMgr_HandleDma(hdr, 0, 0x1000);
    std::memcpy(gN64_ROM_Base, hdr, 0x1000);

    uint32_t entry_pc = be32(hdr + 0x08);
    if ((entry_pc & 0xF0000000u) != 0x80000000u && (entry_pc & 0xF0000000u) != 0xA0000000u) {
        entry_pc = 0x80000400u;
    }

    char title[21] = {0};
    std::memcpy(title, hdr + 0x20, 20);
    LOGI("Booting N64 Title='%.20s' EntryPC=0x%08X", title, entry_pc);

    // IPL3 load: CIC-6103 (0x80100400) and CIC-6106 (0x80200400) add an offset to EntryPC,
    // while ROM 0x1000 always loads into RDRAM starting at 0x00000400.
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

    // CIC-6103 (0x80100400) and CIC-6106 (0x80200400) add 0x100000 / 0x200000 to header EntryPC;
    // ROM 0x1000 loads at RDRAM 0x00000400, so execution begins at 0x80000400.
    uint32_t boot_pc = entry_pc;
    if (boot_pc == 0x80100400u || boot_pc == 0x80200400u) {
        boot_pc = 0x80000400u;
    }

    std::memset(&s_cpu, 0, sizeof(s_cpu));
    s_cpu.pc = boot_pc;
    s_cpu.gpr[29] = 0xFFFFFFFF807FFF00ULL; // $sp at top of 8 MB RDRAM
    s_cpu.cp0[12] = 0x34000000u;           // SR: FR + CU0 + CU1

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
    uint64_t cycles = 0;
    uint32_t log_tick = 0;
    while (s_running.load()) {
        for (int i = 0; i < 50000; ++i) {
            step_vr4300();
        }
        cycles += 50000;
        if ((log_tick++ % 120) == 0) {
            LOGI("CPU tick cycles=%llu pc=0x%08X sr=0x%08X cause=0x%08X cnt=0x%08X cmp=0x%08X mi=0x%02X/%02X fb=0x%06X",
                 (unsigned long long)cycles, s_cpu.pc, s_cpu.cp0[12], s_cpu.cp0[13],
                 s_cpu.cp0[9], s_cpu.cp0[11], s_cpu.mi_intr, s_cpu.mi_intr_mask, g_active_fb_offset);
        }
        if ((cycles % 250000ULL) == 0) {
            s_cpu.mi_intr |= 0x08u; // MI_INTR_VI (VBlank)
            if (gN64_Reg_Base) gN64_Reg_Base[0x00300008 / 4] |= 0x08u;
            N64_TriggerVirtualVBlankInterrupt();
            usleep(16000); // ~60 Hz VBlank pacing
        }
    }
}
