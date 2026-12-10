// xrsim: a minimal headset-less OpenXR runtime (D3D11/D3D12) for testing the
// mods' real OpenXR path without a headset. Select it for one process with
// XR_RUNTIME_JSON=<path>\xrsim.json. It reports a headset shaped like the
// user's (Virtual Desktop, 3072 x 3264 per eye, 120 Hz), paces xrWaitFrame,
// and on request writes what was submitted, in the working directory:
//   - trigger: F11 in the game, or a file named xrsim_dump;
//   - xrsim_layers.txt, xrsim_layer<N>[_<view>].bmp (quarter size; alpha
//     over a magenta checker) and xrsim_left.bmp / xrsim_right.bmp, a rough
//     composite of what each eye sees with the head at the origin.
// Environment: XRSIM_EYE=WxH, XRSIM_HZ=n.
#define XR_USE_GRAPHICS_API_D3D11
#define XR_USE_GRAPHICS_API_D3D12
#define XR_USE_PLATFORM_WIN32
#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <dxgi.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

std::mutex g_lock;
FILE* g_log = nullptr;

void Log(const char* format, ...) {
    if (g_log == nullptr) {
        g_log = std::fopen("xrsim.log", "w");
        if (g_log == nullptr) return;
    }
    va_list args;
    va_start(args, format);
    std::vfprintf(g_log, format, args);
    va_end(args);
    std::fputc('\n', g_log);
    std::fflush(g_log);
}

int g_eyeWidth = 3072;
int g_eyeHeight = 3264;
double g_hz = 120.0;
// Virtual Desktop's left eye (tan): up, down, left, right.
const float kUp = 0.966f, kDown = 1.428f, kLeft = 1.376f, kRight = 0.839f;
const float kHalfIpd = 0.0346f;

struct Swapchain {
    std::vector<ID3D11Texture2D*> images;
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> images12;
    uint32_t next = 0;
    int32_t lastReleased = -1;
    std::deque<uint32_t> acquired;
};

struct Space {
    XrReferenceSpaceType type;
    XrPosef pose;
};

ID3D11Device* g_device = nullptr;
ID3D12Device* g_device12 = nullptr;
ID3D12CommandQueue* g_queue12 = nullptr;
Microsoft::WRL::ComPtr<ID3D12CommandAllocator> g_allocator12;
Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> g_list12;
Microsoft::WRL::ComPtr<ID3D12Fence> g_fence12;
uint64_t g_fenceValue12 = 0;
HANDLE g_fenceEvent12 = nullptr;

bool WaitGpu12() {
    if (!g_fence12 || !g_queue12) return false;
    const HRESULT signal = g_queue12->Signal(g_fence12.Get(), ++g_fenceValue12);
    if (FAILED(signal)) {
        Log("D3D12 queue signal failed 0x%08lx", signal);
        return false;
    }
    if (g_fence12->GetCompletedValue() >= g_fenceValue12) return true;
    const HRESULT event = g_fence12->SetEventOnCompletion(g_fenceValue12, g_fenceEvent12);
    if (FAILED(event) || WaitForSingleObject(g_fenceEvent12, 5000) != WAIT_OBJECT_0) {
        Log("D3D12 GPU wait failed 0x%08lx", event);
        return false;
    }
    return true;
}
XrSessionState g_state = XR_SESSION_STATE_UNKNOWN;
std::deque<XrSessionState> g_events;
LARGE_INTEGER g_frequency{};
int64_t g_nextFrame = 0;  // ns
uint64_t g_frames = 0;
bool g_dumpKeyDown = false;

int64_t NowNs() {
    LARGE_INTEGER counter;
    ::QueryPerformanceCounter(&counter);
    return static_cast<int64_t>(static_cast<double>(counter.QuadPart) * 1e9 /
                                static_cast<double>(g_frequency.QuadPart));
}

XrFovf EyeFov(int eye) {
    XrFovf fov{};
    fov.angleUp = std::atan(kUp);
    fov.angleDown = -std::atan(kDown);
    fov.angleLeft = -std::atan(eye == 0 ? kLeft : kRight);
    fov.angleRight = std::atan(eye == 0 ? kRight : kLeft);
    return fov;
}

XrPosef Identity() {
    XrPosef pose{};
    pose.orientation.w = 1.0f;
    return pose;
}

XrQuaternionf Mul(const XrQuaternionf& a, const XrQuaternionf& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
XrQuaternionf Axis(float x, float y, float z, float degrees) {
    const float h = degrees * 0.00872664626f;
    const float s = std::sin(h);
    return {x * s, y * s, z * s, std::cos(h)};
}

struct V3 { float x, y, z; };
V3 Rot(const XrQuaternionf& q, V3 v) {
    const V3 u{q.x, q.y, q.z};
    const float s = q.w;
    const float dot = u.x * v.x + u.y * v.y + u.z * v.z;
    const V3 cross{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
    const float uu = u.x * u.x + u.y * u.y + u.z * u.z;
    return {2 * dot * u.x + (s * s - uu) * v.x + 2 * s * cross.x,
            2 * dot * u.y + (s * s - uu) * v.y + 2 * s * cross.y,
            2 * dot * u.z + (s * s - uu) * v.z + 2 * s * cross.z};
}
XrQuaternionf Conj(const XrQuaternionf& q) { return {-q.x, -q.y, -q.z, q.w}; }
V3 ToLocal(const XrPosef& pose, V3 p) {
    return Rot(Conj(pose.orientation),
               {p.x - pose.position.x, p.y - pose.position.y, p.z - pose.position.z});
}
V3 FromLocal(const XrPosef& pose, V3 p) {
    const V3 r = Rot(pose.orientation, p);
    return {r.x + pose.position.x, r.y + pose.position.y, r.z + pose.position.z};
}

// Scripted head motion, for checking that a mod's picture stays fixed in the
// world while the head turns. The file xrsim_head.txt (working directory,
// re-read every quarter second) holds degrees:
//   yaw pitch roll [yawAmp pitchAmp rollAmp hz [neck]]
// The head turns about a neck pivot `neck` metres below and behind the point
// between the eyes (0: about that point itself); each angle is
// base + amp * sin(2 pi hz t) at the time asked for. Positive yaw turns left,
// positive pitch looks up, positive roll tilts left (OpenXR axes).
struct HeadMotion {
    float base[3] = {0, 0, 0};
    float amp[3] = {0, 0, 0};
    float hz = 0;
    float neck = 0;
};
HeadMotion g_motion;
ULONGLONG g_motionRead = 0;

void RefreshMotion() {
    const ULONGLONG now = ::GetTickCount64();
    if (now - g_motionRead < 250) return;
    g_motionRead = now;
    HeadMotion motion;
    if (FILE* file = std::fopen("xrsim_head.txt", "r")) {
        std::fscanf(file, "%f %f %f %f %f %f %f %f", &motion.base[0], &motion.base[1], &motion.base[2],
                    &motion.amp[0], &motion.amp[1], &motion.amp[2], &motion.hz, &motion.neck);
        std::fclose(file);
    }
    if (std::memcmp(&motion, &g_motion, sizeof(motion)) != 0) {
        Log("head motion: yaw %.1f pitch %.1f roll %.1f, amp %.1f %.1f %.1f at %.2f Hz, neck %.2f",
            motion.base[0], motion.base[1], motion.base[2], motion.amp[0], motion.amp[1], motion.amp[2],
            motion.hz, motion.neck);
    }
    g_motion = motion;
}

XrPosef HeadAt(XrTime time) {
    float a[3];
    const double phase = 2.0 * 3.14159265358979 * g_motion.hz * static_cast<double>(time) * 1e-9;
    for (int i = 0; i < 3; ++i) {
        a[i] = g_motion.base[i] + g_motion.amp[i] * static_cast<float>(std::sin(phase));
    }
    XrPosef pose = Identity();
    pose.orientation = Mul(Mul(Axis(0, 1, 0, a[0]), Axis(1, 0, 0, a[1])), Axis(0, 0, 1, a[2]));
    const float n = g_motion.neck;
    const V3 eyes = Rot(pose.orientation, {0, n, -n});
    pose.position = {eyes.x, eyes.y - n, eyes.z + n};
    return pose;
}

XrPosef Inverse(const XrPosef& pose) {
    XrPosef out;
    out.orientation = Conj(pose.orientation);
    const V3 p = Rot(out.orientation, {-pose.position.x, -pose.position.y, -pose.position.z});
    out.position = {p.x, p.y, p.z};
    return out;
}

struct Image {
    int w = 0, h = 0;
    std::vector<float> rgba;
};

void DecodePixels(const uint8_t* pixels, size_t pitch, uint32_t width, uint32_t height,
                  bool bgra, int scale, Image* out) {
    out->w = static_cast<int>(width) / scale;
    out->h = static_cast<int>(height) / scale;
    out->rgba.resize(static_cast<size_t>(out->w) * out->h * 4);
    for (int y = 0; y < out->h; ++y) {
        const uint8_t* row = pixels + static_cast<size_t>(y) * scale * pitch;
        for (int x = 0; x < out->w; ++x) {
            const uint8_t* p = row + static_cast<size_t>(x) * scale * 4;
            float* o = &out->rgba[(static_cast<size_t>(y) * out->w + x) * 4];
            o[0] = (bgra ? p[2] : p[0]) / 255.0f;
            o[1] = p[1] / 255.0f;
            o[2] = (bgra ? p[0] : p[2]) / 255.0f;
            o[3] = p[3] / 255.0f;
        }
    }
}

bool ReadTexture12(ID3D12Resource* texture, int scale, Image* out) {
    using Microsoft::WRL::ComPtr;
    if (!WaitGpu12()) return false;
    const auto desc = texture->GetDesc();
    const bool bgra = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                      desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    if (!bgra && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
        desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
        Log("D3D12 dump: unsupported format %d", desc.Format);
        return false;
    }
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 bytes = 0;
    g_device12->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = bytes;
    buffer.Height = 1;
    buffer.DepthOrArraySize = buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> readback;
    HRESULT hr = g_device12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback));
    if (FAILED(hr)) { Log("D3D12 readback creation failed 0x%08lx", hr); return false; }
    hr = g_allocator12->Reset();
    if (SUCCEEDED(hr)) hr = g_list12->Reset(g_allocator12.Get(), nullptr);
    if (FAILED(hr)) { Log("D3D12 readback reset failed 0x%08lx", hr); return false; }
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = texture;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    g_list12->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION source{};
    source.pResource = texture;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION target{};
    target.pResource = readback.Get();
    target.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    target.PlacedFootprint = footprint;
    g_list12->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    g_list12->ResourceBarrier(1, &barrier);
    hr = g_list12->Close();
    if (FAILED(hr)) { Log("D3D12 readback close failed 0x%08lx", hr); return false; }
    ID3D12CommandList* lists[] = {g_list12.Get()};
    g_queue12->ExecuteCommandLists(1, lists);
    if (!WaitGpu12()) {
        // Device may still reference the resource after a timeout.
        readback.Detach();
        return false;
    }
    void* pixels = nullptr;
    hr = readback->Map(0, nullptr, &pixels);
    if (FAILED(hr)) { Log("D3D12 readback map failed 0x%08lx", hr); return false; }
    DecodePixels(static_cast<const uint8_t*>(pixels) + footprint.Offset,
                 footprint.Footprint.RowPitch, static_cast<uint32_t>(desc.Width), desc.Height,
                 bgra, scale, out);
    readback->Unmap(0, nullptr);
    return true;
}

bool ReadTexture(ID3D11Texture2D* texture, int scale, Image* out) {
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    D3D11_TEXTURE2D_DESC staging = desc;
    staging.Usage = D3D11_USAGE_STAGING;
    staging.BindFlags = 0;
    staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging.MiscFlags = 0;
    staging.MipLevels = 1;
    staging.ArraySize = 1;
    switch (desc.Format) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            staging.Format = DXGI_FORMAT_R8G8B8A8_UNORM; break;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            staging.Format = DXGI_FORMAT_B8G8R8A8_UNORM; break;
        default: break;
    }
    const bool bgra = staging.Format == DXGI_FORMAT_B8G8R8A8_UNORM;
    if (staging.Format != DXGI_FORMAT_R8G8B8A8_UNORM && !bgra) {
        Log("dump: unsupported format %d", desc.Format);
        return false;
    }
    ID3D11Texture2D* copy = nullptr;
    if (FAILED(g_device->CreateTexture2D(&staging, nullptr, &copy))) return false;
    ID3D11DeviceContext* context = nullptr;
    g_device->GetImmediateContext(&context);
    context->CopySubresourceRegion(copy, 0, 0, 0, 0, texture, 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const bool ok = SUCCEEDED(context->Map(copy, 0, D3D11_MAP_READ, 0, &mapped));
    if (ok) {
        DecodePixels(static_cast<const uint8_t*>(mapped.pData), mapped.RowPitch,
                     desc.Width, desc.Height, bgra, scale, out);
        context->Unmap(copy, 0);
    }
    context->Release();
    copy->Release();
    return ok;
}

void WriteBmp(const char* name, const Image& image, bool showAlpha) {
    if (image.w == 0) return;
    FILE* file = std::fopen(name, "wb");
    if (file == nullptr) return;
    const int rowBytes = (image.w * 3 + 3) & ~3;
    const uint32_t size = 54 + rowBytes * image.h;
    uint8_t header[54] = {'B', 'M'};
    std::memcpy(header + 2, &size, 4);
    const uint32_t offset = 54, info = 40;
    std::memcpy(header + 10, &offset, 4);
    std::memcpy(header + 14, &info, 4);
    std::memcpy(header + 18, &image.w, 4);
    std::memcpy(header + 22, &image.h, 4);
    header[26] = 1;
    header[28] = 24;
    std::fwrite(header, 1, 54, file);
    std::vector<uint8_t> row(rowBytes);
    for (int y = image.h - 1; y >= 0; --y) {
        for (int x = 0; x < image.w; ++x) {
            const float* p = &image.rgba[(static_cast<size_t>(y) * image.w + x) * 4];
            float bg[3] = {0, 0, 0};
            if (showAlpha) {
                const bool check = ((x / 16) + (y / 16)) % 2 == 0;
                bg[0] = check ? 0.5f : 0.3f; bg[2] = bg[0];
            }
            const float a = showAlpha ? p[3] : 1.0f;
            for (int c = 0; c < 3; ++c) {
                // Premultiplied-looking display: colour + background * (1 - a).
                const float v = (showAlpha ? p[c] : p[c]) + bg[c] * (1 - a);
                row[x * 3 + (2 - c)] = static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
            }
        }
        std::fwrite(row.data(), 1, rowBytes, file);
    }
    std::fclose(file);
}

struct DumpLayer {
    std::string kind;
    XrSpace space = XR_NULL_HANDLE;
    XrPosef pose{};
    XrExtent2Df size{};
    float radius = 0, centralAngle = 0, aspect = 1;
    XrCompositionLayerFlags flags = 0;
    Image image[2];
    XrPosef viewPose[2]{};
    XrFovf viewFov[2]{};
    XrRect2Di viewRect[2]{};
};

void Composite(int eye, const std::vector<DumpLayer>& layers, const char* name, XrTime time) {
    const int w = g_eyeWidth / 4, h = g_eyeHeight / 4;
    Image out;
    out.w = w;
    out.h = h;
    out.rgba.assign(static_cast<size_t>(w) * h * 4, 0.0f);
    const XrFovf fov = EyeFov(eye);
    const float eyeX = eye == 0 ? -kHalfIpd : kHalfIpd;
    const XrPosef head = HeadAt(time);
    const float tl = std::tan(fov.angleLeft), tr = std::tan(fov.angleRight);
    const float tu = std::tan(fov.angleUp), td = std::tan(fov.angleDown);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const V3 dir{tl + (tr - tl) * (x + 0.5f) / w, tu - (tu - td) * (y + 0.5f) / h, -1.0f};
            float* o = &out.rgba[(static_cast<size_t>(y) * w + x) * 4];
            for (const DumpLayer& layer : layers) {
                const auto* space = reinterpret_cast<const Space*>(layer.space);
                const bool viewSpace = space == nullptr || space->type == XR_REFERENCE_SPACE_TYPE_VIEW;
                const XrPosef worldFromSpace = viewSpace ? head : Identity();
                const XrPosef reference = space ? space->pose : Identity();
                const V3 origin = ToLocal(reference,
                    ToLocal(worldFromSpace, FromLocal(head, {eyeX, 0, 0})));
                const V3 direction = Rot(Conj(reference.orientation),
                    Rot(Conj(worldFromSpace.orientation), Rot(head.orientation, dir)));
                float src[4] = {0, 0, 0, 0};
                if (layer.kind == "projection") {
                    const Image& img = layer.image[eye];
                    if (img.w == 0) continue;
                    const XrFovf& vf = layer.viewFov[eye];
                    const float l = std::tan(vf.angleLeft), r = std::tan(vf.angleRight);
                    const float u = std::tan(vf.angleUp), d = std::tan(vf.angleDown);
                    const V3 vd = Rot(Conj(layer.viewPose[eye].orientation), direction);
                    if (vd.z >= 0) continue;
                    const float px = (-vd.x / vd.z - l) / (r - l);
                    const float py = (u - (-vd.y / vd.z)) / (u - d);
                    if (px < 0 || px >= 1 || py < 0 || py >= 1) continue;
                    const XrRect2Di& rect = layer.viewRect[eye];
                    int sx = static_cast<int>(px * img.w), sy = static_cast<int>(py * img.h);
                    if (rect.extent.width > 0 && rect.extent.height > 0) {
                        sx = static_cast<int>((rect.offset.x + px * rect.extent.width) / 4);
                        sy = static_cast<int>((rect.offset.y + py * rect.extent.height) / 4);
                    }
                    sx = std::clamp(sx, 0, img.w - 1);
                    sy = std::clamp(sy, 0, img.h - 1);
                    const float* p = &img.rgba[(static_cast<size_t>(sy) * img.w + sx) * 4];
                    std::memcpy(src, p, sizeof(src));
                } else {
                    const Image& img = layer.image[0];
                    if (img.w == 0) continue;
                    const V3 ro = ToLocal(layer.pose, origin);
                    const V3 rd = Rot(Conj(layer.pose.orientation), direction);
                    float u = 0, v = 0;
                    if (layer.kind == "quad") {
                        if (std::fabs(rd.z) < 1e-6f) continue;
                        const float t = -ro.z / rd.z;
                        if (t <= 0) continue;
                        u = (ro.x + rd.x * t) / layer.size.width + 0.5f;
                        v = 0.5f - (ro.y + rd.y * t) / layer.size.height;
                    } else {
                        const float a = rd.x * rd.x + rd.z * rd.z;
                        const float b = 2 * (ro.x * rd.x + ro.z * rd.z);
                        const float c = ro.x * ro.x + ro.z * ro.z - layer.radius * layer.radius;
                        const float disc = b * b - 4 * a * c;
                        if (disc < 0 || a < 1e-9f) continue;
                        const float t = (-b + std::sqrt(disc)) / (2 * a);
                        if (t <= 0) continue;
                        const V3 p{ro.x + rd.x * t, ro.y + rd.y * t, ro.z + rd.z * t};
                        u = std::atan2(p.x, -p.z) / layer.centralAngle + 0.5f;
                        const float height = layer.radius * layer.centralAngle / layer.aspect;
                        v = 0.5f - p.y / height;
                    }
                    if (u < 0 || u >= 1 || v < 0 || v >= 1) continue;
                    const float* p = &img.rgba[(static_cast<size_t>(v * img.h) * img.w +
                                                static_cast<size_t>(u * img.w)) * 4];
                    std::memcpy(src, p, sizeof(src));
                }
                if (!(layer.flags & XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT)) src[3] = 1.0f;
                const bool premultiplied = !(layer.flags & XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT);
                for (int c = 0; c < 3; ++c) {
                    const float s = premultiplied ? src[c] : src[c] * src[3];
                    o[c] = s + o[c] * (1 - src[3]);
                }
                o[3] = 1.0f;
            }
        }
    }
    WriteBmp(name, out, false);
}

#define FN(name) XrResult XRAPI_CALL name

FN(EnumerateInstanceExtensionProperties)(const char*, uint32_t capacity, uint32_t* count,
                                         XrExtensionProperties* props) {
    const char* names[] = {XR_KHR_D3D11_ENABLE_EXTENSION_NAME, XR_KHR_D3D12_ENABLE_EXTENSION_NAME,
                           XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME};
    *count = 3;
    if (capacity == 0) return XR_SUCCESS;
    if (capacity < 3) return XR_ERROR_SIZE_INSUFFICIENT;
    for (int i = 0; i < 3; ++i) {
        std::strcpy(props[i].extensionName, names[i]);
        props[i].extensionVersion = 1;
    }
    return XR_SUCCESS;
}
FN(EnumerateApiLayerProperties)(uint32_t, uint32_t* count, XrApiLayerProperties*) {
    *count = 0;
    return XR_SUCCESS;
}
FN(CreateInstance)(const XrInstanceCreateInfo* info, XrInstance* instance) {
    Log("xrCreateInstance: %s", info->applicationInfo.applicationName);
    ::QueryPerformanceFrequency(&g_frequency);
    if (const char* eye = std::getenv("XRSIM_EYE")) std::sscanf(eye, "%dx%d", &g_eyeWidth, &g_eyeHeight);
    if (const char* hz = std::getenv("XRSIM_HZ")) g_hz = std::atof(hz);
    *instance = reinterpret_cast<XrInstance>(static_cast<uintptr_t>(0x1001));
    return XR_SUCCESS;
}
FN(DestroyInstance)(XrInstance) { Log("xrDestroyInstance"); return XR_SUCCESS; }
FN(GetInstanceProperties)(XrInstance, XrInstanceProperties* props) {
    props->runtimeVersion = XR_MAKE_VERSION(0, 1, 0);
    std::strcpy(props->runtimeName, "GridVR xrsim");
    return XR_SUCCESS;
}
FN(GetSystem)(XrInstance, const XrSystemGetInfo* info, XrSystemId* id) {
    if (info->formFactor != XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY) return XR_ERROR_FORM_FACTOR_UNSUPPORTED;
    *id = 1;
    return XR_SUCCESS;
}
FN(GetSystemProperties)(XrInstance, XrSystemId, XrSystemProperties* props) {
    props->systemId = 1;
    // XRSIM_SYSTEM_NAME imitates a headset that API layers single out.
    const char* systemName = std::getenv("XRSIM_SYSTEM_NAME");
    std::snprintf(props->systemName, sizeof(props->systemName), "%s",
                  systemName != nullptr ? systemName : "xrsim");
    props->graphicsProperties.maxLayerCount = 16;
    props->graphicsProperties.maxSwapchainImageWidth = 16384;
    props->graphicsProperties.maxSwapchainImageHeight = 16384;
    props->trackingProperties.orientationTracking = XR_TRUE;
    props->trackingProperties.positionTracking = XR_TRUE;
    return XR_SUCCESS;
}
FN(EnumerateViewConfigurations)(XrInstance, XrSystemId, uint32_t capacity, uint32_t* count,
                                XrViewConfigurationType* types) {
    *count = 1;
    if (capacity >= 1) types[0] = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    return XR_SUCCESS;
}
FN(EnumerateViewConfigurationViews)(XrInstance, XrSystemId, XrViewConfigurationType, uint32_t capacity,
                                    uint32_t* count, XrViewConfigurationView* views) {
    *count = 2;
    for (uint32_t i = 0; i < 2 && i < capacity; ++i) {
        views[i].recommendedImageRectWidth = g_eyeWidth;
        views[i].recommendedImageRectHeight = g_eyeHeight;
        views[i].maxImageRectWidth = 16384;
        views[i].maxImageRectHeight = 16384;
        views[i].recommendedSwapchainSampleCount = 1;
        views[i].maxSwapchainSampleCount = 1;
    }
    return XR_SUCCESS;
}
FN(EnumerateEnvironmentBlendModes)(XrInstance, XrSystemId, XrViewConfigurationType, uint32_t capacity,
                                   uint32_t* count, XrEnvironmentBlendMode* modes) {
    *count = 1;
    if (capacity >= 1) modes[0] = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    return XR_SUCCESS;
}
FN(GetD3D11GraphicsRequirementsKHR)(XrInstance, XrSystemId, XrGraphicsRequirementsD3D11KHR* req) {
    IDXGIFactory1* factory = nullptr;
    LUID best{};
    SIZE_T bestMemory = 0;
    if (SUCCEEDED(::CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        IDXGIAdapter1* adapter = nullptr;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
            DXGI_ADAPTER_DESC1 desc{};
            adapter->GetDesc1(&desc);
            if (desc.DedicatedVideoMemory > bestMemory) {
                bestMemory = desc.DedicatedVideoMemory;
                best = desc.AdapterLuid;
            }
            adapter->Release();
        }
        factory->Release();
    }
    req->adapterLuid = best;
    req->minFeatureLevel = D3D_FEATURE_LEVEL_11_0;
    return XR_SUCCESS;
}
FN(GetD3D12GraphicsRequirementsKHR)(XrInstance instance, XrSystemId system,
                                   XrGraphicsRequirementsD3D12KHR* req) {
    XrGraphicsRequirementsD3D11KHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
    const XrResult result = GetD3D11GraphicsRequirementsKHR(instance, system, &requirements);
    req->adapterLuid = requirements.adapterLuid;
    req->minFeatureLevel = D3D_FEATURE_LEVEL_11_0;
    return result;
}
FN(CreateSession)(XrInstance, const XrSessionCreateInfo* info, XrSession* session) {
    std::lock_guard<std::mutex> lock(g_lock);
    g_device = nullptr;
    g_device12 = nullptr;
    g_queue12 = nullptr;
    for (auto* next = static_cast<const XrBaseInStructure*>(info->next); next; next = next->next) {
        if (next->type == XR_TYPE_GRAPHICS_BINDING_D3D11_KHR) {
            g_device = reinterpret_cast<const XrGraphicsBindingD3D11KHR*>(next)->device;
        } else if (next->type == XR_TYPE_GRAPHICS_BINDING_D3D12_KHR) {
            const auto* binding = reinterpret_cast<const XrGraphicsBindingD3D12KHR*>(next);
            g_device12 = binding->device;
            g_queue12 = binding->queue;
        }
    }
    if (g_device == nullptr && (g_device12 == nullptr || g_queue12 == nullptr))
        return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    if (g_device12) {
        HRESULT hr = g_device12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                        IID_PPV_ARGS(&g_allocator12));
        if (SUCCEEDED(hr)) hr = g_device12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
            g_allocator12.Get(), nullptr, IID_PPV_ARGS(&g_list12));
        if (SUCCEEDED(hr)) hr = g_list12->Close();
        if (SUCCEEDED(hr)) hr = g_device12->CreateFence(0, D3D12_FENCE_FLAG_NONE,
                                                       IID_PPV_ARGS(&g_fence12));
        g_fenceEvent12 = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        g_fenceValue12 = 0;
        if (FAILED(hr) || !g_fenceEvent12) {
            Log("D3D12 session resources failed 0x%08lx, event error %lu",
                hr, g_fenceEvent12 ? ERROR_SUCCESS : GetLastError());
            if (g_fenceEvent12) CloseHandle(g_fenceEvent12);
            g_fenceEvent12 = nullptr;
            g_fence12.Reset();
            g_list12.Reset();
            g_allocator12.Reset();
            g_device12 = nullptr;
            g_queue12 = nullptr;
            return XR_ERROR_RUNTIME_FAILURE;
        }
    }
    g_events.push_back(XR_SESSION_STATE_IDLE);
    g_events.push_back(XR_SESSION_STATE_READY);
    *session = reinterpret_cast<XrSession>(static_cast<uintptr_t>(0x2001));
    Log("xrCreateSession: %s device %p, eye %dx%d at %.0f Hz", g_device12 ? "D3D12" : "D3D11",
        g_device12 ? static_cast<void*>(g_device12) : static_cast<void*>(g_device),
        g_eyeWidth, g_eyeHeight, g_hz);
    return XR_SUCCESS;
}
FN(DestroySession)(XrSession) {
    if (g_device12 && !WaitGpu12()) return XR_ERROR_RUNTIME_FAILURE;
    g_list12.Reset();
    g_allocator12.Reset();
    g_fence12.Reset();
    if (g_fenceEvent12) CloseHandle(g_fenceEvent12);
    g_fenceEvent12 = nullptr;
    g_device12 = nullptr;
    g_queue12 = nullptr;
    Log("xrDestroySession");
    return XR_SUCCESS;
}
FN(BeginSession)(XrSession, const XrSessionBeginInfo*) {
    std::lock_guard<std::mutex> lock(g_lock);
    g_events.push_back(XR_SESSION_STATE_SYNCHRONIZED);
    g_events.push_back(XR_SESSION_STATE_VISIBLE);
    g_events.push_back(XR_SESSION_STATE_FOCUSED);
    return XR_SUCCESS;
}
FN(EndSession)(XrSession) { return XR_SUCCESS; }
FN(RequestExitSession)(XrSession) {
    std::lock_guard<std::mutex> lock(g_lock);
    g_events.push_back(XR_SESSION_STATE_STOPPING);
    return XR_SUCCESS;
}
FN(PollEvent)(XrInstance, XrEventDataBuffer* buffer) {
    std::lock_guard<std::mutex> lock(g_lock);
    if (g_events.empty()) return XR_EVENT_UNAVAILABLE;
    auto* event = reinterpret_cast<XrEventDataSessionStateChanged*>(buffer);
    *event = {XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED};
    event->session = reinterpret_cast<XrSession>(static_cast<uintptr_t>(0x2001));
    event->state = g_events.front();
    event->time = NowNs();
    g_state = event->state;
    g_events.pop_front();
    return XR_SUCCESS;
}
FN(EnumerateReferenceSpaces)(XrSession, uint32_t capacity, uint32_t* count, XrReferenceSpaceType* types) {
    *count = 3;
    if (capacity >= 3) {
        types[0] = XR_REFERENCE_SPACE_TYPE_VIEW;
        types[1] = XR_REFERENCE_SPACE_TYPE_LOCAL;
        types[2] = XR_REFERENCE_SPACE_TYPE_STAGE;
    }
    return XR_SUCCESS;
}
FN(CreateReferenceSpace)(XrSession, const XrReferenceSpaceCreateInfo* info, XrSpace* space) {
    *space = reinterpret_cast<XrSpace>(new Space{info->referenceSpaceType, info->poseInReferenceSpace});
    return XR_SUCCESS;
}
FN(DestroySpace)(XrSpace space) {
    delete reinterpret_cast<Space*>(space);
    return XR_SUCCESS;
}
FN(LocateSpace)(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* location) {
    // The head (VIEW) follows xrsim_head.txt; LOCAL and STAGE share its origin.
    const Space* s = reinterpret_cast<const Space*>(space);
    const Space* b = reinterpret_cast<const Space*>(base);
    RefreshMotion();
    if (s && b && s->type == XR_REFERENCE_SPACE_TYPE_VIEW && b->type != XR_REFERENCE_SPACE_TYPE_VIEW) {
        location->pose = HeadAt(time);
    } else if (s && b && b->type == XR_REFERENCE_SPACE_TYPE_VIEW && s->type != XR_REFERENCE_SPACE_TYPE_VIEW) {
        location->pose = Inverse(HeadAt(time));
    } else {
        location->pose = (s && b && s->type != XR_REFERENCE_SPACE_TYPE_VIEW && s->type != b->type)
                             ? s->pose : Identity();
    }
    location->locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT |
                              XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
    return XR_SUCCESS;
}
FN(LocateViews)(XrSession, const XrViewLocateInfo* info, XrViewState* state, uint32_t capacity,
                uint32_t* count, XrView* views) {
    *count = 2;
    state->viewStateFlags = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT |
                            XR_VIEW_STATE_ORIENTATION_TRACKED_BIT | XR_VIEW_STATE_POSITION_TRACKED_BIT;
    RefreshMotion();
    const Space* s = info != nullptr ? reinterpret_cast<const Space*>(info->space) : nullptr;
    const bool inView = s == nullptr || s->type == XR_REFERENCE_SPACE_TYPE_VIEW;
    const XrPosef head = inView ? Identity() : HeadAt(info->displayTime);
    for (uint32_t i = 0; i < 2 && i < capacity; ++i) {
        const V3 eye = FromLocal(head, {i == 0 ? -kHalfIpd : kHalfIpd, 0, 0});
        views[i].pose.orientation = head.orientation;
        views[i].pose.position = {eye.x, eye.y, eye.z};
        views[i].fov = EyeFov(static_cast<int>(i));
    }
    return XR_SUCCESS;
}
FN(EnumerateSwapchainFormats)(XrSession, uint32_t capacity, uint32_t* count, int64_t* formats) {
    const int64_t list[] = {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
                            DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM};
    *count = 4;
    for (uint32_t i = 0; i < 4 && i < capacity; ++i) formats[i] = list[i];
    return XR_SUCCESS;
}
FN(CreateSwapchain)(XrSession, const XrSwapchainCreateInfo* info, XrSwapchain* out) {
    auto* chain = new Swapchain;
    if (g_device12) {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = info->width;
        desc.Height = info->height;
        desc.MipLevels = static_cast<UINT16>(std::max(1u, info->mipCount));
        desc.DepthOrArraySize = static_cast<UINT16>(std::max(1u, info->arraySize));
        desc.Format = static_cast<DXGI_FORMAT>(info->format);
        desc.SampleDesc.Count = std::max(1u, info->sampleCount);
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        for (int i = 0; i < 3; ++i) {
            Microsoft::WRL::ComPtr<ID3D12Resource> texture;
            const HRESULT hr = g_device12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE,
                &desc, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&texture));
            if (FAILED(hr)) {
                Log("xrCreateSwapchain: D3D12 texture failed 0x%08lx", hr);
                delete chain;
                return XR_ERROR_RUNTIME_FAILURE;
            }
            chain->images12.push_back(std::move(texture));
        }
        Log("xrCreateSwapchain %p: D3D12 %ux%u format %lld", chain, info->width, info->height,
            static_cast<long long>(info->format));
        *out = reinterpret_cast<XrSwapchain>(chain);
        return XR_SUCCESS;
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = info->width;
    desc.Height = info->height;
    desc.MipLevels = std::max(1u, info->mipCount);
    desc.ArraySize = std::max(1u, info->arraySize);
    desc.Format = static_cast<DXGI_FORMAT>(info->format);
    if (desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM) {
        desc.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
    } else if (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM) {
        desc.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
    }
    desc.SampleDesc.Count = std::max(1u, info->sampleCount);
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    for (int i = 0; i < 3; ++i) {
        ID3D11Texture2D* texture = nullptr;
        const HRESULT hr = g_device->CreateTexture2D(&desc, nullptr, &texture);
        if (FAILED(hr)) {
            Log("xrCreateSwapchain: CreateTexture2D failed 0x%08X", static_cast<unsigned>(hr));
            for (auto* t : chain->images) t->Release();
            delete chain;
            return XR_ERROR_RUNTIME_FAILURE;
        }
        chain->images.push_back(texture);
    }
    Log("xrCreateSwapchain %p: %ux%u format %lld", chain, info->width, info->height,
        static_cast<long long>(info->format));
    *out = reinterpret_cast<XrSwapchain>(chain);
    return XR_SUCCESS;
}
FN(DestroySwapchain)(XrSwapchain handle) {
    auto* chain = reinterpret_cast<Swapchain*>(handle);
    if (!chain->images12.empty() && !WaitGpu12()) return XR_ERROR_RUNTIME_FAILURE;
    for (auto* t : chain->images) t->Release();
    delete chain;
    return XR_SUCCESS;
}
FN(EnumerateSwapchainImages)(XrSwapchain handle, uint32_t capacity, uint32_t* count,
                             XrSwapchainImageBaseHeader* images) {
    auto* chain = reinterpret_cast<Swapchain*>(handle);
    if (!chain->images12.empty()) {
        *count = static_cast<uint32_t>(chain->images12.size());
        auto* d3d = reinterpret_cast<XrSwapchainImageD3D12KHR*>(images);
        if (capacity != 0 && capacity < *count) return XR_ERROR_SIZE_INSUFFICIENT;
        for (uint32_t i = 0; i < *count && i < capacity; ++i)
            d3d[i].texture = chain->images12[i].Get();
        return XR_SUCCESS;
    }
    *count = static_cast<uint32_t>(chain->images.size());
    auto* d3d = reinterpret_cast<XrSwapchainImageD3D11KHR*>(images);
    for (uint32_t i = 0; i < *count && i < capacity; ++i) d3d[i].texture = chain->images[i];
    return XR_SUCCESS;
}
FN(AcquireSwapchainImage)(XrSwapchain handle, const XrSwapchainImageAcquireInfo*, uint32_t* index) {
    auto* chain = reinterpret_cast<Swapchain*>(handle);
    *index = chain->next;
    chain->acquired.push_back(chain->next);
    const auto count = chain->images12.empty() ? chain->images.size() : chain->images12.size();
    chain->next = (chain->next + 1) % count;
    return XR_SUCCESS;
}
FN(WaitSwapchainImage)(XrSwapchain, const XrSwapchainImageWaitInfo*) { return XR_SUCCESS; }
FN(ReleaseSwapchainImage)(XrSwapchain handle, const XrSwapchainImageReleaseInfo*) {
    auto* chain = reinterpret_cast<Swapchain*>(handle);
    if (chain->acquired.empty()) return XR_ERROR_CALL_ORDER_INVALID;
    chain->lastReleased = static_cast<int32_t>(chain->acquired.front());
    chain->acquired.pop_front();
    return XR_SUCCESS;
}
FN(WaitFrame)(XrSession, const XrFrameWaitInfo*, XrFrameState* state) {
    const int64_t period = static_cast<int64_t>(1e9 / g_hz);
    int64_t now = NowNs();
    if (g_nextFrame == 0 || now - g_nextFrame > period * 4) g_nextFrame = now;
    while ((now = NowNs()) < g_nextFrame) {
        const int64_t left = g_nextFrame - now;
        if (left > 2000000) std::this_thread::sleep_for(std::chrono::nanoseconds(left - 1500000));
    }
    g_nextFrame += period;
    state->predictedDisplayTime = g_nextFrame + period;
    state->predictedDisplayPeriod = period;
    state->shouldRender = g_state == XR_SESSION_STATE_VISIBLE || g_state == XR_SESSION_STATE_FOCUSED;
    return XR_SUCCESS;
}
FN(BeginFrame)(XrSession, const XrFrameBeginInfo*) { return XR_SUCCESS; }

Image ChainImage(const XrSwapchainSubImage& sub) {
    Image image;
    auto* chain = reinterpret_cast<Swapchain*>(sub.swapchain);
    if (chain == nullptr || chain->lastReleased < 0) return image;
    if (chain->images12.empty()) ReadTexture(chain->images[chain->lastReleased], 4, &image);
    else ReadTexture12(chain->images12[chain->lastReleased].Get(), 4, &image);
    return image;
}

const char* SpaceName(XrSpace space) {
    const Space* s = reinterpret_cast<const Space*>(space);
    if (s == nullptr) return "null";
    return s->type == XR_REFERENCE_SPACE_TYPE_VIEW ? "VIEW" : s->type == XR_REFERENCE_SPACE_TYPE_LOCAL ? "LOCAL" : "other";
}

FN(EndFrame)(XrSession, const XrFrameEndInfo* info) {
    ++g_frames;
    const bool key = (::GetAsyncKeyState(VK_F11) & 0x8000) != 0;
    bool dump = key && !g_dumpKeyDown;
    g_dumpKeyDown = key;
    if (::GetFileAttributesA("xrsim_dump") != INVALID_FILE_ATTRIBUTES) {
        ::DeleteFileA("xrsim_dump");
        dump = true;
    }
    static uint64_t layerCounts[5] = {};
    static ULONGLONG since = ::GetTickCount64();
    layerCounts[std::min<uint32_t>(info->layerCount, 4)]++;
    if (::GetTickCount64() - since >= 10000) {
        Log("frames %llu: layer count 0:%llu 1:%llu 2:%llu 3:%llu 4+:%llu", g_frames, layerCounts[0],
            layerCounts[1], layerCounts[2], layerCounts[3], layerCounts[4]);
        std::memset(layerCounts, 0, sizeof(layerCounts));
        since = ::GetTickCount64();
    }
    if (!dump) return XR_SUCCESS;

    FILE* text = std::fopen("xrsim_layers.txt", "w");
    if (text) {
        const XrPosef head = HeadAt(info->displayTime);
        std::fprintf(text, "frame %llu display %lld head (%.4f %.4f %.4f %.4f)\n", g_frames,
                     static_cast<long long>(info->displayTime), head.orientation.x, head.orientation.y,
                     head.orientation.z, head.orientation.w);
    }
    std::vector<DumpLayer> layers;
    for (uint32_t i = 0; i < info->layerCount; ++i) {
        const XrCompositionLayerBaseHeader* base = info->layers[i];
        DumpLayer layer;
        layer.flags = base->layerFlags;
        layer.space = base->space;
        char name[64];
        if (base->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
            const auto* p = reinterpret_cast<const XrCompositionLayerProjection*>(base);
            layer.kind = "projection";
            for (uint32_t v = 0; v < p->viewCount && v < 2; ++v) {
                layer.image[v] = ChainImage(p->views[v].subImage);
                layer.viewPose[v] = p->views[v].pose;
                layer.viewFov[v] = p->views[v].fov;
                layer.viewRect[v] = p->views[v].subImage.imageRect;
                std::snprintf(name, sizeof(name), "xrsim_layer%u_%u.bmp", i, v);
                WriteBmp(name, layer.image[v], false);
                const XrPosef& pose = layer.viewPose[v];
                if (text) std::fprintf(text,
                    "layer %u projection (%s, flags 0x%llx) view %u: chain %p rect %dx%d pose (%.3f %.3f %.3f | %.3f %.3f %.3f %.3f) fov L%.3f R%.3f U%.3f D%.3f\n",
                    i, SpaceName(base->space), static_cast<unsigned long long>(base->layerFlags), v,
                    p->views[v].subImage.swapchain, p->views[v].subImage.imageRect.extent.width,
                    p->views[v].subImage.imageRect.extent.height, pose.position.x, pose.position.y,
                    pose.position.z, pose.orientation.x, pose.orientation.y, pose.orientation.z,
                    pose.orientation.w, layer.viewFov[v].angleLeft, layer.viewFov[v].angleRight,
                    layer.viewFov[v].angleUp, layer.viewFov[v].angleDown);
            }
        } else if (base->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
            const auto* q = reinterpret_cast<const XrCompositionLayerQuad*>(base);
            layer.kind = "quad";
            layer.pose = q->pose;
            layer.size = q->size;
            layer.image[0] = ChainImage(q->subImage);
            std::snprintf(name, sizeof(name), "xrsim_layer%u.bmp", i);
            WriteBmp(name, layer.image[0], true);
            if (text) std::fprintf(text,
                "layer %u quad: space %s, chain %p, size %.2fx%.2f, pose (%.2f %.2f %.2f), flags 0x%llx, eyes %d, orientation (%.4f %.4f %.4f %.4f)\n",
                i, SpaceName(q->space), q->subImage.swapchain, q->size.width, q->size.height,
                q->pose.position.x, q->pose.position.y, q->pose.position.z,
                static_cast<unsigned long long>(q->layerFlags), q->eyeVisibility,
                q->pose.orientation.x, q->pose.orientation.y, q->pose.orientation.z,
                q->pose.orientation.w);
        } else if (base->type == XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR) {
            const auto* c = reinterpret_cast<const XrCompositionLayerCylinderKHR*>(base);
            layer.kind = "cylinder";
            layer.pose = c->pose;
            layer.radius = c->radius;
            layer.centralAngle = c->centralAngle;
            layer.aspect = c->aspectRatio;
            layer.image[0] = ChainImage(c->subImage);
            std::snprintf(name, sizeof(name), "xrsim_layer%u.bmp", i);
            WriteBmp(name, layer.image[0], true);
            if (text) std::fprintf(text, "layer %u cylinder: space %s, radius %.2f angle %.2f aspect %.2f\n", i,
                                   SpaceName(c->space), c->radius, c->centralAngle, c->aspectRatio);
        } else {
            if (text) std::fprintf(text, "layer %u: type %d\n", i, base->type);
            continue;
        }
        layers.push_back(std::move(layer));
    }
    if (text) std::fclose(text);
    Composite(0, layers, "xrsim_left.bmp", info->displayTime);
    Composite(1, layers, "xrsim_right.bmp", info->displayTime);
    Log("dump written at frame %llu (%u layers)", g_frames, info->layerCount);
    return XR_SUCCESS;
}
FN(ResultToString)(XrInstance, XrResult value, char buffer[XR_MAX_RESULT_STRING_SIZE]) {
    std::snprintf(buffer, XR_MAX_RESULT_STRING_SIZE, "XR_RESULT_%d", value);
    return XR_SUCCESS;
}
FN(StructureTypeToString)(XrInstance, XrStructureType value, char buffer[XR_MAX_STRUCTURE_NAME_SIZE]) {
    std::snprintf(buffer, XR_MAX_STRUCTURE_NAME_SIZE, "XR_TYPE_%d", value);
    return XR_SUCCESS;
}
FN(GetReferenceSpaceBoundsRect)(XrSession, XrReferenceSpaceType, XrExtent2Df* bounds) {
    bounds->width = bounds->height = 0;
    return XR_SPACE_BOUNDS_UNAVAILABLE;
}
FN(GetInstanceProcAddr)(XrInstance, const char* name, PFN_xrVoidFunction* function);
XrResult XRAPI_CALL Unsupported() { return XR_ERROR_FUNCTION_UNSUPPORTED; }

struct Entry { const char* name; PFN_xrVoidFunction fn; };
#define E(n) {"xr" #n, reinterpret_cast<PFN_xrVoidFunction>(&n)}
const Entry kEntries[] = {
    E(GetInstanceProcAddr), E(EnumerateInstanceExtensionProperties), E(EnumerateApiLayerProperties),
    E(CreateInstance), E(DestroyInstance), E(GetInstanceProperties), E(GetSystem),
    E(GetSystemProperties), E(EnumerateViewConfigurations), E(EnumerateViewConfigurationViews),
    E(EnumerateEnvironmentBlendModes), E(GetD3D11GraphicsRequirementsKHR),
    E(GetD3D12GraphicsRequirementsKHR), E(CreateSession),
    E(DestroySession), E(BeginSession), E(EndSession), E(RequestExitSession), E(PollEvent),
    E(EnumerateReferenceSpaces), E(CreateReferenceSpace), E(DestroySpace), E(LocateSpace),
    E(LocateViews), E(EnumerateSwapchainFormats), E(CreateSwapchain), E(DestroySwapchain),
    E(EnumerateSwapchainImages), E(AcquireSwapchainImage), E(WaitSwapchainImage),
    E(ReleaseSwapchainImage), E(WaitFrame), E(BeginFrame), E(EndFrame), E(ResultToString),
    E(StructureTypeToString), E(GetReferenceSpaceBoundsRect),
};

FN(GetInstanceProcAddr)(XrInstance, const char* name, PFN_xrVoidFunction* function) {
    for (const Entry& entry : kEntries) {
        if (std::strcmp(entry.name, name) == 0) {
            *function = entry.fn;
            return XR_SUCCESS;
        }
    }
    // API layers (Lucid's quad views layer, for one) resolve every core
    // function at instance creation; hand them a stub rather than failing.
    if (std::strncmp(name, "xr", 2) == 0 && std::strstr(name, "KHR") == nullptr &&
        std::strstr(name, "EXT") == nullptr && std::strstr(name, "FB") == nullptr &&
        std::strstr(name, "VARJO") == nullptr && std::strstr(name, "MSFT") == nullptr &&
        std::strstr(name, "META") == nullptr && std::strstr(name, "HTC") == nullptr) {
        Log("xrGetInstanceProcAddr: %s is a stub", name);
        *function = reinterpret_cast<PFN_xrVoidFunction>(&Unsupported);
        return XR_SUCCESS;
    }
    *function = nullptr;
    return XR_ERROR_FUNCTION_UNSUPPORTED;
}

}  // namespace

extern "C" __declspec(dllexport) XrResult XRAPI_CALL xrNegotiateLoaderRuntimeInterface(
    const XrNegotiateLoaderInfo* loaderInfo, XrNegotiateRuntimeRequest* request) {
    if (loaderInfo == nullptr || request == nullptr ||
        loaderInfo->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
        request->structType != XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    request->runtimeInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION;
    request->runtimeApiVersion = XR_CURRENT_API_VERSION;
    request->getInstanceProcAddr = &GetInstanceProcAddr;
    return XR_SUCCESS;
}
