/*
 * Host-side regression test for bridge_init()/bridge state lifecycle across
 * repeated VM create/destroy cycles in one process.
 *
 * The Q10 lifecycle failure (M10) was: cycle 1 loaded/unloaded cleanly, but
 * cycle 2 aborted in bridge_init()->hooks_init() with
 * "bridge_insert() failed 0x280004 exists." because the static bridge hash
 * table was not reset when the guest VM was destroyed and re-created.
 *
 * This test uses a minimal fake ArmRuntime (only register/memory/code-hook
 * bookkeeping) plus the real guest memory manager, bridge_init(), and
 * bridge_dispatch() for _mr_c_function_new.  It also verifies that stale
 * guest pointers such as mr_c_function_P are not reused across cycles.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../header/vmrp.h"
#include "../header/memory.h"
#include "../header/guest_memory.h"
#include "../header/arm_runtime.h"
#include "../arm_runtime_internal.h"
#include "../header/fileLib.h"
#include "../header/network.h"
#include "../header/audio.h"
#include "../header/utils.h"
#include "../header/bridge.h"

uint8_t *mrpMemPtr;

/* ---- Minimal stubs for bridge callbacks not exercised by this test ---- */
uint32_t copyStrToMrp(char *str) { (void)str; return 0; }
int64_t get_uptime_ms(void) { return 0; }
int64_t get_time_ms(void) { return 0; }
int32_t getDatetime(mr_datetime *datetime) {
    if (datetime) memset(datetime, 0, sizeof(*datetime));
    return 0;
}
int32_t my_open(const char *filename, uint32_t mode) {
    (void)filename; (void)mode; return 0;
}
int32_t my_close(int32_t f) { (void)f; return 0; }
int32_t my_seek(int32_t f, int32_t pos, int method) {
    (void)f; (void)pos; (void)method; return 0;
}
int32_t my_read(int32_t f, void *p, uint32_t l) {
    (void)f; (void)p; (void)l; return 0;
}
int32_t my_write(int32_t f, void *p, uint32_t l) {
    (void)f; (void)p; (void)l; return 0;
}
int32_t my_rename(const char *oldname, const char *newname) {
    (void)oldname; (void)newname; return 0;
}
int32_t my_remove(const char *filename) { (void)filename; return 0; }
int32_t my_getLen(const char *filename) { (void)filename; return 0; }
int32_t my_mkDir(const char *name) { (void)name; return 0; }
int32_t my_rmDir(const char *name) { (void)name; return 0; }
int32_t my_info(const char *filename) { (void)filename; return 0; }
int32_t my_opendir(const char *name) { (void)name; return 0; }
char *my_readdir(int32_t f) { (void)f; return NULL; }
int32_t my_closedir(int32_t f) { (void)f; return 0; }
int32_t my_closeNetwork(void) { return 0; }
int32_t my_initNetwork(ArmRuntime *runtime, MR_INIT_NETWORK_CB cb,
                       const char *mode, void *userData) {
    (void)runtime; (void)cb; (void)mode; (void)userData; return 0;
}
int32_t my_getHostByName(ArmRuntime *runtime, const char *name,
                         MR_GET_HOST_CB cb, void *userData) {
    (void)runtime; (void)name; (void)cb; (void)userData; return 0;
}
int32_t my_socket(int32_t type, int32_t protocol) {
    (void)type; (void)protocol; return 0;
}
int32_t my_closeSocket(int32_t s) { (void)s; return 0; }
int32_t my_sendto(int32_t s, const char *buf, int len, int32_t ip, uint16 port) {
    (void)s; (void)buf; (void)len; (void)ip; (void)port; return 0;
}
int32_t my_send(int32_t s, const char *buf, int len) {
    (void)s; (void)buf; (void)len; return 0;
}
int32_t my_recvfrom(int32_t s, char *buf, int len, int32_t *ip, uint16 *port) {
    (void)s; (void)buf; (void)len; (void)ip; (void)port; return 0;
}
int32_t my_recv(int32_t s, char *buf, int len) {
    (void)s; (void)buf; (void)len; return 0;
}
int32_t my_connect(int32_t s, int32_t ip, uint16 port, int32_t type) {
    (void)s; (void)ip; (void)port; (void)type; return 0;
}
int32_t my_getSocketState(int32_t s) { (void)s; return 0; }
int32_t vmrp_audio_play(int32_t type, const void *data, uint32_t data_len,
                        int32_t loop) {
    (void)type; (void)data; (void)data_len; (void)loop; return 0;
}
int32_t vmrp_audio_stop(int32_t type) { (void)type; return 0; }
void guiDrawBitmap(uint16_t *bmp, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)bmp; (void)x; (void)y; (void)w; (void)h;
}
int32_t timerStart(uint16_t t) { (void)t; return 0; }
int32_t timerStop(void) { return 0; }
int32_t editCreate(const char *title, const char *text, int32_t type,
                   int32_t max_size) {
    (void)title; (void)text; (void)type; (void)max_size; return 0;
}
int32_t editRelease(int32_t edit) { (void)edit; return 0; }
char *editGetText(int32_t edit) { (void)edit; return NULL; }
void *arm_runtime_unicorn_native_handle(ArmRuntime *runtime) {
    (void)runtime; return NULL;
}

/* ---- Minimal fake ArmRuntime backend ---- */
typedef struct FakeBackend {
    uint32_t regs[ARM_RUNTIME_FPSCR + 1];
} FakeBackend;

static void fake_destroy(ArmRuntime *runtime) { (void)runtime; }

static bool fake_reg_read(ArmRuntime *runtime, ArmRegister reg, uint32_t *value) {
    FakeBackend *backend = arm_runtime_backend_data(runtime);
    if (!backend || !value || (unsigned)reg > ARM_RUNTIME_FPSCR) return false;
    *value = backend->regs[reg];
    return true;
}

static bool fake_reg_write(ArmRuntime *runtime, ArmRegister reg, uint32_t value) {
    FakeBackend *backend = arm_runtime_backend_data(runtime);
    if (!backend || (unsigned)reg > ARM_RUNTIME_FPSCR) return false;
    backend->regs[reg] = value;
    return true;
}

static bool fake_mem_read(ArmRuntime *runtime, GuestAddr address, void *data,
                          size_t size) {
    return guest_memory_read(arm_runtime_memory(runtime), address, data, size);
}

static bool fake_mem_write(ArmRuntime *runtime, GuestAddr address,
                           const void *data, size_t size) {
    return guest_memory_write(arm_runtime_memory(runtime), address, data, size);
}

static ArmRunResult fake_run(ArmRuntime *runtime, const ArmRunOptions *options) {
    (void)runtime; (void)options;
    return (ArmRunResult){.reason = ARM_STOP_RETURN};
}

static bool fake_add_code_hook(ArmRuntime *runtime, GuestAddr begin,
                               GuestAddr end, ArmCodeHook callback,
                               void *user_data) {
    (void)runtime; (void)begin; (void)end; (void)callback; (void)user_data;
    return true;
}

static const ArmRuntimeOps fake_ops = {
    .destroy = fake_destroy,
    .reg_read = fake_reg_read,
    .reg_write = fake_reg_write,
    .mem_read = fake_mem_read,
    .mem_write = fake_mem_write,
    .run = fake_run,
    .add_code_hook = fake_add_code_hook,
};

#define MR_TABLE_ENTRY_OFFSET 0x64u /* _mr_c_function_new */
#define EXPECTED_TABLE_START (MEMORY_MANAGER_ADDRESS + 4u)

static int run_cycle(unsigned cycle)
{
    GuestMemory memory;
    memset(&memory, 0, sizeof(memory));
    if (!guest_memory_init(&memory, START_ADDRESS, TOTAL_MEMORY)) {
        printf("FAIL cycle %u: guest_memory_init\n", cycle);
        return 1;
    }
    mrpMemPtr = memory.main.host;
    initMemoryManager(MEMORY_MANAGER_ADDRESS, MEMORY_MANAGER_SIZE);

    FakeBackend backend;
    memset(&backend, 0, sizeof(backend));
    ArmRuntime *runtime = arm_runtime_alloc(&fake_ops, ARM_BACKEND_NATIVE,
                                            &memory, &backend);
    if (!runtime) {
        printf("FAIL cycle %u: arm_runtime_alloc\n", cycle);
        guest_memory_destroy(&memory);
        return 1;
    }

    /* Cycle 2/3 fail here on the old code with exit(1) from hooks_init(). */
    if (bridge_init(runtime) != 0) {
        printf("FAIL cycle %u: bridge_init\n", cycle);
        arm_runtime_destroy(runtime);
        guest_memory_destroy(&memory);
        return 1;
    }

    /* Exercise br__mr_c_function_new() so mr_c_function_P is populated on
     * every cycle; a stale pointer from the previous cycle would be freed
     * against the new guest memory on cycle 2+. */
    backend.regs[ARM_RUNTIME_R0] = MEMORY_MANAGER_ADDRESS + 0x40000u;
    backend.regs[ARM_RUNTIME_R1] = 20u;
    backend.regs[ARM_RUNTIME_LR] = CODE_ADDRESS;
    if (!bridge_dispatch(runtime, EXPECTED_TABLE_START + MR_TABLE_ENTRY_OFFSET)) {
        printf("FAIL cycle %u: bridge_dispatch(_mr_c_function_new)\n", cycle);
        arm_runtime_destroy(runtime);
        guest_memory_destroy(&memory);
        return 1;
    }

    uint32_t mr_c_function = 0;
    if (!arm_runtime_mem_read(runtime, CODE_ADDRESS + 4, &mr_c_function, 4) ||
        mr_c_function < MEMORY_MANAGER_ADDRESS ||
        mr_c_function >= MEMORY_MANAGER_ADDRESS + MEMORY_MANAGER_SIZE) {
        printf("FAIL cycle %u: invalid mr_c_function_P guest addr=0x%X\n",
               cycle, mr_c_function);
        arm_runtime_destroy(runtime);
        guest_memory_destroy(&memory);
        return 1;
    }

    /* The memory manager must still hand out a non-overlapping block. */
    void *sentinel = my_mallocExt(32);
    if (!sentinel) {
        printf("FAIL cycle %u: my_mallocExt after dispatch\n", cycle);
        arm_runtime_destroy(runtime);
        guest_memory_destroy(&memory);
        return 1;
    }
    uint32_t sentinel_addr = toMrpMemAddr(sentinel);
    if (sentinel_addr >= mr_c_function && sentinel_addr < mr_c_function + 20u) {
        printf("FAIL cycle %u: overlapping allocation mr=0x%X sentinel=0x%X\n",
               cycle, mr_c_function, sentinel_addr);
        arm_runtime_destroy(runtime);
        guest_memory_destroy(&memory);
        return 1;
    }

    printf("ok: cycle %u bridge_init + dispatch + alloc (mr_c_function=0x%X)\n",
           cycle, mr_c_function);

    arm_runtime_destroy(runtime);
    guest_memory_destroy(&memory);
    mrpMemPtr = NULL;
    return 0;
}

int main(void)
{
    const unsigned cycles = 3;
    unsigned failures = 0;

    for (unsigned cycle = 1; cycle <= cycles; ++cycle)
        failures += (unsigned)run_cycle(cycle);

    if (failures == 0) {
        printf("BRIDGE_LIFECYCLE_TEST_PASS cycles=%u\n", cycles);
        return 0;
    }
    printf("BRIDGE_LIFECYCLE_TEST_FAIL failures=%u\n", failures);
    return 1;
}
