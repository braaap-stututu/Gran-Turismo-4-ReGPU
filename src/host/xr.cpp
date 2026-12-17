// VR through OpenXR (see xr.h). The session code follows the PGR3/FM3 ports' ReGPU xr.cpp (Direct3D 12).
#include "xr.h"

#include <windows.h>

#include <d3d12.h>
#include <unknwn.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define XR_USE_GRAPHICS_API_D3D12
#define XR_USE_PLATFORM_WIN32
#define XR_NO_PROTOTYPES
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include "log.h"
#include "settings.h"

using Microsoft::WRL::ComPtr;

ID3D12Device* RenderDevice();     // presenter.cpp
ID3D12CommandQueue* RenderQueue(); // presenter.cpp

namespace
{
#define GT4_XR_GLOBAL(X) X(xrCreateInstance) X(xrEnumerateInstanceExtensionProperties)
#define GT4_XR_INSTANCE(X)                                                                                                       \
    X(xrDestroyInstance) X(xrGetSystem) X(xrGetSystemProperties) X(xrGetD3D12GraphicsRequirementsKHR) X(xrCreateSession)          \
    X(xrDestroySession) X(xrCreateReferenceSpace) X(xrDestroySpace) X(xrEnumerateSwapchainFormats) X(xrCreateSwapchain)          \
    X(xrDestroySwapchain) X(xrEnumerateSwapchainImages) X(xrAcquireSwapchainImage) X(xrWaitSwapchainImage)                      \
    X(xrReleaseSwapchainImage) X(xrPollEvent) X(xrBeginSession) X(xrEndSession) X(xrWaitFrame) X(xrBeginFrame) X(xrEndFrame)     \
    X(xrResultToString) X(xrEnumerateViewConfigurationViews) X(xrLocateSpace) X(xrLocateViews)

PFN_xrGetInstanceProcAddr xrGetInstanceProcAddr = nullptr;
#define GT4_XR_DECLARE(name) PFN_##name name = nullptr;
GT4_XR_GLOBAL(GT4_XR_DECLARE)
GT4_XR_INSTANCE(GT4_XR_DECLARE)
#undef GT4_XR_DECLARE

constexpr float kD2R = 3.14159265f / 180.0f;

// The newest eye poses the headset thread located (for the game's passes), and the snapshots handed out
std::mutex g_poseMutex;
XrEyePoses g_latest{};
bool g_haveLatest = false;
constexpr uint32_t kSnapshots = 64;
XrEyePoses g_snapshots[kSnapshots];
uint32_t g_snapshotIds[kSnapshots] = {};
uint32_t g_nextId = 1;

std::atomic<bool> g_running{ false };    // a session is running (frames go to the headset)
std::atomic<uint32_t> g_eyeW{ 0 }, g_eyeH{ 0 };
std::atomic<bool> g_recentre{ false };

// The renderer's newest images: the stereo pair (and its pose snapshot), the flat picture
std::mutex g_imageMutex;
ComPtr<ID3D12Resource> g_pair, g_flat;
ComPtr<ID3D12Resource> g_nextPair, g_nextFlat; // submitted, not published (the render thread's)
uint32_t g_nextPairId = 0;
std::atomic<int64_t> g_period{ 0 }; // the headset's predictedDisplayPeriod (ns)
uint32_t g_pairId = 0;
std::chrono::steady_clock::time_point g_pairAt, g_flatAt;

std::string ResultText(XrInstance instance, XrResult r)
{
    char text[XR_MAX_RESULT_STRING_SIZE] = "";
    if (instance && xrResultToString)
        xrResultToString(instance, r, text);
    return std::string(text) + " (" + std::to_string(int(r)) + ")";
}

void Barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = resource;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    list->ResourceBarrier(1, &b);
}

// GT4_VR_FAKE: a head pose without a headset (yaw pitch roll in degrees, x y z in metres)
bool FakePose(float (&v)[6])
{
    static const char* e = getenv("GT4_VR_FAKE");
    if (!e)
        return false;
    for (float& x : v)
        x = 0;
    sscanf_s(e, "%f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]);
    return true;
}

void QuatFromYpr(float yaw, float pitch, float roll, float (&q)[4])
{
    // yaw about +y, then pitch about +x, then roll about -z (OpenXR: right-handed, -z forward)
    const float cy = cosf(yaw * 0.5f), sy = sinf(yaw * 0.5f), cp = cosf(pitch * 0.5f), sp = sinf(pitch * 0.5f), cr = cosf(roll * 0.5f), sr = sinf(roll * 0.5f);
    // q = qy * qp * qr
    const float qy[4] = { 0, sy, 0, cy }, qp[4] = { sp, 0, 0, cp }, qr[4] = { 0, 0, sr, cr };
    auto mul = [](const float* a, const float* b, float* o) {
        o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
        o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
        o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
        o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    };
    float t[4];
    mul(qy, qp, t);
    mul(t, qr, q);
}

void FakeLatest()
{
    float v[6];
    if (!FakePose(v))
        return;
    XrEyePoses p{};
    float q[4];
    QuatFromYpr(v[0] * kD2R, v[1] * kD2R, v[2] * kD2R, q);
    // the head's x axis (the rotation's first column)
    const float ax[3] = { 1 - 2 * (q[1] * q[1] + q[2] * q[2]), 2 * (q[0] * q[1] + q[2] * q[3]), 2 * (q[0] * q[2] - q[1] * q[3]) };
    const float half = 0.5f * (GetSettings().vr.ipdMm > 0 ? GetSettings().vr.ipdMm * 0.001f : 0.064f);
    for (int e = 0; e < 2; e++)
    {
        memcpy(p.orientation[e], q, sizeof q);
        const float s = e ? half : -half;
        for (int k = 0; k < 3; k++)
            p.position[e][k] = v[3 + k] + ax[k] * s;
        const float h = 45.0f * kD2R;
        p.fov[e][0] = -h, p.fov[e][1] = h, p.fov[e][2] = h, p.fov[e][3] = -h;
    }
    std::lock_guard lock(g_poseMutex);
    g_latest = p, g_haveLatest = true;
}

struct Session
{
    XrInstance instance = XR_NULL_HANDLE;
    XrSystemId system = XR_NULL_SYSTEM_ID;
    XrSession session = XR_NULL_HANDLE;
    XrSpace local = XR_NULL_HANDLE, baseLocal = XR_NULL_HANDLE, view = XR_NULL_HANDLE;
    std::vector<XrSpace> oldSpaces;
    XrSwapchain pair = XR_NULL_HANDLE, quad = XR_NULL_HANDLE;
    uint32_t pairW = 0, pairH = 0, quadW = 0, quadH = 0;
    std::vector<ID3D12Resource*> pairImages, quadImages;
    int64_t format = 0;
    static constexpr uint32_t kLists = 3;
    ComPtr<ID3D12CommandAllocator> allocators[kLists];
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    uint64_t fenceValues[kLists] = {};
    uint64_t nextFence = 1;
    uint32_t listIndex = 0;
    HANDLE fenceEvent = nullptr;
    bool running = false;

    ~Session()
    {
        g_running = false;
        if (fence && fenceEvent)
            WaitIdle();
        if (view)
            xrDestroySpace(view);
        if (pair)
            xrDestroySwapchain(pair);
        if (quad)
            xrDestroySwapchain(quad);
        for (XrSpace sp : oldSpaces)
            xrDestroySpace(sp);
        if (local && local != baseLocal)
            xrDestroySpace(local);
        if (baseLocal)
            xrDestroySpace(baseLocal);
        if (session)
            xrDestroySession(session);
        if (instance)
            xrDestroyInstance(instance);
        if (fenceEvent)
            CloseHandle(fenceEvent);
    }

    void WaitIdle()
    {
        const uint64_t v = nextFence++;
        RenderQueue()->Signal(fence.Get(), v);
        if (fence->GetCompletedValue() < v)
        {
            fence->SetEventOnCompletion(v, fenceEvent);
            WaitForSingleObject(fenceEvent, 2000);
        }
    }

    bool Create(bool quiet)
    {
        uint32_t count = 0;
        xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr);
        std::vector<XrExtensionProperties> exts(count, { XR_TYPE_EXTENSION_PROPERTIES });
        xrEnumerateInstanceExtensionProperties(nullptr, count, &count, exts.data());
        bool d3d12 = false;
        for (const auto& e : exts)
            d3d12 |= strcmp(e.extensionName, XR_KHR_D3D12_ENABLE_EXTENSION_NAME) == 0;
        if (!d3d12)
        {
            if (!quiet)
                Log("vr: the OpenXR runtime has no Direct3D 12 support (%u extensions; is a %s runtime installed and active?)", count,
                    sizeof(void*) == 8 ? "64-bit" : "32-bit");
            return false;
        }
        const char* enabled[] = { XR_KHR_D3D12_ENABLE_EXTENSION_NAME };
        XrInstanceCreateInfo ci{ XR_TYPE_INSTANCE_CREATE_INFO };
        strcpy_s(ci.applicationInfo.applicationName, "GT4 PC");
        ci.applicationInfo.applicationVersion = 1;
        strcpy_s(ci.applicationInfo.engineName, "GT4 ReGPU");
        ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
        ci.enabledExtensionCount = 1;
        ci.enabledExtensionNames = enabled;
        if (XrResult r = xrCreateInstance(&ci, &instance); XR_FAILED(r))
        {
            if (!quiet)
                Log("vr: xrCreateInstance failed: %d", int(r));
            return false;
        }
        bool ok = true;
#define GT4_XR_LOAD(name)                                                                                                        \
    if (XR_FAILED(xrGetInstanceProcAddr(instance, #name, reinterpret_cast<PFN_xrVoidFunction*>(&name))) || !name)                \
        Log("vr: OpenXR function %s missing", #name), ok = false;
        GT4_XR_INSTANCE(GT4_XR_LOAD)
#undef GT4_XR_LOAD
        if (!ok)
            return false;
        XrSystemGetInfo si{ XR_TYPE_SYSTEM_GET_INFO };
        si.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
        if (XrResult r = xrGetSystem(instance, &si, &system); XR_FAILED(r))
        {
            if (!quiet)
                Log("vr: no headset yet (%s): trying again every few seconds", ResultText(instance, r).c_str());
            return false;
        }
        XrSystemProperties props{ XR_TYPE_SYSTEM_PROPERTIES };
        xrGetSystemProperties(instance, system, &props);
        XrGraphicsRequirementsD3D12KHR req{ XR_TYPE_GRAPHICS_REQUIREMENTS_D3D12_KHR };
        if (XrResult r = xrGetD3D12GraphicsRequirementsKHR(instance, system, &req); XR_FAILED(r))
        {
            Log("vr: xrGetD3D12GraphicsRequirementsKHR failed: %s", ResultText(instance, r).c_str());
            return false;
        }
        const LUID ours = RenderDevice()->GetAdapterLuid();
        if (ours.LowPart != req.adapterLuid.LowPart || ours.HighPart != req.adapterLuid.HighPart)
            Log("vr: the headset runtime wants another graphics card than the one the game renders on");
        XrGraphicsBindingD3D12KHR binding{ XR_TYPE_GRAPHICS_BINDING_D3D12_KHR };
        binding.device = RenderDevice();
        binding.queue = RenderQueue();
        XrSessionCreateInfo sci{ XR_TYPE_SESSION_CREATE_INFO };
        sci.next = &binding;
        sci.systemId = system;
        if (XrResult r = xrCreateSession(instance, &sci, &session); XR_FAILED(r))
        {
            Log("vr: xrCreateSession failed: %s", ResultText(instance, r).c_str());
            return false;
        }
        XrReferenceSpaceCreateInfo rs{ XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
        rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        rs.poseInReferenceSpace.orientation.w = 1;
        if (XR_FAILED(xrCreateReferenceSpace(session, &rs, &baseLocal)))
            return false;
        local = baseLocal;
        rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        if (XR_FAILED(xrCreateReferenceSpace(session, &rs, &view)))
            return false;
        ID3D12Device* device = RenderDevice();
        for (auto& a : allocators)
            if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a))))
                return false;
        if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[0].Get(), nullptr, IID_PPV_ARGS(&list))))
            return false;
        list->Close();
        if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))))
            return false;
        fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        Log("vr: headset session created: %s (vendor %u)", props.systemName, props.vendorId);
        return true;
    }

    bool PickFormat()
    {
        if (format)
            return true;
        uint32_t count = 0;
        xrEnumerateSwapchainFormats(session, 0, &count, nullptr);
        std::vector<int64_t> formats(count);
        xrEnumerateSwapchainFormats(session, count, &count, formats.data());
        // the game's colours are gamma-encoded R8G8B8A8_UNORM: an sRGB swapchain of that layout takes the
        // bytes as they are (a copy) and the runtime reads them as sRGB
        for (int64_t want : { int64_t(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB), int64_t(DXGI_FORMAT_R8G8B8A8_UNORM) })
            if (std::find(formats.begin(), formats.end(), want) != formats.end())
            {
                format = want;
                return true;
            }
        Log("vr: the runtime offers no RGBA8 swapchain format (%u formats)", count);
        return false;
    }

    bool MakeSwapchain(uint32_t w, uint32_t h, XrSwapchain& chain, uint32_t& cw, uint32_t& ch, std::vector<ID3D12Resource*>& images, const char* what)
    {
        if (chain && cw == w && ch == h)
            return true;
        if (!PickFormat())
            return false;
        if (chain)
        {
            WaitIdle();
            xrDestroySwapchain(chain);
            chain = XR_NULL_HANDLE;
            images.clear();
        }
        XrSwapchainCreateInfo ci{ XR_TYPE_SWAPCHAIN_CREATE_INFO };
        ci.usageFlags = XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
        ci.format = format;
        ci.sampleCount = 1;
        ci.width = w;
        ci.height = h;
        ci.faceCount = ci.arraySize = ci.mipCount = 1;
        if (XrResult r = xrCreateSwapchain(session, &ci, &chain); XR_FAILED(r))
        {
            Log("vr: xrCreateSwapchain %ux%u (%s) failed: %s", w, h, what, ResultText(instance, r).c_str());
            chain = XR_NULL_HANDLE;
            return false;
        }
        uint32_t count = 0;
        xrEnumerateSwapchainImages(chain, 0, &count, nullptr);
        std::vector<XrSwapchainImageD3D12KHR> imgs(count, { XR_TYPE_SWAPCHAIN_IMAGE_D3D12_KHR });
        xrEnumerateSwapchainImages(chain, count, &count, reinterpret_cast<XrSwapchainImageBaseHeader*>(imgs.data()));
        for (const auto& i : imgs)
            images.push_back(i.texture);
        cw = w, ch = h;
        Log("vr: %s swapchain %ux%u (%s)", what, w, h, format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ? "sRGB" : "linear: colours may look washed out");
        return true;
    }

    // src (RENDER_TARGET) into the swapchain's next image
    bool Copy(XrSwapchain chain, std::vector<ID3D12Resource*>& images, ID3D12Resource* src)
    {
        uint32_t index = 0;
        XrSwapchainImageAcquireInfo ai{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
        if (XR_FAILED(xrAcquireSwapchainImage(chain, &ai, &index)))
            return false;
        XrSwapchainImageWaitInfo wi{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
        wi.timeout = XR_INFINITE_DURATION;
        xrWaitSwapchainImage(chain, &wi);
        const uint32_t li = listIndex++ % kLists;
        if (fence->GetCompletedValue() < fenceValues[li])
        {
            fence->SetEventOnCompletion(fenceValues[li], fenceEvent);
            WaitForSingleObject(fenceEvent, 1000);
        }
        allocators[li]->Reset();
        list->Reset(allocators[li].Get(), nullptr);
        ID3D12Resource* image = images[index];
        Barrier(list.Get(), src, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Barrier(list.Get(), image, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST);
        // (one of another size, the eye size just changed: left out, it would fault)
        if (const D3D12_RESOURCE_DESC a = image->GetDesc(), b = src->GetDesc(); a.Width == b.Width && a.Height == b.Height)
            list->CopyResource(image, src);
        Barrier(list.Get(), image, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET);
        Barrier(list.Get(), src, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        list->Close();
        ID3D12CommandList* lists[] = { list.Get() };
        RenderQueue()->ExecuteCommandLists(1, lists);
        fenceValues[li] = nextFence++;
        RenderQueue()->Signal(fence.Get(), fenceValues[li]);
        XrSwapchainImageReleaseInfo ri{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
        xrReleaseSwapchainImage(chain, &ri);
        return true;
    }

    // the head's pose now becomes the origin: its position, and its heading about the vertical only
    // needTracked: the automatic first recentre waits for a really tracked head (runtimes such as Virtual Desktop report an
    // identity placeholder pose on the first frames, which put the virtual screen at the floor)
    bool Recentre(XrTime time, bool needTracked)
    {
        XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION };
        if (!time || XR_FAILED(xrLocateSpace(view, baseLocal, time, &loc)) || !(loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT))
            return false;
        const XrSpaceLocationFlags tracked = XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT |
                                             XR_SPACE_LOCATION_POSITION_VALID_BIT;
        if (needTracked && (loc.locationFlags & tracked) != tracked)
            return false;
        if (needTracked)
        {
            const XrQuaternionf& o = loc.pose.orientation;
            const XrVector3f& v = loc.pose.position;
            if (o.x == 0 && o.y == 0 && o.z == 0 && v.x == 0 && v.y == 0 && v.z == 0)
                return false;
        }
        const XrQuaternionf q = loc.pose.orientation;
        const float fx = -(2 * (q.x * q.z + q.y * q.w)), fz = -(1 - 2 * (q.x * q.x + q.y * q.y));
        const float yaw = atan2f(-fx, -fz);
        XrReferenceSpaceCreateInfo rs{ XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
        rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        rs.poseInReferenceSpace.orientation = { 0, sinf(yaw * 0.5f), 0, cosf(yaw * 0.5f) };
        rs.poseInReferenceSpace.position = (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) ? loc.pose.position : XrVector3f{ 0, 0, 0 };
        XrSpace made = XR_NULL_HANDLE;
        if (XR_FAILED(xrCreateReferenceSpace(session, &rs, &made)))
            return false;
        if (local != baseLocal)
            oldSpaces.push_back(local);
        local = made;
        Log("vr: recentred (heading %.0f deg, head at %.2f %.2f %.2f m)", yaw / kD2R, rs.poseInReferenceSpace.position.x,
            rs.poseInReferenceSpace.position.y, rs.poseInReferenceSpace.position.z);
        return true;
    }

    void Run()
    {
        const VrSettings& vs = GetSettings().vr;
        uint64_t frames = 0, stereoFrames = 0;
        auto lastLog = std::chrono::steady_clock::now();
        bool recentredOnce = false, focused = false;
        int focusedFrames = 0;
        for (;;)
        {
            XrEventDataBuffer ev{ XR_TYPE_EVENT_DATA_BUFFER };
            while (xrPollEvent(instance, &ev) == XR_SUCCESS)
            {
                if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
                {
                    const auto& sc = *reinterpret_cast<XrEventDataSessionStateChanged*>(&ev);
                    Log("vr: session state %d", int(sc.state));
                    focused = sc.state == XR_SESSION_STATE_FOCUSED;
                    if (sc.state == XR_SESSION_STATE_READY)
                    {
                        XrSessionBeginInfo bi{ XR_TYPE_SESSION_BEGIN_INFO };
                        bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                        if (XrResult r = xrBeginSession(session, &bi); XR_FAILED(r))
                            Log("vr: xrBeginSession failed: %s", ResultText(instance, r).c_str());
                        else
                        {
                            running = true;
                            uint32_t n = 0;
                            XrViewConfigurationView cv[2] = { { XR_TYPE_VIEW_CONFIGURATION_VIEW }, { XR_TYPE_VIEW_CONFIGURATION_VIEW } };
                            if (XR_SUCCEEDED(xrEnumerateViewConfigurationViews(instance, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n, cv)) && n)
                            {
                                const float k = vs.eyeScale;
                                const uint32_t w = std::min(cv[0].maxImageRectWidth, uint32_t(float(cv[0].recommendedImageRectWidth) * k)) & ~1u;
                                const uint32_t h = std::min(cv[0].maxImageRectHeight, uint32_t(float(cv[0].recommendedImageRectHeight) * k)) & ~1u;
                                g_eyeW = w, g_eyeH = h;
                                Log("vr: the headset recommends %ux%u per eye: drawn at %ux%u", cv[0].recommendedImageRectWidth, cv[0].recommendedImageRectHeight, w, h);
                            }
                            g_running = true;
                        }
                    }
                    else if (sc.state == XR_SESSION_STATE_STOPPING)
                    {
                        running = false;
                        g_running = false;
                        xrEndSession(session);
                    }
                    else if (sc.state == XR_SESSION_STATE_EXITING || sc.state == XR_SESSION_STATE_LOSS_PENDING)
                        return;
                }
                else if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING)
                    return;
                ev = { XR_TYPE_EVENT_DATA_BUFFER };
            }
            if (!running)
            {
                Sleep(50);
                continue;
            }
            XrFrameState fs{ XR_TYPE_FRAME_STATE };
            if (XR_FAILED(xrWaitFrame(session, nullptr, &fs)))
                return;
            g_period.store(int64_t(fs.predictedDisplayPeriod), std::memory_order_relaxed);
            {
                static bool wasDown = false;
                const bool down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
                DWORD pid = 0;
                GetWindowThreadProcessId(GetForegroundWindow(), &pid);
                if (down && !wasDown && pid == GetCurrentProcessId())
                    g_recentre = true;
                wasDown = down;
                if (g_recentre.exchange(false))
                    recentredOnce |= Recentre(fs.predictedDisplayTime, false);
                else if (!recentredOnce && focused && ++focusedFrames > 10)
                    recentredOnce = Recentre(fs.predictedDisplayTime, focusedFrames < 500);
            }
            {
                XrViewLocateInfo vli{ XR_TYPE_VIEW_LOCATE_INFO };
                vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                vli.displayTime = fs.predictedDisplayTime;
                vli.space = local;
                XrViewState vst{ XR_TYPE_VIEW_STATE };
                XrView views[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
                uint32_t n = 0;
                if (XR_SUCCEEDED(xrLocateViews(session, &vli, &vst, 2, &n, views)) && n == 2 && (vst.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT))
                {
                    XrEyePoses p{};
                    // vr_ipd: the eyes moved apart about their midpoint along the head's x axis
                    float scale = 1.0f;
                    if (vs.ipdMm > 0)
                    {
                        const float dx = views[1].pose.position.x - views[0].pose.position.x, dy = views[1].pose.position.y - views[0].pose.position.y,
                                    dz = views[1].pose.position.z - views[0].pose.position.z;
                        const float ipd = sqrtf(dx * dx + dy * dy + dz * dz);
                        if (ipd > 0.01f)
                            scale = vs.ipdMm * 0.001f / ipd;
                    }
                    for (int e = 0; e < 2; e++)
                    {
                        const XrPosef& v = views[e].pose;
                        p.orientation[e][0] = v.orientation.x, p.orientation[e][1] = v.orientation.y, p.orientation[e][2] = v.orientation.z, p.orientation[e][3] = v.orientation.w;
                        const XrVector3f& o = views[1 - e].pose.position;
                        const float mid[3] = { 0.5f * (v.position.x + o.x), 0.5f * (v.position.y + o.y), 0.5f * (v.position.z + o.z) };
                        p.position[e][0] = mid[0] + (v.position.x - mid[0]) * scale;
                        p.position[e][1] = mid[1] + (v.position.y - mid[1]) * scale;
                        p.position[e][2] = mid[2] + (v.position.z - mid[2]) * scale;
                        p.fov[e][0] = views[e].fov.angleLeft, p.fov[e][1] = views[e].fov.angleRight, p.fov[e][2] = views[e].fov.angleUp, p.fov[e][3] = views[e].fov.angleDown;
                    }
                    std::lock_guard lock(g_poseMutex);
                    g_latest = p, g_haveLatest = true;
                }
            }
            xrBeginFrame(session, nullptr);
            ComPtr<ID3D12Resource> pairImage, flatImage;
            uint32_t pairId = 0;
            {
                std::lock_guard lock(g_imageMutex);
                const auto now = std::chrono::steady_clock::now();
                if (g_pair && now - g_pairAt < std::chrono::milliseconds(150) && (!g_flat || g_pairAt >= g_flatAt))
                    pairImage = g_pair, pairId = g_pairId;
                else if (g_flat)
                    flatImage = g_flat;
            }
            XrEyePoses poses{};
            const bool havePoses = pairImage && XrPoses(pairId, poses);
            XrCompositionLayerProjection projection{ XR_TYPE_COMPOSITION_LAYER_PROJECTION };
            XrCompositionLayerProjectionView eyes[2] = { { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW }, { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW } };
            XrCompositionLayerQuad quadLayer{ XR_TYPE_COMPOSITION_LAYER_QUAD };
            const XrCompositionLayerBaseHeader* layers[1] = {};
            uint32_t layerCount = 0;
            if (fs.shouldRender && havePoses)
            {
                const D3D12_RESOURCE_DESC d = pairImage->GetDesc();
                if (MakeSwapchain(uint32_t(d.Width), d.Height, pair, pairW, pairH, pairImages, "stereo") && Copy(pair, pairImages, pairImage.Get()))
                {
                    for (int e = 0; e < 2; e++)
                    {
                        eyes[e].pose.orientation = { poses.orientation[e][0], poses.orientation[e][1], poses.orientation[e][2], poses.orientation[e][3] };
                        eyes[e].pose.position = { poses.position[e][0], poses.position[e][1], poses.position[e][2] };
                        eyes[e].fov = { poses.fov[e][0], poses.fov[e][1], poses.fov[e][2], poses.fov[e][3] };
                        eyes[e].subImage.swapchain = pair;
                        eyes[e].subImage.imageRect = { { int32_t(e ? pairW / 2 : 0), 0 }, { int32_t(pairW / 2), int32_t(pairH) } };
                    }
                    projection.space = local;
                    projection.viewCount = 2;
                    projection.views = eyes;
                    layers[0] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&projection);
                    layerCount = 1;
                    stereoFrames++;
                }
            }
            else if (fs.shouldRender && flatImage)
            {
                const D3D12_RESOURCE_DESC d = flatImage->GetDesc();
                if (MakeSwapchain(uint32_t(d.Width), d.Height, quad, quadW, quadH, quadImages, "virtual screen") && Copy(quad, quadImages, flatImage.Get()))
                {
                    quadLayer.space = local;
                    quadLayer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                    quadLayer.subImage.swapchain = quad;
                    quadLayer.subImage.imageRect = { { 0, 0 }, { int32_t(quadW), int32_t(quadH) } };
                    quadLayer.pose.orientation.w = 1;
                    quadLayer.pose.position = { 0, 0, -vs.screenDistance };
                    quadLayer.size = { vs.screenWidth, vs.screenWidth * float(quadH) / float(std::max(quadW, 1u)) };
                    layers[0] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&quadLayer);
                    layerCount = 1;
                }
            }
            XrFrameEndInfo end{ XR_TYPE_FRAME_END_INFO };
            end.displayTime = fs.predictedDisplayTime;
            end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
            end.layerCount = layerCount;
            end.layers = layers;
            if (XrResult r = xrEndFrame(session, &end); XR_FAILED(r))
                Log("vr: xrEndFrame failed: %s", ResultText(instance, r).c_str());
            frames++;
            if (std::chrono::steady_clock::now() - lastLog > std::chrono::seconds(30))
            {
                lastLog = std::chrono::steady_clock::now();
                Log("vr: %llu headset frames, %llu in stereo (%.0f Hz)", (unsigned long long)frames, (unsigned long long)stereoFrames,
                    fs.predictedDisplayPeriod ? 1e9 / double(fs.predictedDisplayPeriod) : 0.0);
            }
        }
    }
};

void Thread()
{
    SetThreadDescription(GetCurrentThread(), L"gt4 vr");
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    wchar_t* slash = wcsrchr(path, L'\\');
    HMODULE dll = nullptr;
    // The loader beside the exe, of the exe's own width. A 64-bit install keeps the 32-bit game (gt4pc-x86.exe)
    // beside the 64-bit one, with its loader under another name.
#ifdef _WIN64
    const wchar_t* names[] = { L"openxr_loader.dll" };
#else
    const wchar_t* names[] = { L"openxr_loader32.dll", L"openxr_loader.dll" };
#endif
    for (const wchar_t* name : names)
    {
        if (slash)
            wcscpy_s(slash + 1, MAX_PATH - size_t(slash + 1 - path), name);
        if ((dll = LoadLibraryW(path)) != nullptr)
            break;
        Log("vr: %ls beside the exe: %s", name, GetLastError() == ERROR_BAD_EXE_FORMAT ? "built for the other width (32/64-bit)" : "not found");
    }
    if (!dll)
    {
        Log("vr: no OpenXR loader for this build: VR off");
        return;
    }
    xrGetInstanceProcAddr = reinterpret_cast<PFN_xrGetInstanceProcAddr>(GetProcAddress(dll, "xrGetInstanceProcAddr"));
    if (!xrGetInstanceProcAddr)
        return;
#define GT4_XR_LOAD(name) xrGetInstanceProcAddr(XR_NULL_HANDLE, #name, reinterpret_cast<PFN_xrVoidFunction*>(&name));
    GT4_XR_GLOBAL(GT4_XR_LOAD)
#undef GT4_XR_LOAD
    if (!xrCreateInstance || !xrEnumerateInstanceExtensionProperties)
        return;
    bool quiet = false;
    for (;;)
    {
        {
            Session s;
            if (s.Create(quiet))
            {
                quiet = false;
                s.Run();
                Log("vr: session ended");
            }
            else
                quiet = true;
        }
        Sleep(3000);
    }
}
} // namespace

void XrStart()
{
    const VrSettings& vs = GetSettings().vr;
    if (!vs.mode)
        return;
    if (getenv("GT4_VR_FAKE"))
    {
        g_eyeW = 960, g_eyeH = 960;
        FakeLatest();
        Log("vr: GT4_VR_FAKE: stereo without a headset");
        return;
    }
    std::thread(Thread).detach();
}

bool XrStereoActive()
{
    if (GetSettings().vr.mode != 2)
        return false;
    if (getenv("GT4_VR_FAKE"))
        return true;
    std::lock_guard lock(g_poseMutex);
    return g_running.load() && g_haveLatest;
}

uint32_t XrTakePoses()
{
    std::lock_guard lock(g_poseMutex);
    if (!g_haveLatest)
        return 0;
    const uint32_t id = g_nextId++;
    g_snapshots[id % kSnapshots] = g_latest;
    g_snapshotIds[id % kSnapshots] = id;
    return id;
}

bool XrPoses(uint32_t id, XrEyePoses& out)
{
    std::lock_guard lock(g_poseMutex);
    if (!id || g_snapshotIds[id % kSnapshots] != id)
        return false;
    out = g_snapshots[id % kSnapshots];
    return true;
}

void XrEyeSize(uint32_t& w, uint32_t& h) { w = g_eyeW.load(), h = g_eyeH.load(); }

void XrSubmitPair(ID3D12Resource* pair, uint32_t id)
{
    g_nextPair = pair, g_nextPairId = id;
}

void XrSubmitFlat(ID3D12Resource* flat)
{
    g_nextFlat = flat;
}

void XrPublish()
{
    if (!g_nextPair && !g_nextFlat)
        return;
    std::lock_guard lock(g_imageMutex);
    const auto now = std::chrono::steady_clock::now();
    if (g_nextPair)
        g_pair = std::move(g_nextPair), g_pairId = g_nextPairId, g_pairAt = now;
    if (g_nextFlat)
        g_flat = std::move(g_nextFlat), g_flatAt = now;
    g_nextPair.Reset(), g_nextFlat.Reset();
}

int64_t XrDisplayPeriodNs() { return g_period.load(std::memory_order_relaxed); }
bool XrWantsFlat() { return g_running.load(); }
