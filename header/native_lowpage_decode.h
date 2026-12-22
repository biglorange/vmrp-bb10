/*
 * Narrow ARM register-offset low-page load classifier.
 *
 * This helper is deliberately free of QNX/ARM runtime dependencies so it can
 * be unit-tested on the host.  It only classifies the instruction encoding;
 * the caller is responsible for checking the effective address, fault
 * address, low-region mapping state, and alignment.
 *
 * Supported subset (the only form the native backend may simulate):
 *   ARM state, cond=AL
 *   LDR/LDRB, I=1, P=1, U=1, W=0, L=1
 *   LSL #0 (imm5=0, type=0, bit4=0)
 *   Rn/Rm != PC, Rd != PC/SP/LR
 *
 * Everything else returns false and must keep the original fatal path.
 */
#ifndef VMRP_NATIVE_LOWPAGE_DECODE_H
#define VMRP_NATIVE_LOWPAGE_DECODE_H

#include <stdbool.h>
#include <stdint.h>

enum LowPageReason {
    LOWPAGE_OK = 0,
    LOWPAGE_REJECT_ENCODING,
    LOWPAGE_REJECT_FETCH,
    LOWPAGE_REJECT_RANGE,
    LOWPAGE_REJECT_MISMATCH,
    LOWPAGE_REJECT_ALIGN,
    LOWPAGE_REJECT_MAPPED,
    LOWPAGE_REJECT_STATE,
    LOWPAGE_REJECT_PC_ALIGN
};

/* ARM-state fetch alignment.  Thumb uses bit 0; the ARM handler must reject
 * a PC that is not a multiple of four before reading the instruction word. */
static inline bool native_lowpage_arm_pc_aligned(uint32_t pc)
{
    return (pc & 3u) == 0;
}

static inline bool native_lowpage_arm_reg_classify(uint32_t insn,
                                                   unsigned *rn,
                                                   unsigned *rd,
                                                   unsigned *rm,
                                                   unsigned *size)
{
    /* cond=AL */
    if ((insn & 0xF0000000u) != 0xE0000000u)
        return false;

    /* bits[27:26]=01, I=1 (register offset) */
    if ((insn & 0x0E000000u) != 0x06000000u)
        return false;

    /* P=1, U=1, W=0, L=1 */
    if (!(insn & (1u << 24)))
        return false;
    if (!(insn & (1u << 23)))
        return false;
    if (insn & (1u << 21))
        return false;
    if (!(insn & (1u << 20)))
        return false;

    /* imm5=0, type=0, bit4=0: LSL #0 only */
    if (insn & 0x00000FF0u)
        return false;

    unsigned rn_ = (insn >> 16) & 15u;
    unsigned rd_ = (insn >> 12) & 15u;
    unsigned rm_ = insn & 15u;

    /* No PC base/offset; reject PC/SP/LR destination for the narrow fix. */
    if (rn_ == 15u || rm_ == 15u)
        return false;
    if (rd_ >= 13u)
        return false;

    if (rn) *rn = rn_;
    if (rd) *rd = rd_;
    if (rm) *rm = rm_;
    if (size) *size = (insn & (1u << 22)) ? 1u : 4u; /* B=1 byte, B=0 word */
    return true;
}

/* Validate the effective address and low-region state for the classified
 * instruction.  Returns LOWPAGE_OK only for a zero-fill-safe read. */
static inline uint32_t native_lowpage_arm_reg_address(uint32_t fault,
                                                      uint32_t base,
                                                      uint32_t offset,
                                                      unsigned size,
                                                      bool low_host_set,
                                                      bool fixed_mapping,
                                                      uint32_t *effective)
{
    uint64_t address = (uint64_t)base + (uint64_t)offset;
    if (address > 0xFFFFFFFFu)
        return LOWPAGE_REJECT_RANGE;

    uint32_t addr = (uint32_t)address;
    if (effective) *effective = addr;

    if (addr != fault)
        return LOWPAGE_REJECT_MISMATCH;
    if (addr >= 0x80000u || (uint64_t)addr + size > 0x80000u)
        return LOWPAGE_REJECT_RANGE;
    if (size == 4u && (addr & 3u))
        return LOWPAGE_REJECT_ALIGN;
    if (low_host_set || fixed_mapping)
        return LOWPAGE_REJECT_MAPPED;
    return LOWPAGE_OK;
}

#endif /* VMRP_NATIVE_LOWPAGE_DECODE_H */
