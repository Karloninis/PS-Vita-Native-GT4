#include <psp2kern/kernel/modulemgr.h>
#include <taihen.h>

static tai_hook_ref_t original;
static SceUID hook = -1;

static int forbidden(int a, int b, int c) {
    (void)a, (void)b, (void)c;
    return 0;
}

void _start() __attribute__((weak, alias("module_start")));
int module_start(SceSize size, const void *args) {
    (void)size, (void)args;
    tai_module_info_t info;
    info.size = sizeof info;
    if (taiGetModuleInfoForKernel(KERNEL_PID, "SceKernelThreadMgr", &info) < 0) return SCE_KERNEL_START_FAILED;
    hook = taiHookFunctionOffsetForKernel(KERNEL_PID, &original, info.modid, 0, 0x114C, 1, forbidden);
    return hook < 0 ? SCE_KERNEL_START_FAILED : SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize size, const void *args) {
    (void)size, (void)args;
    if (hook >= 0) taiHookReleaseForKernel(hook, original);
    return SCE_KERNEL_STOP_SUCCESS;
}
