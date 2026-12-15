#pragma once

#include "integrations/upscaler_guides.h"
#include <wrl/client.h>
#include <array>
#include <mutex>

namespace fmvr::afw {

struct InputLayout {
    UINT motionWidth = 0;
    UINT motionHeight = 0;
    float motionScaleX = 0;
    float motionScaleY = 0;
};

const char* ValidateGuides(const guides::Guides& guides, InputLayout* layout);
bool SupportedGame(unsigned steamAppId);

// Capture uses the producer's command list without changing its pipeline state.
// Seal must run on that list's queue after submission and after all consumers.
class Inputs {
public:
    struct Frame {
        Microsoft::WRL::ComPtr<ID3D12Resource> depth;
        Microsoft::WRL::ComPtr<ID3D12Resource> motion;
        guides::Guides metadata;
        InputLayout layout;
        uint64_t serial = 0;
    };

    bool Capture(const guides::Guides& guides, uint64_t serial, int eye);
    void Submitted(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists);
    bool Get(uint64_t serial, ID3D12CommandQueue* consumerQueue, Frame* frame);
    bool Seal();
    void Clear();

private:
    struct Slot {
        Frame frame;
        Microsoft::WRL::ComPtr<ID3D12Resource> sourceDepth;
        Microsoft::WRL::ComPtr<ID3D12Resource> sourceMotion;
        UINT64 completedAfter = 0;
    };
    void Report(const char* reason);
    std::mutex mutex_;
    std::array<Slot, 2> slots_;
    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
    Microsoft::WRL::ComPtr<IUnknown> queueIdentity_;
    Microsoft::WRL::ComPtr<ID3D12CommandList> pendingList_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> producerQueue_;
    UINT64 fenceValue_ = 0;
    int pending_ = -1;
    bool failed_ = false;
    const char* lastReason_ = nullptr;
};

}  // namespace fmvr::afw
