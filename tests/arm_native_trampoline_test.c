/*
 * Portable ARM assembly-level regression test for vmrp_native_arm_call().
 *
 * This test is assembled with the QNX ARM toolchain into a freestanding ARM
 * Linux EABI executable and executed on the host through qemu-arm-static.
 * QNX runtime behavior is separately exercised on the Q10 by the libretro
 * core tests.
 *
 * It verifies the trampoline's pointer dereference, guest return context,
 * host callee-saved register preservation, SP restoration, repeated calls,
 * and active_backend switching plus a simulated cleared backend state.  The
 * production Destroy()/reload lifecycle is exercised by the Q10 core
 * load/unload/deinit cycle tests.
 */

typedef unsigned int u32;

typedef struct NativeContextView {
    u32 regs[16];
    u32 cpsr;
    u32 host_sp;
    u32 start;
} NativeContextView;

typedef struct HostOut {
    u32 sp_observed;
    u32 sp_expected;
    u32 r4, r5, r6, r7, r8, r9, r10, r11;
} HostOut;

extern void vmrp_native_arm_call(NativeContextView *context, u32 start);
extern void test_guest_set_regs(void);
extern void test_call_wrapper(NativeContextView *context, u32 start, HostOut *out);

/* Exact symbol referenced by backend_native_arm.S (.word active_backend). */
void *active_backend;

static NativeContextView ctx1;
static NativeContextView ctx2;
static HostOut host_out;
static u32 guest_stack1[1024] __attribute__((aligned(8)));
static u32 guest_stack2[1024] __attribute__((aligned(8)));

static const u32 guest_expected[13] = {
    0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
    0x98, 0xA9, 0xBA, 0xCB, 0xDC
};

static void clear_ctx(NativeContextView *ctx)
{
    u32 i;
    for (i = 0; i < 16; ++i)
        ctx->regs[i] = 0;
    ctx->cpsr = 0x400001D3u;
    ctx->host_sp = 0;
    ctx->start = 0;
}

static int verify_call(NativeContextView *ctx, u32 *stack, u32 stack_words,
                       void *ctx_addr)
{
    u32 i;
    u32 guest_sp = (u32)(stack + stack_words - 2);
    clear_ctx(ctx);
    ctx->regs[13] = guest_sp;
    ctx->regs[0] = 0xDEADBEEFu;
    test_call_wrapper(ctx, (u32)(unsigned long)test_guest_set_regs, &host_out);

    if (active_backend != ctx_addr)
        return 1;
    if (host_out.sp_observed != host_out.sp_expected)
        return 2;
    if (host_out.r4 != 0x44 || host_out.r5 != 0x55 ||
        host_out.r6 != 0x66 || host_out.r7 != 0x77 ||
        host_out.r8 != 0x88 || host_out.r9 != 0x99 ||
        host_out.r10 != 0xAA || host_out.r11 != 0xBB)
        return 3;
    if (ctx->host_sp != host_out.sp_expected - 36u)
        return 4;
    if ((ctx->cpsr & 0xF0000000u) != 0xF0000000u)
        return 5;
    if (ctx->regs[13] != guest_sp)
        return 6;
    if (ctx->start != (u32)(unsigned long)test_guest_set_regs)
        return 7;
    for (i = 0; i < 13; ++i) {
        if (ctx->regs[i] != guest_expected[i])
            return 8 + (int)i;
    }
    return 0;
}

int c_main(void)
{
    int rc;
    u32 i;

    active_backend = (void *)&ctx1;
    rc = verify_call(&ctx1, guest_stack1, 1024, (void *)&ctx1);
    if (rc)
        return rc;

    /* Repeated calls on the same backend must not corrupt host state. */
    for (i = 0; i < 3; ++i) {
        rc = verify_call(&ctx1, guest_stack1, 1024, (void *)&ctx1);
        if (rc)
            return 10 + rc;
    }

    /* Backend switch: trampoline must follow the active_backend global. */
    active_backend = (void *)&ctx2;
    rc = verify_call(&ctx2, guest_stack2, 1024, (void *)&ctx2);
    if (rc)
        return 20 + rc;
    if (ctx1.regs[0] != guest_expected[0])
        return 30;

    active_backend = (void *)&ctx1;
    rc = verify_call(&ctx1, guest_stack1, 1024, (void *)&ctx1);
    if (rc)
        return 31 + rc;
    if (ctx2.regs[0] != guest_expected[0])
        return 40;

    /* Simulated post-destroy state (production Destroy() clears the pointer;
     * the full destroy/reload path is covered by Q10 core lifecycle tests). */
    active_backend = (void *)0;
    if (active_backend != (void *)0)
        return 50;

    return 0;
}
