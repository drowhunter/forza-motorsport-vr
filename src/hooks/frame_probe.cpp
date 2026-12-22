#include "hooks/frame_probe.h"

#include <windows.h>
#include <d3d12.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "common/util/log.h"
#include "integrations/upscaler_guides.h"

namespace fmvr::frameprobe {
namespace {

DWORD g_mainThread = 0;

double NowMs() {
    LARGE_INTEGER frequency, now;
    ::QueryPerformanceFrequency(&frequency);
    ::QueryPerformanceCounter(&now);
    return now.QuadPart * 1000.0 / frequency.QuadPart;
}

// --- GPU delay -------------------------------------------------------------

constexpr UINT64 kRing = 64;
ID3D12Fence* g_fence = nullptr;  // never released: lives as long as the game
std::atomic<UINT64> g_marked{0};
std::atomic<double> g_markTimes[kRing];
HANDLE g_markEvent = nullptr;

struct GpuDelay {
    double total = 0, worst = 0;
    unsigned frames = 0;
};
std::mutex g_gpuMutex;
GpuDelay g_gpu;

DWORD WINAPI GpuThread(void*) {
    const HANDLE done = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT64 next = 1;
    for (;;) {
        while (next > g_marked.load(std::memory_order_acquire)) {
            ::WaitForSingleObject(g_markEvent, 1000);
        }
        if (FAILED(g_fence->SetEventOnCompletion(next, done))) return 0;
        while (::WaitForSingleObject(done, 1000) == WAIT_TIMEOUT) {
            if (g_fence->GetCompletedValue() >= next) break;
        }
        if (g_fence->GetCompletedValue() == UINT64_MAX) return 0;  // device lost
        const double delay = NowMs() - g_markTimes[next % kRing].load();
        if (g_marked.load() - next < kRing) {
            std::lock_guard<std::mutex> lock(g_gpuMutex);
            g_gpu.total += delay;
            g_gpu.worst = (std::max)(g_gpu.worst, delay);
            ++g_gpu.frames;
        }
        ++next;
    }
}

// --- Stack samples ---------------------------------------------------------

constexpr int kFrames = 40;

int Unwind(CONTEXT* context, DWORD64* out) {
    int count = 0;
    __try {
        while (count < kFrames && context->Rip != 0) {
            out[count++] = context->Rip;
            DWORD64 base = 0;
            PRUNTIME_FUNCTION function = ::RtlLookupFunctionEntry(context->Rip, &base, nullptr);
            if (function == nullptr) {
                context->Rip = *reinterpret_cast<DWORD64*>(context->Rsp);
                context->Rsp += 8;
            } else {
                void* data = nullptr;
                DWORD64 establisher = 0;
                ::RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, context->Rip, function, context,
                                   &data, &establisher, nullptr);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return count;
}

// The thread is stopped only while its stack is walked: nothing here may
// allocate, log or take a lock until it runs again.
int Sample(HANDLE thread, DWORD64* out) {
    if (::SuspendThread(thread) == static_cast<DWORD>(-1)) return 0;
    CONTEXT context{};
    context.ContextFlags = CONTEXT_FULL;
    const int count = ::GetThreadContext(thread, &context) ? Unwind(&context, out) : 0;
    ::ResumeThread(thread);
    return count;
}

std::string Describe(const DWORD64* frames, int count) {
    // The innermost two frames, then the first few inside the game's exe.
    const HMODULE exe = ::GetModuleHandleW(nullptr);
    std::string text;
    int inGame = 0;
    for (int i = 0; i < count && inGame < 5; ++i) {
        HMODULE module = nullptr;
        char path[MAX_PATH] = "?";
        if (::GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                     GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 reinterpret_cast<LPCSTR>(frames[i]), &module)) {
            ::GetModuleFileNameA(module, path, MAX_PATH);
        }
        const bool game = module == exe;
        if (!game && i > 1 && inGame > 0) continue;
        if (game) ++inGame;
        const char* name = path;
        for (const char* c = path; *c; ++c) {
            if (*c == '\\') name = c + 1;
        }
        // The game's own functions by address; others by module only, except
        // the innermost, so that near-identical stacks count as one.
        char item[MAX_PATH + 24];
        if (game) {
            std::snprintf(item, sizeof(item), "game+0x%llX",
                          frames[i] - reinterpret_cast<DWORD64>(module));
        } else if (i == 0) {
            std::snprintf(item, sizeof(item), "%s+0x%llX", name,
                          frames[i] - reinterpret_cast<DWORD64>(module));
        } else {
            std::snprintf(item, sizeof(item), "%s", name);
        }
        if (!text.empty()) text += " < ";
        text += item;
    }
    return text;
}

struct Target {
    const char* name;
    DWORD id;
    HANDLE handle = nullptr;
    std::map<std::string, int> stacks;
    int samples = 0;
};

std::atomic<bool> g_sampling{false};
std::atomic<DWORD> g_presentThread{0};

DWORD WINAPI SampleThread(void*) {
    Target targets[] = {{"present thread", g_presentThread.load()},
                        {"frame thread", guides::ReflexThread()},
                        {"main thread", g_mainThread}};
    for (size_t i = 0; i < std::size(targets); ++i) {
        for (size_t k = 0; k < i; ++k) {
            if (targets[k].id == targets[i].id) targets[i].id = 0;
        }
        if (targets[i].id == 0) continue;
        targets[i].handle = ::OpenThread(
            THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
            targets[i].id);
    }
    GVR_INFO("samples: the game is held below the headset's rate; looking for 3 seconds");
    const double end = NowMs() + 3000;
    while (NowMs() < end) {
        for (Target& target : targets) {
            if (target.handle == nullptr) continue;
            DWORD64 frames[kFrames] = {};
            const int count = Sample(target.handle, frames);
            if (count == 0) continue;
            ++target.samples;
            ++target.stacks[Describe(frames, count)];
        }
        ::Sleep(13);  // not a divisor of the common frame times
    }
    for (Target& target : targets) {
        if (target.handle == nullptr) continue;
        ::CloseHandle(target.handle);
        std::vector<std::pair<int, std::string>> order;
        for (const auto& [stack, count] : target.stacks) order.emplace_back(count, stack);
        std::sort(order.rbegin(), order.rend());
        GVR_INFO("samples: %s %lu, %d samples", target.name, target.id, target.samples);
        for (size_t i = 0; i < order.size() && i < 6; ++i) {
            GVR_INFO("samples:   %3d%% %s", order[i].first * 100 / target.samples,
                     order[i].second.c_str());
        }
    }
    g_sampling.store(false);
    return 0;
}

}  // namespace

void Install() {
    // The loader runs DllMain on the process's first thread.
    g_mainThread = ::GetCurrentThreadId();
}

void MarkFrame(ID3D12CommandQueue* queue) {
    if (queue == nullptr) return;
    static bool failed = false;
    if (failed) return;
    if (g_fence == nullptr) {
        ID3D12Device* device = nullptr;
        failed = FAILED(queue->GetDevice(IID_PPV_ARGS(&device)));
        if (failed) return;
        failed = FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence)));
        device->Release();
        if (failed) return;
        g_markEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
        const HANDLE thread = ::CreateThread(nullptr, 0, &GpuThread, nullptr, 0, nullptr);
        if (thread != nullptr) ::CloseHandle(thread);
    }
    const UINT64 value = g_marked.load() + 1;
    g_markTimes[value % kRing].store(NowMs());
    if (FAILED(queue->Signal(g_fence, value))) {
        failed = true;
        return;
    }
    g_marked.store(value, std::memory_order_release);
    ::SetEvent(g_markEvent);
}

void OnTimingLine(double fps, double runtimePeriodMs) {
    GpuDelay gpu;
    {
        std::lock_guard<std::mutex> lock(g_gpuMutex);
        std::swap(gpu, g_gpu);
    }
    if (gpu.frames > 0) {
        GVR_INFO("gpu: finished each frame %.1f ms after its Present on average, worst %.1f ms",
                 gpu.total / gpu.frames, gpu.worst);
    }
    static int slowLines = 0;
    static int rounds = 0;
    // Under 20 fps the game is loading, not held.
    const bool slow =
        runtimePeriodMs > 0 && fps >= 20.0 && fps < 0.75 * 1000.0 / runtimePeriodMs;
    slowLines = slow ? slowLines + 1 : 0;
    if (slowLines < 3 || rounds >= 2 || g_sampling.exchange(true)) return;
    ++rounds;
    // The second round no sooner than half a minute later, to catch the race
    // as well as the menus.
    slowLines = -6;
    g_presentThread.store(::GetCurrentThreadId());
    const HANDLE thread = ::CreateThread(nullptr, 0, &SampleThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        ::CloseHandle(thread);
    } else {
        g_sampling.store(false);
    }
}

}  // namespace fmvr::frameprobe
