#include <atomic>
#include <cstdint>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#include "prx/libc/include/Shutdown.hpp"
#include "AudioOutShutdown.hpp"

namespace {

std::atomic<std::uint32_t> inside{0};
std::atomic<bool> stopping{false};

#ifdef _WIN32
struct ThreadDepthSlot final {
    DWORD key;
    ThreadDepthSlot() : key(TlsAlloc()) {}
    ~ThreadDepthSlot() {
        if (key != TLS_OUT_OF_INDEXES) TlsFree(key);
    }
};

DWORD DepthSlot() {
    static const ThreadDepthSlot slot;
    return slot.key;
}

std::uint32_t GetThreadDepth() {
    const DWORD slot = DepthSlot();
    if (slot == TLS_OUT_OF_INDEXES) return 0;
    const DWORD lastError = GetLastError();
    const auto depth = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(TlsGetValue(slot)));
    SetLastError(lastError);
    return depth;
}

void SetThreadDepth(std::uint32_t depth) {
    const DWORD slot = DepthSlot();
    if (slot == TLS_OUT_OF_INDEXES) return;
    const DWORD lastError = GetLastError();
    TlsSetValue(slot, reinterpret_cast<void*>(static_cast<std::uintptr_t>(depth)));
    SetLastError(lastError);
}
#else
thread_local std::uint32_t threadDepth{0};

std::uint32_t GetThreadDepth() {
    return threadDepth;
}

void SetThreadDepth(std::uint32_t depth) {
    threadDepth = depth;
}
#endif

void Leave() {
    if (inside.fetch_sub(1) == 1 || stopping.load()) inside.notify_all();
}

void Stop() {
    stopping.store(true);
    const auto depth = GetThreadDepth();
    for (auto count = inside.load(); count > depth; count = inside.load()) inside.wait(count);
}

}

AudioOutCall::AudioOutCall() {
    static const bool registered = (LibcRegisterShutdown_nid_postfix(Stop), true);
    static_cast<void>(registered);
    SetThreadDepth(GetThreadDepth() + 1);
    inside.fetch_add(1);
    if (stopping.load() || LibcShutdownToken_nid_postfix().stop_requested()) {
        SetThreadDepth(GetThreadDepth() - 1);
        Leave();
        throw ProcessShutdown{};
    }
}

AudioOutCall::~AudioOutCall() {
    SetThreadDepth(GetThreadDepth() - 1);
    Leave();
}
