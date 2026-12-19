#pragma once
#include <windows.h>
#include <cwchar>
#include <filesystem>
#include <tlhelp32.h>
#include <stdexcept>
#include <string>
#include "vendor/runtime_module.h"

using InitializeFn = void(*)(void*);

inline bool IsExecutableInitializeAddress(void* address) {
    MEMORY_BASIC_INFORMATION info{};
    constexpr DWORD executable = PAGE_EXECUTE | PAGE_EXECUTE_READ |
                                 PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return VirtualQuery(address, &info, sizeof(info)) && info.State == MEM_COMMIT &&
           info.Type == MEM_IMAGE && !(info.Protect & PAGE_GUARD) && (info.Protect & executable);
}

inline bool IsMazzleInitializeHook(void* address) {
    HMODULE owner{};
    if (!IsExecutableInitializeAddress(address) ||
        !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(address), &owner)) return false;

    const auto name = std::filesystem::path(RuntimeModule::ModulePath(owner)).filename();
    // Accept both distribution names during the v33 rename.
    if (_wcsicmp(name.c_str(), L"Mazzle_BG3_Audio2Face.dll") &&
        _wcsicmp(name.c_str(), L"Mazzle_Speech_Unleasher_Chatterbox.dll") &&
        _wcsicmp(name.c_str(), L"Mazzle_Speech_Unleasher_NVDA.dll") &&
        _wcsicmp(name.c_str(), L"Mazzle_Audio2Face.dll") &&
        _wcsicmp(name.c_str(), L"Mazzle_Chatterbox.dll") &&
        _wcsicmp(name.c_str(), L"Mazzle_NVDA.dll")) return false;

    auto hook = GetProcAddress(owner, "MazzleClientInitializeHook");
    return IsExecutableInitializeAddress(reinterpret_cast<void*>(hook)) &&
           reinterpret_cast<void*(*)()>(hook)() == address;
}

inline void InstallClientInitializeHook(void** slot, void* expected,
                                        InitializeFn replacement, InitializeFn& next) {
    const auto name = L"Local\\MazzleClientInitialize-" + std::to_wstring(GetCurrentProcessId());
    struct Lock {
        HANDLE handle;
        bool acquired = false;
        ~Lock() {
            if (acquired) ReleaseMutex(handle);
            if (handle) CloseHandle(handle);
        }
    } lock{CreateMutexW(nullptr, FALSE, name.c_str())};
    if (!lock.handle) throw std::runtime_error("Cannot create client initialization hook mutex");
    const auto wait = WaitForSingleObject(lock.handle, 5000);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED)
        throw std::runtime_error("Cannot acquire client initialization hook mutex");
    lock.acquired = true;

    if (!IsExecutableInitializeAddress(expected))
        throw std::runtime_error("Resolved client initialization function is not executable");

    void* previous = *slot;
    void* hook = reinterpret_cast<void*>(replacement);
    if (previous == hook) return;
    if (previous != expected && !IsMazzleInitializeHook(previous))
        throw std::runtime_error("Unrecognized client initialization hook; no hook installed");

    DWORD protection{};
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &protection))
        throw std::runtime_error("Cannot update client Initialize virtual slot");
    next = reinterpret_cast<InitializeFn>(previous);
    const auto observed = InterlockedCompareExchangePointer(slot, hook, previous);
    DWORD ignored{};
    VirtualProtect(slot, sizeof(void*), protection, &ignored);
    if (observed != previous)
        throw std::runtime_error("Client initialization hook changed during registration");
}
