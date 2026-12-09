#include "core_patches.h"
#include "fake_egl.h"

#include <mcpelauncher/linker.h>
#include <mcpelauncher/patch_utils.h>
#include <log.h>

#include <cstdint>
#include <cstring>

CorePatches::GameWindowHandle CorePatches::currentGameWindowHandle;
std::vector<std::function<void()>> CorePatches::onWindowCreatedCallbacks;

namespace {

// 1.26.70.3 (x86_64) moved one static profiler category (a small descriptor at
// 0x18774360) into the .data range that Google Play's integrity protection leaves
// encrypted on disk; unlike Android, the pairip VM never restores that range here.
// The descriptor is therefore never constructed, and the first code that registers it
// crashes while dereferencing the raw bytes at descriptor+0x10
// (libminecraftpe.so+0x9d8e580, r14 = 0x532564b4695e36a2).
//
// The next category (0x18789820) is a normal, already initialised descriptor of the
// same type and is registered by its own init code with the same arguments. Point the
// broken registration at it: the registry deduplicates by descriptor pointer, so this
// is equivalent to the intended registration and does not create a second entry.
//
// The broken category also registers a destructor for its never-constructed descriptor
// via __cxa_atexit; running it at shutdown would dereference the same garbage pointer,
// so that one registration is skipped.
constexpr uintptr_t kProfilerLea        = 0x9d585dc; // lea 0x18774360(%rip),%rsi
constexpr uintptr_t kProfilerAtexitLea  = 0x9d58878; // lea 0x18774360(%rip),%rsi
constexpr uintptr_t kProfilerAtexitCall = 0x9d58886; // call __cxa_atexit@plt
constexpr uintptr_t kScrambledProfiler  = 0x18774360;
constexpr uintptr_t kValidProfiler      = 0x18789820;

// Read the target vaddr of a `48 8d 35 <disp32>` (lea disp(%rip),%rsi) instruction.
bool readRipRelativeLea(uintptr_t libBase, uintptr_t insnVaddr, uintptr_t& targetVaddr) {
    static const uint8_t prefix[] = {0x48, 0x8d, 0x35}; // lea disp32(%rip), %rsi
    auto insn = (const uint8_t*)(libBase + insnVaddr);
    if(memcmp(insn, prefix, sizeof(prefix)) != 0)
        return false;

    int32_t disp;
    memcpy(&disp, insn + 3, sizeof(disp));
    targetVaddr = insnVaddr + 7 + (intptr_t)disp;
    return true;
}

void patchScrambledProfilerDescriptor(void* handle) {
    auto libBase = (uintptr_t)linker::get_library_base(handle);
    if(!libBase)
        return;

    // Only apply to the exact build layout we verified. Every check below has to pass,
    // and all other versions (including 1.26.66.1) fail the first instruction compare.
    uintptr_t target;
    if(!readRipRelativeLea(libBase, kProfilerLea, target) || target != kScrambledProfiler)
        return;
    if(!readRipRelativeLea(libBase, kProfilerAtexitLea, target) || target != kScrambledProfiler)
        return;

    static const uint8_t atexitCall[] = {0xe8, 0x55, 0x93, 0x0e, 0x0e}; // call __cxa_atexit
    auto atexitInsn = (uint8_t*)(libBase + kProfilerAtexitCall);
    if(memcmp(atexitInsn, atexitCall, sizeof(atexitCall)) != 0)
        return;

    // Make sure the replacement really is an initialised descriptor of this type:
    // +0x08 holds the category index (0x11) and +0x10/+0x14 are the lazy cache fields.
    auto validDescriptor = (const uint32_t*)(libBase + kValidProfiler);
    if(validDescriptor[2] != 0x11 || validDescriptor[4] != 0 || validDescriptor[5] != 0) {
        Log::warn("CorePatches", "Not patching scrambled profiler descriptor: unexpected replacement layout");
        return;
    }

    int32_t newDisp = (int32_t)(kValidProfiler - (kProfilerLea + 7));
    memcpy((uint8_t*)(libBase + kProfilerLea) + 3, &newDisp, sizeof(newDisp));
    __builtin___clear_cache((char*)(libBase + kProfilerLea), (char*)(libBase + kProfilerLea) + 7);

    // Skip the destructor registration for the never-constructed descriptor.
    memset(atexitInsn, 0x90, sizeof(atexitCall));
    __builtin___clear_cache((char*)atexitInsn, (char*)atexitInsn + sizeof(atexitCall));

    Log::info("CorePatches", "Patched scrambled 1.26.70.x profiler descriptor");
}

}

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

    patchScrambledProfilerDescriptor(handle);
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
