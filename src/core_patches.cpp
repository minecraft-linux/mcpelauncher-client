#include "core_patches.h"
#include "fake_egl.h"

#include <mcpelauncher/linker.h>
#include <mcpelauncher/patch_utils.h>
#include <log.h>

#include <cstdint>
#include <cstring>
#if defined(__APPLE__) && defined(__aarch64__)
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#endif

CorePatches::GameWindowHandle CorePatches::currentGameWindowHandle;
std::vector<std::function<void()>> CorePatches::onWindowCreatedCallbacks;

#if defined(__aarch64__)
namespace {

// 1.26.70.3 (arm64-v8a) places one static profiler category descriptor at 0x140f0a50,
// 8 bytes before the start of a .data range that Google Play's integrity protection
// leaves encrypted on disk. The launcher never restores that range (it also stays
// encrypted in 1.26.62.1, where nothing at startup reads it), so the descriptor's
// lazy-cache field at +0x10 holds raw encrypted bytes. The first registration of the
// descriptor dereferences it and crashes (libminecraftpe.so+0x8e1fcf4).
//
// The descriptor at 0x14105f70 has the same type and category index (0x11), is outside
// the encrypted range and is registered by its own code with the same arguments. Point
// the broken registration at it; the registry deduplicates by descriptor pointer.
// Also skip the __cxa_atexit registration of the never-constructed descriptor, since its
// destructor would read the same garbage at shutdown.
//
// This is the arm64 counterpart of the x86_64 workaround in mcpelauncher-client#166.
constexpr uintptr_t kRegisterAdrp = 0x8df927c;  // adrp x1, 0x140f0000
constexpr uintptr_t kRegisterAdd = 0x8df9280;   // add  x1, x1, #0xa50
constexpr uintptr_t kRegisterCall = 0x8df9284;  // bl   <register category>
constexpr uintptr_t kAtexitAdrp = 0x8df940c;    // adrp x1, 0x140f0000
constexpr uintptr_t kAtexitAdd = 0x8df9410;     // add  x1, x1, #0xa50
constexpr uintptr_t kAtexitCall = 0x8df941c;    // bl   __cxa_atexit
constexpr uintptr_t kScrambledProfiler = 0x140f0a50;
constexpr uintptr_t kValidProfiler = 0x14105f70;

constexpr uint32_t kExpectedRegisterCall = 0x94009a7d;
constexpr uint32_t kExpectedAtexitCall = 0x952f533c;
constexpr uint32_t kNop = 0xd503201f;

uint32_t readInsn(uintptr_t base, uintptr_t vaddr) {
    uint32_t insn;
    memcpy(&insn, (const void*)(base + vaddr), sizeof(insn));
    return insn;
}

// adrp xd, page  /  add xd, xd, #imm12  ->  target vaddr, or 0 if the pair does not match.
uintptr_t decodeAdrpAdd(uint32_t adrp, uint32_t add, uintptr_t adrpVaddr, uint32_t reg) {
    if((adrp & 0x9f00001f) != (0x90000000 | reg) || (add & 0xffc003ff) != (0x91000000 | (reg << 5) | reg))
        return 0;
    int64_t imm = (int64_t)((((adrp >> 5) & 0x7ffff) << 2) | ((adrp >> 29) & 3));
    imm = (imm << 43) >> 43;  // sign-extend 21 bits
    uintptr_t page = (adrpVaddr & ~(uintptr_t)0xfff) + (uintptr_t)(imm << 12);
    return page + ((add >> 10) & 0xfff);
}

uint32_t encodeAdrp(uintptr_t adrpVaddr, uintptr_t target, uint32_t reg) {
    int64_t pages = (int64_t)((target & ~(uintptr_t)0xfff) - (adrpVaddr & ~(uintptr_t)0xfff)) >> 12;
    uint32_t imm = (uint32_t)pages & 0x1fffff;
    return 0x90000000 | ((imm & 3) << 29) | ((imm >> 2) << 5) | reg;
}

uint32_t encodeAdd(uintptr_t target, uint32_t reg) {
    return 0x91000000 | ((uint32_t)(target & 0xfff) << 10) | (reg << 5) | reg;
}

void writeInsn(uintptr_t base, uintptr_t vaddr, uint32_t insn) {
    void* addr = (void*)(base + vaddr);
#if defined(__APPLE__)
    pthread_jit_write_protect_np(0);
    memcpy(addr, &insn, sizeof(insn));
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(addr, sizeof(insn));
#else
    memcpy(addr, &insn, sizeof(insn));
    __builtin___clear_cache((char*)addr, (char*)addr + sizeof(insn));
#endif
}

void patchScrambledProfilerDescriptor(void* handle) {
    auto base = (uintptr_t)linker::get_library_base(handle);
    if(!base)
        return;

    // Only apply to the exact build layout that was verified. Every check has to pass;
    // all other versions fail the first comparison.
    if(decodeAdrpAdd(readInsn(base, kRegisterAdrp), readInsn(base, kRegisterAdd), kRegisterAdrp, 1) != kScrambledProfiler)
        return;
    if(readInsn(base, kRegisterCall) != kExpectedRegisterCall)
        return;
    if(decodeAdrpAdd(readInsn(base, kAtexitAdrp), readInsn(base, kAtexitAdd), kAtexitAdrp, 1) != kScrambledProfiler)
        return;
    if(readInsn(base, kAtexitCall) != kExpectedAtexitCall)
        return;

    // The replacement has to be an initialised descriptor of this type:
    // +0x08 and +0x0c hold the category index (0x11), +0x10..+0x17 is the empty lazy cache.
    auto valid = (const uint32_t*)(base + kValidProfiler);
    if(valid[2] != 0x11 || valid[3] != 0x11 || valid[4] != 0 || valid[5] != 0) {
        Log::warn("CorePatches", "Not patching scrambled profiler descriptor: unexpected replacement layout");
        return;
    }

    writeInsn(base, kRegisterAdrp, encodeAdrp(kRegisterAdrp, kValidProfiler, 1));
    writeInsn(base, kRegisterAdd, encodeAdd(kValidProfiler, 1));
    writeInsn(base, kAtexitCall, kNop);

    Log::info("CorePatches", "Patched scrambled 1.26.70.3 (arm64) profiler descriptor");
}

}  // namespace
#endif

void CorePatches::install(void* handle) {
    // void* ptr = linker::dlsym(handle, "_ZN3web4http6client7details35verify_cert_chain_platform_specificERN5boost4asio3ssl14verify_contextERKSs");
    // PatchUtils::patchCallInstruction(ptr, (void*) +[]() { return true; }, true);

    void* appPlatform = linker::dlsym(handle, "_ZTV21AppPlatform_android23");
    if(appPlatform) {
        void** vta = &((void**)appPlatform)[2];
        PatchUtils::VtableReplaceHelper vtr(handle, vta, vta);
        vtr.replace("_ZN11AppPlatform16hideMousePointerEv", &hideMousePointer);
        vtr.replace("_ZN11AppPlatform16showMousePointerEv", &showMousePointer);
    } else {
        Log::debug("CorePatches", "Failed to patch, vtable _ZTV21AppPlatform_android23 not found");
    }
#if defined(__aarch64__)
    patchScrambledProfilerDescriptor(handle);
#endif
}

void CorePatches::showMousePointer() {
    currentGameWindowHandle.mouseLocked = false;
    currentGameWindowHandle.callbacks->setCursorLocked(false);
}

void CorePatches::hideMousePointer() {
    currentGameWindowHandle.mouseLocked = true;
    currentGameWindowHandle.callbacks->setCursorLocked(true);
}

bool CorePatches::isMouseLocked() {
    return currentGameWindowHandle.mouseLocked;
}

void CorePatches::setFullscreen(void* t, bool fullscreen) {
    currentGameWindowHandle.callbacks->setFullscreen(fullscreen);
}

void CorePatches::setPendingDelayedPaste() {
    currentGameWindowHandle.callbacks->setDelayedPaste();
}

void CorePatches::setGameWindow(std::shared_ptr<GameWindow> gameWindow) {
    currentGameWindowHandle.window = gameWindow;
}

void CorePatches::setGameWindowCallbacks(std::shared_ptr<WindowCallbacks> gameWindowCallbacks) {
    currentGameWindowHandle.callbacks = gameWindowCallbacks;
    for(size_t i = 0; i < onWindowCreatedCallbacks.size(); i++) {
        onWindowCreatedCallbacks[i]();
    }
}

void CorePatches::loadGameWindowLibrary() {
    std::unordered_map<std::string, void*> syms;

    syms["game_window_get_primary_window"] = (void*)+[]() -> GameWindowHandle* {
        return &currentGameWindowHandle;
    };

    syms["game_window_is_mouse_locked"] = (void*)+[](GameWindowHandle* handle) -> bool {
        return handle->mouseLocked;
    };

    syms["game_window_get_input_mode"] = (void*)+[](GameWindowHandle* handle) -> int {
        return (int)handle->callbacks->getInputMode();
    };

    syms["game_window_add_keyboard_callback"] = (void*)+[](GameWindowHandle* handle, void* user, bool (*callback)(void* user, int keyCode, int action)) {
        handle->callbacks->addKeyboardCallback(user, callback);
    };

    syms["game_window_add_mouse_button_callback"] = (void*)+[](GameWindowHandle* handle, void* user, bool (*callback)(void* user, double x, double y, int button, int action)) {
        handle->callbacks->addMouseButtonCallback(user, callback);
    };

    syms["game_window_add_mouse_position_callback"] = (void*)+[](GameWindowHandle* handle, void* user, bool (*callback)(void* user, double x, double y, bool relative)) {
        handle->callbacks->addMousePositionCallback(user, callback);
    };

    syms["game_window_add_mouse_scroll_callback"] = (void*)+[](GameWindowHandle* handle, void* user, bool (*callback)(void* user, double x, double y, double dx, double dy)) {
        handle->callbacks->addMouseScrollCallback(user, callback);
    };

    syms["game_window_add_window_creation_callback"] = (void*)+[](void* user, void (*onCreated)(void* user)) {
        onWindowCreatedCallbacks.emplace_back(std::bind(onCreated, user));
    };

    syms["game_window_add_swap_buffers_callback"] = (void*)+[](void* user, void (*callback)(void* user, EGLDisplay display, EGLSurface surface)) {
        FakeEGL::addSwapBuffersCallback(user, callback);
    };

    linker::load_library("libmcpelauncher_gamewindow.so", syms);
}
