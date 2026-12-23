#include <spdlog/spdlog.h>
#include <MinHook.h>

#include "Arm64EC.hpp"
#include "FunctionHookMinHook.hpp"

using namespace std;


bool g_isMinHookInitialized{ false };

FunctionHookMinHook::FunctionHookMinHook(Address target, Address destination)
    : m_target{ 0 },
    m_destination{ 0 },
    m_original{ 0 }
{
    spdlog::info("Attempting to hook {:p}->{:p}", target.ptr(), destination.ptr());

    // Initialize MinHook if it hasn't been already.
    if (!g_isMinHookInitialized && MH_Initialize() == MH_OK) {
        g_isMinHookInitialized = true;
    }

    // Check before MH_CreateHook: it would decode the ARM64 code as x86-64 to build a trampoline.
    if (utility::is_arm64ec_code(target.as<uintptr_t>())) {
        spdlog::error("Failed to hook {:p}: target is ARM64EC code", target.ptr());
        return;
    }

    // Create the hook. Call create afterwards to prevent race conditions accessing FunctionHookMinHook before it leaves its constructor.
    if (auto status = MH_CreateHook(target.as<LPVOID>(), destination.as<LPVOID>(), (LPVOID*)&m_original); status == MH_OK) {
        m_target = target;
        m_destination = destination;

        spdlog::info("Hook init successful {:p}->{:p}", target.ptr(), destination.ptr());
    }
    else {
        spdlog::error("Failed to hook {:p}: {}", target.ptr(), MH_StatusToString(status));
    }
}

FunctionHookMinHook::~FunctionHookMinHook() {
    remove();
}

bool FunctionHookMinHook::create() {
    if (m_target == 0 || m_destination == 0 || m_original == 0) {
        spdlog::error("FunctionHookMinHook not initialized");
        return false;
    }

    const auto status = MH_EnableHook((LPVOID)m_target);

    // Already enabled: idempotent, like FunctionHook::create().
    if (status == MH_ERROR_ENABLED) {
        return true;
    }

    if (status != MH_OK) {
        spdlog::error("Failed to hook {:x}: {}", m_target, MH_StatusToString(status));

        // The hook was created in the constructor: MH_RemoveHook also removes one that was never enabled.
        MH_RemoveHook((LPVOID)m_target);

        m_original = 0;
        m_destination = 0;
        m_target = 0;
        return false;
    }

    spdlog::info("Hooked {:x}->{:x}", m_target, m_destination);
    return true;
}

bool FunctionHookMinHook::remove() {
    // Don't try to remove invalid hooks.
    if (m_original == 0) {
        return true;
    }

    // Disable then remove the hook. MH_DisableHook reports MH_ERROR_DISABLED for a hook that was
    // never enabled; MH_RemoveHook removes it all the same.
    const auto disable_status = MH_DisableHook((LPVOID)m_target);
    if (disable_status != MH_OK && disable_status != MH_ERROR_DISABLED) {
        return false;
    }

    if (MH_RemoveHook((LPVOID)m_target) != MH_OK) {
        return false;
    }

    // Invalidate the members.
    m_target = 0;
    m_destination = 0;
    m_original = 0;

    return true;
}