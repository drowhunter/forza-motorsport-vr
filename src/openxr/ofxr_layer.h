#pragma once

#include <openxr/openxr.h>

#include <cstdint>
#include <string>

namespace fmvr::xr12 {

// OFXR-Bridge's process-local V1 control ABI (OFXR_ControlSettingsV1 /
// OFXR_ControlSnapshotV1 in its include/xrfg/provider_api.hpp; unchanged from
// 0.2.13 through 0.4.x). No provider inputs or motion vectors.
struct OfxrControl {
    std::uint32_t size = sizeof(OfxrControl);
    std::int32_t enabled = 0;
    std::int32_t backend = 0;
    std::int32_t preset = 2;
    std::int32_t scale = 2;
    std::int32_t backward = 0;
    std::int32_t motionVectors = 0;
};

struct OfxrSnapshot {
    std::uint32_t size = sizeof(OfxrSnapshot);
    std::uint32_t version = 1;
    OfxrControl desired;
    std::uint64_t revision = 0;
    std::uint32_t sessions = 0;
    std::uint32_t pending = 0;
    std::uint32_t bypass = 0;
    std::uint32_t ready = 0;
    std::uint32_t errors = 0;
    std::int32_t lastError = 0;
};

static_assert(sizeof(OfxrControl) == 28);
static_assert(sizeof(OfxrSnapshot) == 72);

class OfxrLayer {
public:
    // OFXR-Bridge 0.4.x refuses loader negotiation under any other layer name.
    static constexpr const char* Name = "XR_APILAYER_OFXRBridge";
    // 0.4.0 is build 1185, the first with AER frame generation.
    static constexpr std::uint32_t MinimumVersion = 1185;
    // Next to the mod DLL. Same game-neutral name as the CodiesVR mods use.
    static constexpr const wchar_t* Folder = L"CodiesVR_OFXR";
    enum class Status { Off, Unavailable, Loaded, Pairing, Failed };

    XrResult CreateInstance(const XrInstanceCreateInfo& info, XrInstance* instance);
    bool Enable(bool enabled);
    bool ReadSnapshot(OfxrSnapshot* snapshot);
    bool SetDiagnosticLogging(bool enabled);
    bool Loaded() const { return get_ != nullptr && status_ != Status::Failed; }
    bool ControlFailed() const { return request_ != nullptr && status_ == Status::Failed; }
    Status GetStatus() const { return status_; }
    const char* StatusText() const;

private:
    using Get = int (*)(OfxrSnapshot*) noexcept;
    using RequestFn = int (*)(const OfxrControl*) noexcept;
    Get get_ = nullptr;
    RequestFn request_ = nullptr;
    OfxrControl control_;
    Status status_ = Status::Off;
    bool enabled_ = false;
    bool Prepare(const std::wstring& folder);
    bool Request(bool enabled);
    bool Fail(const char* operation);
};

}  // namespace fmvr::xr12
