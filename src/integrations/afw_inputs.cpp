#include "integrations/afw_inputs.h"
#include "common/util/log.h"
#include <cmath>
#include <cstring>

namespace fmvr::afw {
namespace {
using Microsoft::WRL::ComPtr;
using guides::kHighResolutionMotion;
using guides::kInvertedDepth;
using guides::kNdcMotion;
using guides::kJitteredMotion;

bool Contains(ID3D12Resource* texture, UINT x, UINT y, UINT width, UINT height) {
    const auto desc = texture->GetDesc();
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
        desc.SampleDesc.Count == 1 && desc.DepthOrArraySize == 1 && desc.MipLevels == 1 &&
        !(desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) &&
        x <= desc.Width && width <= desc.Width - x &&
        y <= desc.Height && height <= desc.Height - y;
}

D3D12_RESOURCE_BARRIER Barrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                               D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    return barrier;
}

bool SameTexture(ID3D12Resource* texture, const D3D12_RESOURCE_DESC& desc) {
    if (!texture) return false;
    const auto old = texture->GetDesc();
    return old.Width == desc.Width && old.Height == desc.Height && old.Format == desc.Format &&
        old.Flags == desc.Flags && old.Layout == desc.Layout;
}
}

bool SupportedGame(unsigned steamAppId) { return steamAppId == 2440510; }

const char* ValidateGuides(const guides::Guides& g, InputLayout* layout) {
    if (!layout || g.size != sizeof(g) || !g.commandList || !g.depth || !g.motion || !g.color)
        return "incomplete DLSS guides";
    if (!g.context || !g.renderWidth || !g.renderHeight || !g.outputWidth || !g.outputHeight)
        return "invalid guide dimensions/context";
    if (g.commandList->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT)
        return "AFW requires a direct-queue upscaler command list";
    if (!(g.initFlags & kInvertedDepth)) return "AFW requires reversed depth";
    if (g.initFlags & (kNdcMotion | kJitteredMotion))
        return "NDC/jittered motion vectors are not supported yet";
    if (!std::isfinite(g.motionScaleX) || !std::isfinite(g.motionScaleY) ||
        g.motionScaleX == 0 || g.motionScaleY == 0)
        return "invalid motion-vector scale";
    if (!Contains(g.depth, g.depthX, g.depthY, g.renderWidth, g.renderHeight) ||
        !Contains(g.color, g.colorX, g.colorY, g.renderWidth, g.renderHeight))
        return "depth/colour guide rectangle is out of bounds or unsupported";
    const auto depth = g.depth->GetDesc().Format;
    if (depth != DXGI_FORMAT_R32G8X24_TYPELESS && depth != DXGI_FORMAT_R32_TYPELESS &&
        depth != DXGI_FORMAT_R32_FLOAT)
        return "unsupported AFW depth format";
    const bool highResolution = (g.initFlags & kHighResolutionMotion) != 0;
    layout->motionWidth = highResolution ? g.outputWidth : g.renderWidth;
    layout->motionHeight = highResolution ? g.outputHeight : g.renderHeight;
    if (!Contains(g.motion, g.motionX, g.motionY, layout->motionWidth, layout->motionHeight) ||
        g.motion->GetDesc().Format != DXGI_FORMAT_R16G16_FLOAT)
        return "unsupported AFW motion format or rectangle";
    layout->motionScaleX = g.motionScaleX * static_cast<float>(g.outputWidth) / layout->motionWidth;
    layout->motionScaleY = g.motionScaleY * static_cast<float>(g.outputHeight) / layout->motionHeight;
    if (!std::isfinite(layout->motionScaleX) || !std::isfinite(layout->motionScaleY))
        return "motion-vector scale overflow";
    return nullptr;
}

void Inputs::Report(const char* reason) {
    if (lastReason_ != reason) GVR_WARN("AFW inputs: %s", reason);
    lastReason_ = reason;
}

bool Inputs::Capture(const guides::Guides& guides, uint64_t serial, int eye) {
    std::lock_guard lock(mutex_);
    if (failed_) return false;
    if (pending_ >= 0) {
        Report("multiple upscaler evaluations in one frame; AFW skipped");
        slots_[pending_].frame.serial = 0;
        return false;
    }
    InputLayout layout;
    if (const char* reason = ValidateGuides(guides, &layout)) { Report(reason); return false; }
    if (!serial || eye < 0 || eye > 1) { Report("no matching rendered-eye frame"); return false; }
    ComPtr<ID3D12Device> device;
    HRESULT hr = guides.commandList->GetDevice(IID_PPV_ARGS(&device));
    if (FAILED(hr)) { Report("cannot identify producer device"); return false; }
    for (auto* texture : {guides.color, guides.depth, guides.motion}) {
        ComPtr<ID3D12Device> owner;
        if (FAILED(texture->GetDevice(IID_PPV_ARGS(&owner))) || owner.Get() != device.Get()) {
            Report("guide resources belong to a different device"); return false;
        }
    }
    if (device_ && device_.Get() != device.Get()) {
        Report("device changed; restart required"); failed_ = true; return false;
    }
    if (!fence_) {
        hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_));
        if (FAILED(hr)) { Report("cannot create capture fence"); failed_ = true; return false; }
        device_ = device;
    }
    auto& slot = slots_[eye];
    const UINT64 completed = fence_->GetCompletedValue();
    if (completed == UINT64_MAX) { Report("capture device removed"); failed_ = true; return false; }
    if (completed < slot.completedAfter) { Report("GPU capture slot still in flight"); return false; }
    auto depthDesc = guides.depth->GetDesc();
    auto motionDesc = guides.motion->GetDesc();
    motionDesc.Width = layout.motionWidth;
    motionDesc.Height = layout.motionHeight;
    motionDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    ComPtr<ID3D12Resource> depth = slot.frame.depth;
    ComPtr<ID3D12Resource> motion = slot.frame.motion;
    if (!SameTexture(depth.Get(), depthDesc)) {
        depth.Reset();
        hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &depthDesc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&depth));
    }
    if (SUCCEEDED(hr) && !SameTexture(motion.Get(), motionDesc)) {
        motion.Reset();
        hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &motionDesc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&motion));
    }
    if (FAILED(hr)) { Report("capture allocation failed"); return false; }
    auto* list = guides.commandList;
    // The states the producer reported for its inputs (Streamline: the
    // states the game tagged them with).
    const auto depthState = static_cast<D3D12_RESOURCE_STATES>(guides.depthState);
    const auto motionState = static_cast<D3D12_RESOURCE_STATES>(guides.motionState);
    D3D12_RESOURCE_BARRIER before[] = {
        Barrier(guides.depth, depthState, D3D12_RESOURCE_STATE_COPY_SOURCE),
        Barrier(guides.motion, motionState, D3D12_RESOURCE_STATE_COPY_SOURCE)};
    list->ResourceBarrier(2, before);
    list->CopyResource(depth.Get(), guides.depth);
    D3D12_TEXTURE_COPY_LOCATION from{}, to{};
    from.pResource = guides.motion;
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    to.pResource = motion.Get();
    to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    const D3D12_BOX box{guides.motionX, guides.motionY, 0,
        guides.motionX + layout.motionWidth, guides.motionY + layout.motionHeight, 1};
    list->CopyTextureRegion(&to, 0, 0, 0, &from, &box);
    D3D12_RESOURCE_BARRIER after[] = {
        Barrier(guides.depth, D3D12_RESOURCE_STATE_COPY_SOURCE, depthState),
        Barrier(guides.motion, D3D12_RESOURCE_STATE_COPY_SOURCE, motionState)};
    list->ResourceBarrier(2, after);
    slot.frame = {depth, motion, guides, layout, serial};
    // Never retain a borrowed command list/colour pointer in the snapshot.
    slot.frame.metadata.commandList = nullptr;
    slot.frame.metadata.color = slot.frame.metadata.depth = slot.frame.metadata.motion = nullptr;
    slot.sourceDepth = guides.depth;
    slot.sourceMotion = guides.motion;
    pending_ = eye;
    pendingList_ = guides.commandList;
    producerQueue_.Reset();
    lastReason_ = nullptr;
    return true;
}

void Inputs::Submitted(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists) {
    std::lock_guard lock(mutex_);
    if (pending_ < 0 || failed_) return;
    for (UINT i = 0; i < count; ++i) {
        if (lists[i] != pendingList_.Get()) continue;
        if (producerQueue_ && producerQueue_.Get() != queue) {
            Report("one capture submitted on different queues; restart required");
            failed_ = true;
            return;
        }
        producerQueue_ = queue;
    }
}

bool Inputs::Get(uint64_t serial, ID3D12CommandQueue* consumerQueue, Frame* frame) {
    std::lock_guard lock(mutex_);
    if (!serial || !frame || failed_ || pending_ < 0 || slots_[pending_].frame.serial != serial)
        return false;
    if (!producerQueue_ || producerQueue_.Get() != consumerQueue) {
        Report("capture was not submitted on the headset queue; AFW skipped");
        return false;
    }
    *frame = slots_[pending_].frame;
    return true;
}

bool Inputs::Seal() {
    std::lock_guard lock(mutex_);
    if (pending_ < 0) return !failed_;
    if (failed_ || !producerQueue_) {
        Report("producer submission not observed; retaining inputs until restart");
        failed_ = true;
        return false;
    }
    ComPtr<IUnknown> identity;
    ComPtr<ID3D12Device> owner;
    auto* queue = producerQueue_.Get();
    if (FAILED(queue->QueryInterface(IID_PPV_ARGS(&identity))) ||
        FAILED(queue->GetDevice(IID_PPV_ARGS(&owner))) || owner.Get() != device_.Get() ||
        (queueIdentity_ && queueIdentity_.Get() != identity.Get()) ||
        FAILED(queue->Signal(fence_.Get(), ++fenceValue_))) {
        Report("cannot retire AFW inputs on the producer queue; restart required");
        failed_ = true;
        return false;
    }
    queueIdentity_ = identity;
    slots_[pending_].completedAfter = fenceValue_;
    pending_ = -1;
    pendingList_.Reset();
    producerQueue_.Reset();
    return true;
}

void Inputs::Clear() {
    std::lock_guard lock(mutex_);
    // Resource teardown is safe only after the final queue fence completed.
    if (pending_ >= 0 || (fence_ && fence_->GetCompletedValue() < fenceValue_)) {
        Report("input teardown attempted before GPU retirement");
        return;
    }
    slots_ = {};
}
}  // namespace fmvr::afw
