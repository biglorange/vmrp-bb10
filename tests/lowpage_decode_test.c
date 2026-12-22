/*
 * Host-side unit test for the narrow ARM low-page decode classifier.
 *
 * This does not test the QNX signal handler; it verifies the pure encoding
 * predicate and the positive/negative vectors from the C1 review.
 */
#include "../header/native_lowpage_decode.h"

#include <stdio.h>

typedef struct {
    uint32_t insn;
    int expect;
    unsigned rn, rd, rm, size;
    const char *name;
} Vector;

int main(void)
{
    static const Vector vectors[] = {
        { 0xE7D60004u, 1, 6, 0, 4, 1, "LDRB r0,[r6,r4] (Mahjong fault)" },
        { 0xE7960004u, 1, 6, 0, 4, 4, "LDR r0,[r6,r4] (word form)" },
        { 0xE5D60004u, 0, 0, 0, 0, 0, "I=0 immediate offset" },
        { 0xE6D60004u, 0, 0, 0, 0, 0, "P=0 post-index" },
        { 0xE7560004u, 0, 0, 0, 0, 0, "U=0 subtract" },
        { 0xE7F60004u, 0, 0, 0, 0, 0, "W=1 writeback" },
        { 0xE7C60004u, 0, 0, 0, 0, 0, "L=0 store" },
        { 0xE7D60024u, 0, 0, 0, 0, 0, "shift type=1 (LSR)" },
        { 0xE7D60014u, 0, 0, 0, 0, 0, "bit4=1 register shift" },
        { 0xE7DF0004u, 0, 0, 0, 0, 0, "Rn=PC" },
        { 0xE7D6F004u, 0, 0, 0, 0, 0, "Rd=PC" },
        { 0xE7D6000Fu, 0, 0, 0, 0, 0, "Rm=PC" },
        { 0xE7D6D004u, 0, 0, 0, 0, 0, "Rd=SP" },
        { 0xE7D6E004u, 0, 0, 0, 0, 0, "Rd=LR" },
        { 0x17D60004u, 0, 0, 0, 0, 0, "cond=NE (not AL)" },
        { 0xE1D600B0u, 0, 0, 0, 0, 0, "LDRH (extra load class)" },
        { 0xE896000Fu, 0, 0, 0, 0, 0, "LDM" },
        { 0xE0060094u, 0, 0, 0, 0, 0, "multiply" },
        { 0xEA000000u, 0, 0, 0, 0, 0, "branch" },
        { 0xE0860004u, 0, 0, 0, 0, 0, "data processing" },
    };

    unsigned failures = 0;
    for (size_t i = 0; i < sizeof(vectors) / sizeof(vectors[0]); ++i) {
        unsigned rn = 0, rd = 0, rm = 0, size = 0;
        int got = native_lowpage_arm_reg_classify(vectors[i].insn, &rn, &rd,
                                                   &rm, &size) ? 1 : 0;
        if (got != vectors[i].expect) {
            printf("FAIL %s: got=%d expect=%d\n", vectors[i].name, got,
                   vectors[i].expect);
            ++failures;
            continue;
        }
        if (got && (rn != vectors[i].rn || rd != vectors[i].rd ||
                    rm != vectors[i].rm || size != vectors[i].size)) {
            printf("FAIL %s: fields rn=%u rd=%u rm=%u size=%u\n",
                   vectors[i].name, rn, rd, rm, size);
            ++failures;
            continue;
        }
        printf("ok: %s\n", vectors[i].name);
    }

    typedef struct {
        uint32_t fault, base, offset;
        unsigned size;
        bool low_host_set, fixed_mapping;
        uint32_t expect;
        const char *name;
    } AddrVector;

    static const AddrVector addr_vectors[] = {
        { 0x00000u, 0x00000u, 0x00000u, 1, false, false, LOWPAGE_OK,
          "byte at 0" },
        { 0x00000u, 0x00000u, 0x00000u, 4, false, false, LOWPAGE_OK,
          "aligned word at 0" },
        { 0x00010u, 0x00008u, 0x00008u, 1, false, false, LOWPAGE_OK,
          "base+offset matches" },
        { 0x7FFFFu, 0x7FFFFu, 0x00000u, 1, false, false, LOWPAGE_OK,
          "last low byte" },
        { 0x00001u, 0x00000u, 0x00000u, 1, false, false,
          LOWPAGE_REJECT_MISMATCH, "fault mismatch" },
        { 0x80000u, 0x80000u, 0x00000u, 1, false, false,
          LOWPAGE_REJECT_RANGE, "at low-page end" },
        { 0x7FFFFu, 0x7FFFFu, 0x00000u, 4, false, false,
          LOWPAGE_REJECT_RANGE, "word crosses low-page end" },
        { 0x00002u, 0x00002u, 0x00000u, 4, false, false,
          LOWPAGE_REJECT_ALIGN, "unaligned word" },
        { 0x00000u, 0x00000u, 0x00000u, 1, true, false,
          LOWPAGE_REJECT_MAPPED, "low host mapped" },
        { 0x00000u, 0x00000u, 0x00000u, 1, false, true,
          LOWPAGE_REJECT_MAPPED, "fixed low mapping" },
        { 0x00000u, 0xFFFFFFFFu, 0x00002u, 1, false, false,
          LOWPAGE_REJECT_RANGE, "address overflow" },
    };

    for (size_t i = 0; i < sizeof(addr_vectors) / sizeof(addr_vectors[0]); ++i) {
        uint32_t effective = 0;
        uint32_t got = native_lowpage_arm_reg_address(
            addr_vectors[i].fault, addr_vectors[i].base,
            addr_vectors[i].offset, addr_vectors[i].size,
            addr_vectors[i].low_host_set, addr_vectors[i].fixed_mapping,
            &effective);
        if (got != addr_vectors[i].expect) {
            printf("FAIL %s: reason=%u expect=%u\n", addr_vectors[i].name,
                   (unsigned)got, (unsigned)addr_vectors[i].expect);
            ++failures;
            continue;
        }
        printf("ok: %s\n", addr_vectors[i].name);
    }

    if (!native_lowpage_arm_pc_aligned(0x1000u)) {
        printf("FAIL ARM pc 0x1000 should be aligned\n");
        ++failures;
    } else {
        printf("ok: ARM pc 0x1000 aligned\n");
    }
    if (native_lowpage_arm_pc_aligned(0x1002u) ||
        native_lowpage_arm_pc_aligned(0x1001u) ||
        native_lowpage_arm_pc_aligned(0x1003u)) {
        printf("FAIL unaligned ARM pc accepted\n");
        ++failures;
    } else {
        printf("ok: unaligned ARM pc rejected\n");
    }

    printf("RESULT: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}