#include "host/livery.h"
#include "hal/game_abi.h"
#include "presenter.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cwchar>
#include <utility>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <vector>
#include <thread>
#include <string>

#include <d3d12.h>
#include <dxgi1_6.h>

#include "tonemap.h"
#include <windows.h>
#include <windowsx.h>
#include <wrl/client.h>

#include "automation.h"
#include "events.h"
#include "log.h"
#include "png.h"
#include "precise_sleep.h"
#include "settings.h"
#include "hal/triple.h"
#include "xr.h"

#if GT4_SPECII
#define GT4_WINDOW_TITLE L"GT4 Spec II PC"
#else
#define GT4_WINDOW_TITLE L"GT4 PC"
#endif

using Microsoft::WRL::ComPtr;

namespace
{
constexpr UINT kBuffers = 3;

struct Presenter
{
    HWND window = nullptr;
    bool closed = false;
    bool fullscreen = false;
    RECT windowedRect{};
    UINT width = 0, height = 0;
    bool resizePending = false;
    bool tearing = false;

    ComPtr<IDXGIFactory6> factory;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGISwapChain3> swapChain;
    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    UINT rtvStride = 0;
    ComPtr<ID3D12Resource> backBuffers[kBuffers];
    // GT7 tone mapping (tonemap.h): the picture everything draws into, and what the swap chain holds
    bool final = false;           // tonemap or HDR on: the picture is drawn, the pass presents it
    bool hdr = false;             // the swap chain is HDR10 (R10G10B10A2, PQ, Rec.2020)
    float peakNits = 0;           // the display's peak (HDR)
    DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
    ComPtr<ID3D12Resource> picture;
    ComPtr<ID3D12CommandAllocator> allocators[kBuffers];
    // the pictures after one held back (PresenterHoldPresent) draw on the same back buffer: allocators
    // of their own, so the next one needs not wait for the GPU to finish the last
    static constexpr UINT kExtra = 6;
    ComPtr<ID3D12CommandAllocator> extra[kExtra];
    UINT64 extraFence[kExtra] = {};
    UINT extraNext = 0;
    ComPtr<ID3D12GraphicsCommandList> list; // the one being recorded: its allocator's own, as it may wait to be handed over
    ComPtr<ID3D12GraphicsCommandList> lists[kBuffers + kExtra];
    ComPtr<ID3D12Fence> fence;
    UINT64 fenceValues[kBuffers] = {};
    UINT64 nextFence = 1;
    HANDLE fenceEvent = nullptr;
    std::chrono::steady_clock::time_point nextFrame{};
    // GPU time of each picture: timestamps at the start and end of its command list, read back
    // when its buffer comes round again (PresenterGpuStats)
    ComPtr<ID3D12QueryHeap> times;
    ComPtr<ID3D12Resource> timesBack;
    const uint64_t* timesMapped = nullptr;
    bool timed[kBuffers + kExtra] = {};
    double tickMs = 0;
};

Presenter g_p;

// Mouse state for the pad, written by the window thread and read by the IOP pad service.
std::atomic<int> g_wheel[2]{};       // [0] vertical, [1] horizontal, in notches
std::atomic<unsigned> g_mouseButtons{};
std::atomic<unsigned> g_mouseRaw{}; // the buttons as they are, none swallowed (the livery editor)
// The cursor over the client area (physical pixels), bumped on every move, for the game's own pointer;
// and when the game last drew that pointer (GetTickCount64), to hide the Windows cursor meanwhile.
std::atomic<uint32_t> g_mouseXY{}, g_mouseMoves{};
std::atomic<uint64_t> g_gamePointerAt{};
std::atomic<uint64_t> g_raceMenuAt{}; // a race menu (pause, results) read the mouse lately
std::atomic<bool> g_raceMenuOver{};   // ...and the pointer is over one of its buttons
std::atomic<bool> g_mouseMode{}; // the mouse drives the menus (from a confirming click until a key or pad button)
// Switching to the mouse takes a click: a move while the controller or keyboard drives the menus only
// shows a toast asking for one (PresenterMouseToast), and that click presses nothing itself.
std::atomic<bool> g_swallowLeft{};      // the confirming click's left button, kept from the game until released
std::atomic<uint64_t> g_toastUntil{};   // the toast shows until then (GetTickCount64)
std::atomic<bool> g_anchorSet{};        // where the mouse was when the controller took over...
std::atomic<uint32_t> g_anchorXY{};     // ...so a twitch of a few pixels asks nothing
int g_wheelRest[2] = {};             // sub-notch remainder (high-resolution wheels)

void AddWheel(int axis, int delta)
{
    g_wheelRest[axis] += delta;
    const int notches = g_wheelRest[axis] / WHEEL_DELTA;
    g_wheelRest[axis] -= notches * WHEEL_DELTA;
    if (notches)
        g_wheel[axis] += notches;
}

const char* RemovedReasonText(HRESULT r)
{
    switch (r)
    {
    case DXGI_ERROR_DEVICE_HUNG: return "hung: the GPU took too long on a command and Windows reset the driver";
    case DXGI_ERROR_DEVICE_RESET: return "reset";
    case DXGI_ERROR_DEVICE_REMOVED: return "removed (a driver crash or update, or the GPU dropped off the bus)";
    case DXGI_ERROR_DRIVER_INTERNAL_ERROR: return "driver internal error";
    case DXGI_ERROR_INVALID_CALL: return "invalid call (a GPU page fault or a bad command)";
    default: return "unknown";
    }
}

UINT g_frameIndex = 0;
UINT64 g_pictures = 0;          // pictures drawn
UINT g_outOfOrder = 0;          // back buffers that did not follow the one before (PresenterBeginFrame)

// the draws of the pictures the GPU may still be at, in order (PresenterDraw)
constexpr UINT kDrawNotes = 16384;
struct DrawNote
{
    int line;
    uint32_t vertices, fbp, tbp, pipeline;
    uint16_t w, h;
};
struct DrawNotes
{
    UINT n = 0;
    DrawNote d[kDrawNotes];
};
DrawNotes g_drawNotes[kBuffers];
// After a hang (HungLately): the GPU writes the number of each draw as it begins and as it is done here, a pair for
// each back buffer's picture. Plain memory of ours lent to the GPU: it outlives the device. (DRED's breadcrumbs do
// the same, but a test can't make them: they are empty unless a driver really hung.)
volatile uint32_t* g_drawAt = nullptr;
ComPtr<ID3D12Resource> g_drawAtBuffer;
ComPtr<ID3D12GraphicsCommandList2> g_drawAtList;

void StartDrawMarks()
{
    ComPtr<ID3D12Device3> d3;
    ComPtr<ID3D12Heap> heap;
    void* mem = VirtualAlloc(nullptr, 65536, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem || FAILED(g_p.device.As(&d3)) || FAILED(g_p.list.As(&g_drawAtList)) || FAILED(d3->OpenExistingHeapFromAddress(mem, IID_PPV_ARGS(&heap))))
        return;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = 65536;
    rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
    if (FAILED(g_p.device->CreatePlacedResource(heap.Get(), 0, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_drawAtBuffer))))
        return;
    g_drawAt = static_cast<volatile uint32_t*>(mem);
    Log("presenter: the GPU hung here lately: its draws are noted for the log");
}
void MarkDraw(UINT value, bool done)
{
    const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER w{ g_drawAtBuffer->GetGPUVirtualAddress() + (g_frameIndex * 2 + done) * 4, value };
    const D3D12_WRITEBUFFERIMMEDIATE_MODE m = done ? D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT : D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_IN;
    g_drawAtList->WriteBufferImmediate(1, &w, &m);
}
// the pictures the GPU had not finished, and the draws it was at
void LogDraws()
{
    for (UINT k = 0; g_drawAt && k < kBuffers; k++)
    {
        const DrawNotes& f = g_drawNotes[k];
        const UINT begun = g_drawAt[k * 2], done = g_drawAt[k * 2 + 1];
        Log("presenter: picture in buffer %u: the GPU began %u of its %u draws and finished %u", k, begun, f.n, done);
        if (done >= f.n)
            continue;
        // (draws run side by side: the one that hung is the first unfinished, or one begun after it)
        for (UINT i = done > 3 ? done - 3 : 0; i < std::min({ f.n, kDrawNotes, std::max(begun, done) + 3, done + 24 }); i++)
        {
            const DrawNote& d = f.d[i];
            if (!d.vertices)
            {
                Log("presenter:   command %u%s: line %d (a copy, clear, barrier or native shape)", i + 1, i < done ? " (done)" : i < begun ? " (begun)" : "", d.line);
                continue;
            }
            Log("presenter:   draw %u%s: line %d, %u vertices, FBP %u, TBP %u, pipeline %08X, %ux%u", i + 1, i < done ? " (done)" : i < begun ? " (begun)" : "", d.line,
                d.vertices, d.fbp, d.tbp, d.pipeline, d.w, d.h);
        }
    }
}

// What DRED kept: the GPU page fault's address and, with GT4_DRED=1 (auto-breadcrumbs), the
// command lists the GPU had not finished.
void LogDred()
{
    ComPtr<ID3D12DeviceRemovedExtendedData1> dred;
    if (!g_p.device || FAILED(g_p.device.As(&dred)))
        return;
    D3D12_DRED_PAGE_FAULT_OUTPUT1 pf{};
    if (SUCCEEDED(dred->GetPageFaultAllocationOutput1(&pf)) && pf.PageFaultVA)
    {
        int live = 0, freed = 0;
        for (auto* n = pf.pHeadExistingAllocationNode; n; n = n->pNext)
            live++;
        for (auto* n = pf.pHeadRecentFreedAllocationNode; n; n = n->pNext)
            freed++;
        Log("presenter: GPU page fault at %016llX (%d live and %d recently freed allocations there)", (unsigned long long)pf.PageFaultVA, live, freed);
    }
    D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 bc{};
    if (SUCCEEDED(dred->GetAutoBreadcrumbsOutput1(&bc)))
    {
        int shown = 0;
        for (auto* n = bc.pHeadAutoBreadcrumbNode; n && shown < 8; n = n->pNext)
        {
            const UINT done = n->pLastBreadcrumbValue ? *n->pLastBreadcrumbValue : 0;
            if (done >= n->BreadcrumbCount)
                continue;
            shown++;
            Log("presenter: unfinished command list: %u of %u operations done, next op %d", done, n->BreadcrumbCount, n->pCommandHistory ? int(n->pCommandHistory[done]) : -1);
        }
    }
}

// gt4_gpu_hang, beside the exe: the GPU hung here in the last two weeks, so this run has the GPU note its
// draws (StartDrawMarks) and a second hang's log names those it was at.
std::wstring HangMarkPath()
{
    wchar_t path[MAX_PATH];
    std::wstring w(path, GetModuleFileNameW(nullptr, path, MAX_PATH));
    return w.substr(0, w.find_last_of(L"\\/") + 1) + L"gt4_gpu_hang";
}
bool HungLately()
{
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(HangMarkPath().c_str(), GetFileExInfoStandard, &a))
        return false;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    const auto t = [](const FILETIME& f) { return int64_t(uint64_t(f.dwHighDateTime) << 32 | f.dwLowDateTime); };
    return t(now) - t(a.ftLastWriteTime) < 14 * 86400 * 10'000'000LL;
}
void MarkHang()
{
    const HANDLE f = CreateFileW(HangMarkPath().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE)
        CloseHandle(f);
}
}

// The video memory the system gives the game and what it uses (the local segment: the card's own)
void PresenterLogVideoMemory()
{
    if (!g_p.factory || !g_p.device)
        return;
    ComPtr<IDXGIAdapter3> adapter;
    if (FAILED(g_p.factory->EnumAdapterByLuid(g_p.device->GetAdapterLuid(), IID_PPV_ARGS(&adapter))))
        return;
    DXGI_QUERY_VIDEO_MEMORY_INFO local{}, shared{};
    adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local);
    adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &shared);
    Log("presenter: video memory %llu MB in use of a %llu MB budget (shared memory %llu of %llu MB)", (unsigned long long)(local.CurrentUsage >> 20),
        (unsigned long long)(local.Budget >> 20), (unsigned long long)(shared.CurrentUsage >> 20), (unsigned long long)(shared.Budget >> 20));
}

unsigned long long PresenterVideoMemoryBudget()
{
    if (!g_p.factory || !g_p.device)
        return 0;
    ComPtr<IDXGIAdapter3> adapter;
    if (FAILED(g_p.factory->EnumAdapterByLuid(g_p.device->GetAdapterLuid(), IID_PPV_ARGS(&adapter))))
        return 0;
    DXGI_QUERY_VIDEO_MEMORY_INFO local{};
    if (FAILED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local)))
        return 0;
    return local.Budget;
}

// A D3D12 call failed: says whether the device was lost (and why) or memory ran out, then stops.
// 887A0005 (device removed) used to read "no video memory": players at high render scales were
// told to lower the scale when the driver had been reset under the game.
void PresenterGpuFailure(const char* what, long hr)
{
    const HRESULT reason = g_p.device ? g_p.device->GetDeviceRemovedReason() : S_OK;
    PresenterLogVideoMemory();
    if (reason != S_OK || hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG)
    {
        Log("presenter: the GPU device was lost while %s (%08lX): %08lX, %s", what, (unsigned long)hr, (unsigned long)reason, RemovedReasonText(reason));
        Log("presenter: %llu pictures drawn, %u back buffers out of order", (unsigned long long)g_pictures, g_outOfOrder);
        LogDred();
        LogDraws();
        MarkHang();
        Fatal("the graphics driver stopped responding (%08lX, %s). A lower render_scale or an updated graphics driver may help", (unsigned long)reason,
              RemovedReasonText(reason));
    }
    if (hr == E_OUTOFMEMORY || hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE)
        Fatal("no video memory while %s (%08lX); a lower render_scale in gt4.ini may fit", what, (unsigned long)hr);
    Fatal("presenter: %s failed (%08lX)", what, (unsigned long)hr);
}

namespace
{
void Check(HRESULT hr, const char* what)
{
    if (FAILED(hr))
        PresenterGpuFailure(what, hr);
}

// Present, on a thread of its own when vsync is off. The call holds its caller until the GPU is nearly through
// with what was queued (the AMD driver's does), and the next picture's commands were written only then: the GPU
// stood idle for that long each picture, a fifth of the time in a race at render scale 4. Now they are written
// meanwhile, and queued as soon as the call is back: never sooner, as the next back buffer is free only then.
// With vsync on the presents wait for the screen: those stay on the caller's thread, or pictures would queue up.
// GT4_PRESENT_THREAD=0: always there.
//
// The command lists go to the queue on the same thread, in order: handed over by the recorder they waited in the driver
// for a Present still running (the pictures of a triple screen's first two views are not presented, and were
// handed over meanwhile: a quarter of the recorder's time at render scale 4). GT4_SUBMIT_THREAD=0: by the recorder.
struct QueueOp { ID3D12CommandList* list; UINT64 signal; bool present; UINT flags; };
std::mutex g_presentMutex;
std::condition_variable g_presentWake, g_presentDone;
std::deque<QueueOp> g_queueOps;  // (the one being done is still in)
unsigned g_presentsLeft = 0;
void PresentThread()
{
    std::unique_lock lock(g_presentMutex);
    for (;;)
    {
        g_presentWake.wait(lock, [] { return !g_queueOps.empty(); });
        const QueueOp op = g_queueOps.front();
        lock.unlock();
        if (op.list)
            g_p.queue->ExecuteCommandLists(1, &op.list);
        if (op.signal)
            g_p.queue->Signal(g_p.fence.Get(), op.signal);
        if (op.present)
            if (const HRESULT hr = g_p.swapChain->Present(0, op.flags); hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
                PresenterGpuFailure("presenting a picture", hr);
        lock.lock();
        g_queueOps.pop_front();
        if (op.present)
            g_presentsLeft--;
        g_presentDone.notify_all();
    }
}
bool PresentRunning()
{
    std::lock_guard lock(g_presentMutex);
    return g_presentsLeft != 0;
}
// Until fewer than `most` presents are still to come back. (With the lists handed over in order on the presents' thread one
// may wait while the next picture is written: its list goes to the queue only after that present. GT4_PRESENTS)
void PresentWait(unsigned most)
{
    std::unique_lock lock(g_presentMutex);
    g_presentDone.wait(lock, [most] { return g_presentsLeft < most; });
}
void QueueDrain() // until everything handed over is on the queue
{
    std::unique_lock lock(g_presentMutex);
    g_presentDone.wait(lock, [] { return g_queueOps.empty(); });
}
void QueuePush(const QueueOp& op)
{
    static const bool started = (std::thread([] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL); PresentThread(); }).detach(), true);
    (void)started;
    std::lock_guard lock(g_presentMutex);
    g_queueOps.push_back(op), g_presentsLeft += op.present;
    g_presentWake.notify_one();
}
void PresentStart(UINT flags) { QueuePush({ nullptr, 0, true, flags }); }
bool SubmitApart()
{
    static const bool on = !getenv("GT4_SUBMIT_THREAD") || atoi(getenv("GT4_SUBMIT_THREAD")) != 0;
    return on;
}

void WaitIdle()
{
    if (!g_p.queue)
        return;
    QueueDrain();
    const UINT64 v = g_p.nextFence++;
    g_p.queue->Signal(g_p.fence.Get(), v);
    if (g_p.fence->GetCompletedValue() < v)
    {
        g_p.fence->SetEventOnCompletion(v, g_p.fenceEvent);
        WaitForSingleObject(g_p.fenceEvent, INFINITE);
    }
}

void CreateTargets()
{
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_p.rtvHeap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < kBuffers; i++)
    {
        Check(g_p.swapChain->GetBuffer(i, IID_PPV_ARGS(&g_p.backBuffers[i])), "GetBuffer");
        g_p.device->CreateRenderTargetView(g_p.backBuffers[i].Get(), nullptr, rtv);
        rtv.ptr += g_p.rtvStride;
    }
    // the picture (tone mapping): 8-bit as the swap chain was, kept in RENDER_TARGET between pictures
    g_p.picture.Reset();
    if (g_p.final)
    {
        D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_DEFAULT };
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = g_p.width, rd.Height = g_p.height, rd.DepthOrArraySize = 1, rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        rd.SampleDesc.Count = 1;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_CLEAR_VALUE cv{ DXGI_FORMAT_R8G8B8A8_UNORM, { 0, 0, 0, 1 } };
        Check(g_p.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_RENDER_TARGET, &cv, IID_PPV_ARGS(&g_p.picture)),
            "picture");
        g_p.device->CreateRenderTargetView(g_p.picture.Get(), nullptr, rtv); // (the heap's slot after the back buffers')
    }
}

// HDR10 out (gt4.ini hdr): when the display the window is on is in Windows' HDR mode, the swap chain
// becomes R10G10B10A2 in the PQ / Rec.2020 colour space and the display's peak is read (hdr_peak
// overrides it). Else SDR, said in the log.
void SetupHdr()
{
    const Settings& s = GetSettings();
    g_p.final = s.tonemap || s.hdr;
    g_p.hdr = false;
    g_p.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (!s.hdr)
        return;
    ComPtr<IDXGIOutput> out;
    ComPtr<IDXGIOutput6> out6;
    DXGI_OUTPUT_DESC1 d{};
    if (FAILED(g_p.swapChain->GetContainingOutput(&out)) || FAILED(out.As(&out6)) || FAILED(out6->GetDesc1(&d)))
    {
        Log("presenter: HDR: the display could not be asked: SDR");
        return;
    }
    if (d.ColorSpace != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
    {
        Log("presenter: HDR: the display is not in HDR mode (turn on Use HDR in Windows' display settings): SDR with GT7 tone mapping");
        return;
    }
    UINT support = 0;
    g_p.format = DXGI_FORMAT_R10G10B10A2_UNORM;
    for (auto& b : g_p.backBuffers)
        b.Reset();
    if (FAILED(g_p.swapChain->ResizeBuffers(kBuffers, g_p.width, g_p.height, g_p.format, g_p.tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0)) ||
        FAILED(g_p.swapChain->CheckColorSpaceSupport(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, &support)) ||
        !(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) || FAILED(g_p.swapChain->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)))
    {
        Log("presenter: HDR: the swap chain would not take HDR10: SDR");
        g_p.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        g_p.swapChain->ResizeBuffers(kBuffers, g_p.width, g_p.height, g_p.format, g_p.tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
        return;
    }
    g_p.hdr = true;
    g_p.peakNits = s.hdrPeak > 0 ? s.hdrPeak : d.MaxLuminance > 100 ? d.MaxLuminance : 1000.0f;
    Log("presenter: HDR10 on: the display's peak %.0f nits (Windows says %.0f, max full frame %.0f), highlights %.1f, paper white %.0f nits", g_p.peakNits, d.MaxLuminance,
        d.MaxFullFrameLuminance, s.hdrHighlights, s.hdrPaperWhite);
}

void Resize(UINT w, UINT h)
{
    if (!g_p.swapChain || w == 0 || h == 0 || (w == g_p.width && h == g_p.height))
        return;
    WaitIdle();
    for (auto& b : g_p.backBuffers)
        b.Reset();
    Check(g_p.swapChain->ResizeBuffers(kBuffers, w, h, g_p.format, g_p.tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0),
        "ResizeBuffers");
    Event("window", "%ux%u%s", w, h, g_p.fullscreen ? ", fullscreen" : "");
    g_p.width = w, g_p.height = h;
    CreateTargets();
    Log("presenter: output %ux%u (%.3f:1)", w, h, double(w) / double(h));
}

// Triple screen (src/hal/triple.h) on three separate monitors: the row of monitors beside this one, at
// its height (an AMD Eyefinity or NVIDIA Surround group is one monitor already)
BOOL CALLBACK AddMonitor(HMONITOR, HDC, LPRECT r, LPARAM list)
{
    reinterpret_cast<std::vector<RECT>*>(list)->push_back(*r);
    return TRUE;
}
RECT MonitorRow(RECT row)
{
    std::vector<RECT> all;
    EnumDisplayMonitors(nullptr, nullptr, AddMonitor, LPARAM(&all));
    for (bool grew = true; grew;)
    {
        grew = false;
        for (const RECT& m : all)
            if (m.top == row.top && m.bottom == row.bottom && (m.right == row.left || m.left == row.right))
            {
                row.left = std::min(row.left, m.left), row.right = std::max(row.right, m.right);
                grew = true;
            }
    }
    Log("presenter: triple screen: fullscreen over %ldx%ld at %ld,%ld", row.right - row.left, row.bottom - row.top, row.left, row.top);
    return row;
}

// Borderless fullscreen over the window's current monitor (Alt+Enter toggles). No exclusive mode:
// flip-model swap chains get independent flip in a borderless window anyway.
void SetFullscreen(bool on)
{
    if (on == g_p.fullscreen)
        return;
    g_p.fullscreen = on;
    const LONG shown = getenv("GT4_HIDDEN") ? 0 : WS_VISIBLE; // hidden runs stay hidden (a user ini with fullscreen = true showed them)
    if (on)
    {
        GetWindowRect(g_p.window, &g_p.windowedRect);
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfoW(MonitorFromWindow(g_p.window, MONITOR_DEFAULTTONEAREST), &mi);
        RECT r = mi.rcMonitor;
        if (GetSettings().triple.on)
            r = MonitorRow(r);
        SetWindowLongW(g_p.window, GWL_STYLE, WS_POPUP | shown);
        SetWindowPos(g_p.window, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    }
    else
    {
        SetWindowLongW(g_p.window, GWL_STYLE, WS_OVERLAPPEDWINDOW | shown);
        const RECT& r = g_p.windowedRect;
        SetWindowPos(g_p.window, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOOWNERZORDER);
    }
}

static std::atomic<unsigned> g_captures{ 0 }; // F9 presses (PresenterTakeCapture)

LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_CLOSE:
        g_p.closed = true;
        return 0;
    case WM_SIZE:
        g_p.resizePending = true;
        return 0;
    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN && (lp & (1 << 29)))
        {
            SetFullscreen(!g_p.fullscreen);
            return 0;
        }
        break;
    case WM_APP + 1: // PresenterEndFrame's FPS count (posted, since presenting runs on another thread)
    {
        wchar_t title[64];
        swprintf(title, 64, GT4_WINDOW_TITLE L" - %u fps", unsigned(wp));
        SetWindowTextW(hwnd, title);
        return 0;
    }
    case WM_APP + 2: // PresenterSetFullscreen
        SetFullscreen(wp != 0);
        return 0;
    case WM_SYSCHAR:
        if (wp == VK_RETURN)
            return 0; // no beep on Alt+Enter
        break;
    case WM_GETMINMAXINFO:
        // a test run's window (GT4_RESOLUTION) may be larger than the desktop: a 7680x1440 triple on one screen
        if (getenv("GT4_RESOLUTION"))
        {
            DefWindowProcW(hwnd, msg, wp, lp);
            MINMAXINFO* mm = reinterpret_cast<MINMAXINFO*>(lp);
            mm->ptMaxTrackSize = { 16384, 8192 };
            return 0;
        }
        break;
    case WM_KEYDOWN:
        if (wp == VK_F5 && !(lp & (1 << 30)) && !OldRenderer()) // the scene's lines: 2, 1.5, 1 in turn, kept in gt4.ini
        {
            float& v = GetSettings().sceneLines;
            v = v > 1.75f ? 1.5f : v > 1.25f ? 1.0f : 2.0f;
            Log("settings: scene lines %.1f (F5)", v);
            SaveSceneLines();
        }
        if (wp == VK_F6 && !(lp & (1 << 30)) && !OldRenderer()) // sharper textures on and off, kept in gt4.ini
        {
            GetSettings().sharpTextures = !GetSettings().sharpTextures;
            Log("settings: sharp textures %s (F6)", GetSettings().sharpTextures ? "on" : "off");
            SaveSharpTextures();
        }
        if (wp == VK_F9 && !(lp & (1 << 30))) // (not a repeat)
        {
            g_captures++;
            return 0;
        }
        break;
    case WM_MOUSEMOVE:
    {
        const uint32_t xy = (uint32_t(uint16_t(GET_Y_LPARAM(lp))) << 16) | uint16_t(GET_X_LPARAM(lp));
        g_mouseXY = xy;
        if (livery::EditorOpen()) // (the livery editor has the mouse: the game's pointer stays)
            return 0;
        if (g_mouseMode)
            g_mouseMoves++;
        else if (!g_anchorSet.exchange(true))
            g_anchorXY = xy;
        else
        {
            const uint32_t a = g_anchorXY;
            const int dx = int16_t(xy & 0xFFFF) - int16_t(a & 0xFFFF), dy = int16_t(xy >> 16) - int16_t(a >> 16);
            if (std::abs(dx) + std::abs(dy) >= 8)
                g_toastUntil = GetTickCount64() + 2500, g_anchorXY = xy; // (and again only after as big a move)
        }
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && PresenterGamePointerShown())
        {
            SetCursor(nullptr); // the game draws its own arrow
            return TRUE;
        }
        break;
    case WM_MOUSEACTIVATE:
        return MA_ACTIVATEANDEAT; // the click that focuses the window is not a button press
    case WM_MOUSEWHEEL:
        AddWheel((GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) ? 1 : 0, (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) ? -GET_WHEEL_DELTA_WPARAM(wp) : GET_WHEEL_DELTA_WPARAM(wp));
        return 0;
    case WM_MOUSEHWHEEL:
        AddWheel(1, GET_WHEEL_DELTA_WPARAM(wp));
        return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
        SetCapture(hwnd);
        if (livery::EditorOpen())
        {
            g_mouseRaw = ((wp & MK_LBUTTON) ? 1u : 0u) | ((wp & MK_RBUTTON) ? 2u : 0u) | ((wp & MK_MBUTTON) ? 4u : 0u);
            return 0;
        }
        if (msg == WM_LBUTTONDOWN && !g_mouseMode)
        {
            // the click that hands the menus to the mouse: the pointer goes where the mouse is (g_mouseXY,
            // kept from its moves), nothing is pressed
            g_mouseMoves++;
            g_mouseMode = true;
            g_swallowLeft = true;
            g_toastUntil = 0;
            Log("presenter: a click hands the menus to the mouse");
        }
        [[fallthrough]];
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_MBUTTONUP:
    {
        unsigned held = ((wp & MK_LBUTTON) ? 1u : 0u) | ((wp & MK_RBUTTON) ? 2u : 0u) | ((wp & MK_MBUTTON) ? 4u : 0u);
        g_mouseRaw = held;
        if (livery::EditorOpen()) // (the livery editor has the mouse: the game sees no button)
        {
            g_mouseButtons = 0;
            if (!held)
                ReleaseCapture();
            return 0;
        }
        if (g_swallowLeft)
        {
            if (!(held & 1))
                g_swallowLeft = false;
            held &= ~1u;
        }
        g_mouseButtons = held;
        if (!(((wp & MK_LBUTTON) ? 1u : 0u) | ((wp & MK_RBUTTON) ? 2u : 0u) | ((wp & MK_MBUTTON) ? 4u : 0u)))
            ReleaseCapture();
        return 0;
    }
    case WM_KILLFOCUS:
    case WM_CAPTURECHANGED:
        if (msg == WM_KILLFOCUS || HWND(lp) != hwnd)
            g_mouseButtons = 0, g_mouseRaw = 0;
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void ClearRect(D3D12_CPU_DESCRIPTOR_HANDLE rtv, LONG x, LONG y, LONG w, LONG h, float r, float g, float b)
{
    const float color[4] = { r, g, b, 1.0f };
    const D3D12_RECT rect{ x, y, x + w, y + h };
    g_p.list->ClearRenderTargetView(rtv, color, 1, &rect);
}
}

bool PresenterIsFullscreen() { return g_p.fullscreen; }
void PresenterSetFullscreen(bool on) { PostMessageW(g_p.window, WM_APP + 2, on, 0); } // (the window's own thread moves it)

bool PresenterInit()
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const Settings& s = GetSettings();

    WNDCLASSEXW wc{ sizeof wc };
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"gt4port";
    wc.hbrBackground = HBRUSH(GetStockObject(BLACK_BRUSH));
    // GT4's save icon (assets/gt4.ico, resource 1 in src/gt4pc.rc.in), at the title bar's and the taskbar's sizes
    wc.hIcon = HICON(LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
    wc.hIconSm = HICON(LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    RegisterClassExW(&wc);

    RECT r{ 0, 0, LONG(s.width), LONG(s.height) };
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForSystem());
    // GT4_HIDDEN=1: render and screenshot as usual, but never show the window (scripted runs)
    g_p.window = CreateWindowExW(0, wc.lpszClassName, GT4_WINDOW_TITLE, WS_OVERLAPPEDWINDOW | (getenv("GT4_HIDDEN") ? 0 : WS_VISIBLE), CW_USEDEFAULT, CW_USEDEFAULT,
        r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_p.window)
        Fatal("presenter: CreateWindow failed (%lu)", GetLastError());

    if (getenv("GT4_D3D12_DEBUG"))
    {
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
        {
            debug->EnableDebugLayer();
            ComPtr<ID3D12Debug1> gpu; // GT4_D3D12_DEBUG=2: GPU-based validation too (very slow: states and descriptors as the GPU reads them)
            const bool gbv = atoi(getenv("GT4_D3D12_DEBUG")) == 2 && SUCCEEDED(debug.As(&gpu));
            if (gbv)
                gpu->SetEnableGPUBasedValidation(TRUE);
            Log("presenter: D3D12 debug layer on%s", gbv ? ", with GPU-based validation" : "");
        }
    }
    Check(CreateDXGIFactory2(0, IID_PPV_ARGS(&g_p.factory)), "CreateDXGIFactory2");
    // 12_0 where there is one; the renderer needs nothing above 11_0, which is all some D3D12
    // translations give (VKD3D-Proton on a software Vulkan device, under Wine)
    // DRED: after a device loss the log gets the GPU page fault's address, and with GT4_DRED=1
    // the unfinished command lists (auto-breadcrumbs cost a little on every command list)
    {
        ComPtr<ID3D12DeviceRemovedExtendedDataSettings> dred;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dred))))
        {
            dred->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
            if (getenv("GT4_DRED"))
                dred->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
        }
    }
    // GT4_WARP=1: the software renderer (with GT4_D3D12_DEBUG=1: looking for a misuse without the GPU)
    if (ComPtr<IDXGIAdapter> warp; getenv("GT4_WARP") && SUCCEEDED(g_p.factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))))
        Log("presenter: WARP, the software renderer: %08lX", (unsigned long)D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&g_p.device)));
    if (!g_p.device && FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&g_p.device))))
    {
        Check(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&g_p.device)), "D3D12CreateDevice");
        Log("presenter: D3D12 device at feature level 11_0");
    }
    if (getenv("GT4_D3D12_DEBUG")) // the debug layer's messages into the log (they go to a debugger otherwise)
    {
        ComPtr<ID3D12InfoQueue1> q;
        DWORD cookie = 0;
        if (SUCCEEDED(g_p.device.As(&q)))
            q->RegisterMessageCallback([](D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY sev, D3D12_MESSAGE_ID id, LPCSTR text, void*) {
                static int n = 0;
                if (sev <= D3D12_MESSAGE_SEVERITY_WARNING && n++ < 200)
                    Log("d3d12 %s %d: %s", sev <= D3D12_MESSAGE_SEVERITY_ERROR ? "error" : "warning", int(id), text);
            }, D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr, &cookie);
        Log("presenter: debug messages to the log %s", cookie ? "on" : "unavailable");
    }
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    Check(g_p.device->CreateCommandQueue(&qd, IID_PPV_ARGS(&g_p.queue)), "CreateCommandQueue");

    BOOL tearing = FALSE;
    g_p.factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing));
    g_p.tearing = tearing != FALSE;

    RECT client{};
    GetClientRect(g_p.window, &client);
    g_p.width = UINT(client.right), g_p.height = UINT(client.bottom);
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = g_p.width;
    sd.Height = g_p.height;
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = kBuffers;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = g_p.tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    ComPtr<IDXGISwapChain1> sc1;
    Check(g_p.factory->CreateSwapChainForHwnd(g_p.queue.Get(), g_p.window, &sd, nullptr, nullptr, &sc1), "CreateSwapChainForHwnd");
    g_p.factory->MakeWindowAssociation(g_p.window, DXGI_MWA_NO_ALT_ENTER); // we handle Alt+Enter
    Check(sc1.As(&g_p.swapChain), "IDXGISwapChain3");

    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hd.NumDescriptors = kBuffers + 1; // (and the picture's, tone mapping)
    Check(g_p.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_p.rtvHeap)), "CreateDescriptorHeap");
    g_p.rtvStride = g_p.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    SetupHdr();
    CreateTargets();
    if (g_p.final)
        Log("presenter: GT7 tone mapping on (%s), exposure %.2f, highlights %.2f, vibrance %.2f, wide gamut %.2f", g_p.hdr ? "HDR10" : "SDR",
            s.tonemapExposure, g_p.hdr ? s.hdrHighlights : s.tonemapHighlights, s.vibrance, g_p.hdr ? s.wideGamut : 0.0f);
    for (auto& a : g_p.extra)
        Check(g_p.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)), "CreateCommandAllocator");
    for (auto& a : g_p.allocators)
        Check(g_p.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)), "CreateCommandAllocator");
    Check(g_p.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_p.allocators[0].Get(), nullptr, IID_PPV_ARGS(&g_p.list)),
        "CreateCommandList");
    if (HungLately() || getenv("GT4_DRAW_MARKS"))
        StartDrawMarks();
    g_p.list->Close();
    Check(g_p.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_p.fence)), "CreateFence");
    g_p.fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    if (s.fullscreen)
        SetFullscreen(true);
    Log("presenter: D3D12 up, output %ux%u, tearing %s", g_p.width, g_p.height, g_p.tearing ? "supported" : "not supported");
    g_p.nextFrame = std::chrono::steady_clock::now();
    return true;
}

bool PresenterPump()
{
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_p.resizePending)
    {
        g_p.resizePending = false;
        RECT client{};
        GetClientRect(g_p.window, &client);
        Resize(UINT(client.right), UINT(client.bottom));
    }
    return !g_p.closed;
}

void PresenterOutputSize(uint32_t& width, uint32_t& height) { width = g_p.width, height = g_p.height; }
int PresenterTakeWheel(bool horizontal) { return g_wheel[horizontal ? 1 : 0].exchange(0); }
void* PresenterWindow() { return g_p.window; }
extern "C" void GT4_GAME_ABI gt4_quit_game() { PostMessageW(g_p.window, WM_CLOSE, 0, 0); } // the title menu's Quit: as the window's close button
bool PresenterTakeCapture() { return g_captures.exchange(0) != 0; }
unsigned PresenterMouseRaw() { return g_mouseRaw; }
bool PresenterMousePicture(float& u, float& v)
{
    if (!g_p.width || !g_p.height)
        return false;
    const uint32_t xy = g_mouseXY;
    uint32_t px, py, pw, ph;
    GetSettings().PictureRect(g_p.width, g_p.height, px, py, pw, ph);
    if (!pw || !ph)
        return false;
    u = (float(int16_t(xy & 0xFFFF)) - float(px) + 0.5f) / float(pw), v = (float(int16_t(xy >> 16)) - float(py) + 0.5f) / float(ph);
    return true;
}
unsigned PresenterMouseButtons()
{
    bool a = false; float u = 0, v = 0; uint32_t seq = 0; unsigned btn = 0;
    if (host::AutomationMouseOverride(a, u, v, seq, btn))
        return btn;
    return g_mouseButtons;
}

extern "C" int GT4_GAME_ABI gt4_mouse_moved(float* u, float* v)
{
    static uint32_t autoSeen = 0;
    bool a = false; float au = 0, av = 0; uint32_t aseq = 0; unsigned abtn = 0;
    if (host::AutomationMouseOverride(a, au, av, aseq, abtn))
    {
        if (aseq == autoSeen) return 0;
        autoSeen = aseq;
        *u = au;
        *v = av;
        return 1;
    }
    static uint32_t seen = 0;
    const uint32_t moves = g_mouseMoves;
    if (moves == seen || !g_p.width || !g_p.height)
        return 0;
    seen = moves;
    const uint32_t xy = g_mouseXY;
    uint32_t px, py, pw, ph;
    GetSettings().PictureRect(g_p.width, g_p.height, px, py, pw, ph);
    if (!pw || !ph)
        return 0;
    *u = std::clamp((float(int16_t(xy & 0xFFFF)) - float(px) + 0.5f) / float(pw), 0.0f, 1.0f);
    *v = std::clamp((float(int16_t(xy >> 16)) - float(py) + 0.5f) / float(ph), 0.0f, 1.0f);
    return 1;
}

extern "C" void GT4_GAME_ABI gt4_mouse_pointer_shown()
{
    g_gamePointerAt = GetTickCount64();
}

void PresenterKeyInput()
{
    if (g_mouseMode.exchange(false))
    {
        g_anchorSet = false; // (the next move starts from where the mouse is now)
        Log("presenter: a key or pad button hands the menus back from the mouse");
    }
}
bool DrivingNow(); // (hal/iop_pad.cpp: a race is being driven: no menus to hand to the mouse)
bool PresenterMouseToast() { return !g_mouseMode && GetTickCount64() < g_toastUntil && !DrivingNow(); }
extern "C" int GT4_GAME_ABI gt4_mouse_mode()
{
    bool a = false; float u = 0, v = 0; uint32_t seq = 0; unsigned btn = 0;
    if (host::AutomationMouseOverride(a, u, v, seq, btn)) return 1;
    return g_mouseMode ? 1 : 0;
}
// The pointer shows on every screen while the mouse is in use (from a confirming click until a key is pressed).
extern "C" int GT4_GAME_ABI gt4_mouse_pointer_wanted()
{
    bool a = false; float u = 0, v = 0; uint32_t seq = 0; unsigned btn = 0;
    if (host::AutomationMouseOverride(a, u, v, seq, btn)) return 1;
    return g_mouseMode ? 1 : 0;
}

// A race menu draws no pointer of its own: the Windows arrow shows there even while the menu UI
// behind the race (GT Mode) says it draws one.
static bool RaceMenuActive() { return GetTickCount64() - g_raceMenuAt < 250; }
bool PresenterGamePointerShown() { return GetTickCount64() - g_gamePointerAt < 250 && !RaceMenuActive(); }
bool PresenterRaceMenuClick() { return !RaceMenuActive() || !g_mouseMode || g_raceMenuOver; }
bool PresenterRaceMenuUp() { return RaceMenuActive(); }

// The race menus' navigator (src/game/override/race/unit_003EB740/func_003EBF40.cpp), every step
// while one is up: the pointer in 640x480 menu space when the mouse is in use (mouse mode), and
// whether it is over a button (a left click is Cross only then).
extern "C" int GT4_GAME_ABI gt4_race_menu_mouse(float* x, float* y)
{
    g_raceMenuAt = GetTickCount64();
    bool a = false; float au = 0, av = 0; uint32_t aseq = 0; unsigned abtn = 0;
    if (host::AutomationMouseOverride(a, au, av, aseq, abtn))
    {
        *x = au * 640.0f;
        *y = av * 480.0f;
        return 1;
    }
    if (!g_mouseMode || !g_p.width || !g_p.height)
        return 0;
    const uint32_t xy = g_mouseXY;
    uint32_t px, py, pw, ph;
    GetSettings().PictureRect(g_p.width, g_p.height, px, py, pw, ph);
    if (!pw || !ph)
        return 0;
    *x = (float(int16_t(xy & 0xFFFF)) - float(px) + 0.5f) * 640.0f / float(pw);
    *y = (float(int16_t(xy >> 16)) - float(py) + 0.5f) * 480.0f / float(ph);
    return 1;
}
extern "C" void GT4_GAME_ABI gt4_race_menu_over(int over) { g_raceMenuOver = over != 0; }

// The left button for the UI's own mouse events while it shows its pointer (the right and middle
// buttons stay pad buttons, hal/iop_pad.cpp)
std::atomic<bool> g_nativeClick{};

extern "C" int GT4_GAME_ABI gt4_mouse_left_held()
{
    bool a = false; float u = 0, v = 0; uint32_t seq = 0; unsigned btn = 0;
    if (host::AutomationMouseOverride(a, u, v, seq, btn))
        return int(btn & 1);
    return int(g_mouseButtons & 1);
}

// Whether the widget under the pointer takes the left button as the UI's mouse button
// (src/game/runtime/input_natives.c); otherwise a click is a Cross tap.
extern "C" void GT4_GAME_ABI gt4_mouse_native_click(int native)
{
    g_nativeClick = native != 0;
}

extern "C" int GT4_GAME_ABI gt4_mouse_ui_buttons()
{
    if (!PresenterGamePointerShown())
        return -1;
    static bool native = false; // decided when the button goes down, kept while held (drags)
    const bool held = (PresenterMouseButtons() & 1) != 0;
    static bool wasHeld = false;
    if (held && !wasHeld)
        native = g_nativeClick;
    wasHeld = held;
    return held && native ? 1 : 0;
}

namespace
{
D3D12_RESOURCE_BARRIER g_backBarrier{};
}

static unsigned SimRefresh();
static int64_t g_pacedNs = 0;
int64_t PresenterPacedNs() { return g_pacedNs; }
// whether presents wait for the screen's refresh: vsync on a showing window, or GT4_SIM_REFRESH
static bool Paced() { return (GetSettings().vsync && IsWindowVisible(g_p.window) && !IsIconic(g_p.window)) || SimRefresh(); }
// the time from t0 to now, counted as waiting on the screen when presents are paced
static void NotePaced(std::chrono::steady_clock::time_point t0)
{
    if (Paced())
        g_pacedNs += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
}

// GPU time per picture, summed until PresenterGpuStats takes it
static double g_gpuMsSum = 0, g_gpuMsMax = 0, g_waitMsSum = 0;
static unsigned g_gpuN = 0;
static double g_frameWaitMs = 0; // this frame's wait for its back buffer
static std::atomic<double> g_liveFps{ 0.0 };
static double g_lastGpuMs = 0;
// every picture's GPU time and count so far (PresenterGpuBusy: the high frame rate loop's load)
static std::atomic<uint64_t> g_gpuBusyUs{ 0 }, g_gpuShown{ 0 };
static std::atomic<uint64_t> g_signalled{ 0 }; // the last present's fence value (PresenterGpuPending)
static std::atomic<bool> g_gpuWaited{ false };  // the last frame's back buffer was still the GPU's (PresenterGpuBound)

// GT4_GPU_SECTIONS=1 (with GT4_PROF): timestamps at PresenterGpuMark(tag) calls, the time to the
// next mark summed by tag and logged with the gpu line (PresenterGpuSectionsLog)
constexpr UINT kMarks = 4096;
static const bool g_sections = getenv("GT4_GPU_SECTIONS") != nullptr;
static ComPtr<ID3D12QueryHeap> g_marks;
static ComPtr<ID3D12Resource> g_marksBack;
static const uint64_t* g_marksMapped = nullptr;
constexpr UINT kTimed = kBuffers + Presenter::kExtra; // (each allocator's pictures, the held ones' too)
static uint32_t g_markTag[kTimed][kMarks];
static UINT g_markN[kTimed], g_markDone[kTimed];
static struct SectionSum { uint32_t tag; double ms; unsigned n; } g_sectionSum[256];
static UINT g_sectionCount = 0;
static unsigned g_sectionPictures = 0;

// the time between presents (GT4_PROF: PresenterPaceLog), 0.1 ms bins up to 25 ms
static unsigned g_gapBins[251];
static void NotePresentGap(std::chrono::steady_clock::time_point t)
{
    static std::chrono::steady_clock::time_point last{};
    if (last.time_since_epoch().count())
    {
        const double ms = std::chrono::duration<double, std::milli>(t - last).count();
        g_gapBins[std::min(250, int(ms * 10.0))]++;
    }
    last = t;
}

char g_phasePicture[512]; // (GT4_HITCH: this picture's phases so far, for its hitch line)
void PhaseMark(const char* name)
{
    static const bool on = getenv("GT4_PROF") != nullptr, hitch = getenv("GT4_HITCH") != nullptr;
    if (!on && !hitch)
        return;
    if (hitch)
    {
        static auto prev = std::chrono::steady_clock::now();
        const auto t = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(t - prev).count();
        prev = t;
        if (!strcmp(name, "idle/other")) // (the picture starts)
            g_phasePicture[0] = 0;
        else if (ms >= 0.3 && strlen(g_phasePicture) < sizeof g_phasePicture - 40)
            snprintf(g_phasePicture + strlen(g_phasePicture), 40, " %s %.1f", name, ms);
        if (!on)
            return;
    }
    struct Sum { const char* name; double ms; };
    static Sum sums[24];
    static int n = 0;
    static auto last = std::chrono::steady_clock::now(), next = last + std::chrono::seconds(5);
    const auto now = std::chrono::steady_clock::now();
    int k = 0;
    while (k < n && sums[k].name != name)
        k++;
    if (k == n && n < 24)
        sums[n++] = { name, 0 };
    if (k < 24)
        sums[k].ms += std::chrono::duration<double, std::milli>(now - last).count();
    last = now;
    if (now < next)
        return;
    next = now + std::chrono::seconds(5);
    std::string text;
    for (int i = 0; i < n; i++)
    {
        char t[64];
        snprintf(t, sizeof t, " %s %.0f,", sums[i].name, sums[i].ms);
        text += t, sums[i].ms = 0;
    }
    Log("phases: ms in 5 s:%s", text.c_str());
}

void PresenterPaceLog()
{
    unsigned n = 0, over = 0;
    for (int i = 0; i <= 250; i++)
        n += g_gapBins[i], over += i >= 60 ? g_gapBins[i] : 0;
    if (!n)
        return;
    auto at = [&](double q) { unsigned c = 0; for (int i = 0; i <= 250; i++) if ((c += g_gapBins[i]) >= q * n) return i / 10.0; return 25.0; };
    Log("gpu:   presents %.1f ms apart at the median, %.1f at 95%%, %.1f at 99%%; %u of %u 6 ms or more", at(0.5), at(0.95), at(0.99), over, n);
    memset(g_gapBins, 0, sizeof g_gapBins);
}

static UINT g_timedIndex = 0; // (the picture being recorded: GpuTimeStart)
void PresenterDraw(ID3D12GraphicsCommandList* list, int line, uint32_t vertices, uint32_t fbp, uint32_t tbp, uint32_t pipeline, uint32_t w, uint32_t h)
{
    DrawNotes& f = g_drawNotes[g_frameIndex];
    if (f.n < kDrawNotes)
        f.d[f.n] = { line, vertices, fbp, tbp, pipeline, uint16_t(w), uint16_t(h) };
    f.n++;
    if (g_drawAt)
        MarkDraw(f.n, false);
    list->DrawInstanced(vertices, 1, 0, 0);
    if (g_drawAt)
        MarkDraw(f.n, true);
}

void PresenterOp(int line)
{
    if (!g_drawAt)
        return;
    DrawNotes& f = g_drawNotes[g_frameIndex];
    if (f.n < kDrawNotes)
        f.d[f.n] = { line }; // (no vertices: LogDraws)
    f.n++;
    MarkDraw(f.n, false);
}

void PresenterOpDone()
{
    if (g_drawAt)
        MarkDraw(g_drawNotes[g_frameIndex].n, true);
}

void PresenterGpuMark(uint32_t tag)
{
    if (!g_marks)
        return;
    const UINT index = g_timedIndex, n = g_markN[index];
    if (n >= kMarks - 1)
        return;
    g_p.list->EndQuery(g_marks.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index * kMarks + n);
    g_markTag[index][n] = tag;
    g_markN[index] = n + 1;
}

static void SectionsRetire(UINT index)
{
    const UINT n = g_markDone[index];
    g_markDone[index] = 0;
    if (n < 2)
        return;
    const uint64_t* t = g_marksMapped + index * kMarks;
    for (UINT i = 0; i + 1 < n; i++)
    {
        if (t[i + 1] < t[i])
            continue;
        const double ms = double(t[i + 1] - t[i]) * g_p.tickMs;
        UINT k = 0;
        while (k < g_sectionCount && g_sectionSum[k].tag != g_markTag[index][i])
            k++;
        if (k == g_sectionCount)
        {
            if (g_sectionCount == 256)
                continue;
            g_sectionSum[g_sectionCount++] = { g_markTag[index][i], 0.0, 0 };
        }
        g_sectionSum[k].ms += ms, g_sectionSum[k].n++;
    }
    g_sectionPictures++;
}

void PresenterGpuSectionsLog()
{
    if (!g_sectionPictures)
        return;
    std::sort(g_sectionSum, g_sectionSum + g_sectionCount, [](const SectionSum& a, const SectionSum& b) { return a.ms > b.ms; });
    for (UINT k = 0; k < g_sectionCount && k < 24; k++)
        Log("gpu:   section line %u target %u: %.3f ms a picture (%.1f a picture)", g_sectionSum[k].tag >> 16, g_sectionSum[k].tag & 0xFFFF,
            g_sectionSum[k].ms / g_sectionPictures, double(g_sectionSum[k].n) / g_sectionPictures);
    g_sectionCount = 0, g_sectionPictures = 0;
}

// GT4_FRAMELOG: each picture's line, finished when its buffer comes round again (its GPU times are in by then)
static struct { FrameLogLine line; int64_t present = 0; double waitMs = 0; bool on = false; } g_flog[kBuffers], g_flogNext;
bool PresenterFrameLogOn()
{
    static const bool on = getenv("GT4_FRAMELOG") != nullptr;
    return on;
}
void PresenterFrameLog(const FrameLogLine& line) { g_flogNext.line = line, g_flogNext.on = true; }
static void FrameLogWrite(UINT index, uint64_t gpuA, uint64_t gpuB)
{
    auto& f = g_flog[index];
    if (!f.on)
        return;
    f.on = false;
    static HANDLE file = CreateFileA(getenv("GT4_FRAMELOG"), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
    static char buf[1 << 15];
    static int used = 0;
    static const int64_t base = f.line.start;
    // the GPU's clock to steady_clock (QueryPerformanceCounter's), again now and then
    static UINT64 gpuAt = 0, cpuAt = 0;
    static double qpcNs = 0;
    static unsigned n = 0;
    if (n++ % 256 == 0)
    {
        LARGE_INTEGER q;
        QueryPerformanceFrequency(&q);
        qpcNs = 1e9 / double(q.QuadPart);
        g_p.queue->GetClockCalibration(&gpuAt, &cpuAt);
    }
    const auto ms = [](int64_t ns) { return double(ns - base) * 1e-6; };
    const auto gpuMs = [&](uint64_t t) { return (double(cpuAt) * qpcNs - double(base)) * 1e-6 + double(int64_t(t - gpuAt)) * g_p.tickMs; };
    if (!used)
        used = snprintf(buf, sizeof buf, n == 1 ? "n,first,merged,prims,start,end,world,closed,taken,present,gpustart,gpuend,wait\n" : "");
    used += snprintf(buf + used, sizeof buf - size_t(used), "%llu,%u,%u,%u,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f\n", (unsigned long long)f.line.n, f.line.first, f.line.merged,
                     f.line.prims, ms(f.line.start), ms(f.line.end), ms(f.line.world), ms(f.line.closed), ms(f.line.taken), ms(f.present), gpuMs(gpuA), gpuMs(gpuB), f.waitMs);
    if (used > int(sizeof buf) - 512)
    {
        DWORD wrote;
        WriteFile(file, buf, DWORD(used), &wrote, nullptr);
        used = 0;
    }
}

// the picture that last used buffer index (retired now): its GPU time; then this one's start
static void GpuTimeStart(UINT index)
{
    g_timedIndex = index;
    if (!g_p.times)
    {
        static bool tried = false;
        if (tried)
            return;
        tried = true;
        UINT64 freq = 0;
        if (FAILED(g_p.queue->GetTimestampFrequency(&freq)) || !freq)
            return;
        D3D12_QUERY_HEAP_DESC qd{ D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2 * kTimed, 0 };
        D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_READBACK };
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = 2 * kTimed * sizeof(uint64_t);
        rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        void* mapped = nullptr;
        if (FAILED(g_p.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&g_p.times))) ||
            FAILED(g_p.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_p.timesBack))) ||
            FAILED(g_p.timesBack->Map(0, nullptr, &mapped)))
        {
            g_p.times.Reset();
            return;
        }
        g_p.timesMapped = static_cast<const uint64_t*>(mapped);
        g_p.tickMs = 1000.0 / double(freq);
        if (g_sections)
        {
            qd.Count = kMarks * kTimed;
            rd.Width = UINT64(kMarks) * kTimed * sizeof(uint64_t);
            void* m = nullptr;
            if (SUCCEEDED(g_p.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&g_marks))) &&
                SUCCEEDED(g_p.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_marksBack))) &&
                SUCCEEDED(g_marksBack->Map(0, nullptr, &m)))
                g_marksMapped = static_cast<const uint64_t*>(m);
            else
                g_marks.Reset();
        }
    }
    if (g_p.timed[index])
    {
        const uint64_t a = g_p.timesMapped[2 * index], b = g_p.timesMapped[2 * index + 1];
        if (PresenterFrameLogOn())
            FrameLogWrite(index, a, b);
        if (b > a)
        {
            g_lastGpuMs = double(b - a) * g_p.tickMs;
            g_gpuMsSum += g_lastGpuMs, g_gpuMsMax = std::max(g_gpuMsMax, g_lastGpuMs), g_gpuN++;
            g_gpuBusyUs.fetch_add(uint64_t(g_lastGpuMs * 1000.0), std::memory_order_relaxed);
            g_gpuShown.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (g_marks)
        SectionsRetire(index), g_markN[index] = 0;
    g_p.list->EndQuery(g_p.times.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * index);
    g_p.timed[index] = true;
}

static void GpuTimeEnd(UINT index)
{
    if (!g_p.times)
        return;
    if (g_marks && g_markN[index])
    {
        PresenterGpuMark(0xFFFFFFFFu);
        g_p.list->ResolveQueryData(g_marks.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index * kMarks, g_markN[index], g_marksBack.Get(), UINT64(index) * kMarks * sizeof(uint64_t));
        g_markDone[index] = g_markN[index];
    }
    g_p.list->EndQuery(g_p.times.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * index + 1);
    g_p.list->ResolveQueryData(g_p.times.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * index, 2, g_p.timesBack.Get(), 2 * index * sizeof(uint64_t));
}

bool PresenterGpuStats(double& meanMs, double& maxMs, double& waitMs, unsigned& pictures)
{
    pictures = g_gpuN;
    meanMs = g_gpuN ? g_gpuMsSum / g_gpuN : 0.0, maxMs = g_gpuMsMax, waitMs = g_waitMsSum;
    g_gpuMsSum = g_gpuMsMax = g_waitMsSum = 0, g_gpuN = 0;
    return g_p.times != nullptr;
}

double PresenterLastGpuMs() { return g_lastGpuMs; }
// whether the renderer had to wait for the GPU to free a back buffer at its last frame (the GPU the limit)
bool PresenterGpuBound() { return g_gpuWaited.load(std::memory_order_relaxed); }
// pictures presented that the GPU has not finished (any thread: the uncapped race loop's limit)
unsigned PresenterGpuPending()
{
    const uint64_t s = g_signalled.load(std::memory_order_acquire);
    if (!s || !g_p.fence)
        return 0;
    const uint64_t done = g_p.fence->GetCompletedValue();
    return s > done ? unsigned(std::min<uint64_t>(s - done, 16)) : 0u;
}
void PresenterGpuBusy(uint64_t& us, uint64_t& pictures)
{
    us = g_gpuBusyUs.load(std::memory_order_relaxed), pictures = g_gpuShown.load(std::memory_order_relaxed);
}

PresenterPerf PresenterGetPerf()
{
    PresenterPerf p{};
    p.fps = g_liveFps.load(std::memory_order_relaxed);
    p.lastGpuMs = g_lastGpuMs;
    p.waitMs = g_frameWaitMs;
    p.pictures = g_pictures;
    p.gpuBusyUs = g_gpuBusyUs.load(std::memory_order_relaxed);
    p.gpuTimedPictures = g_gpuShown.load(std::memory_order_relaxed);
    p.meanGpuMs = p.gpuTimedPictures ? (double(p.gpuBusyUs) / 1000.0) / double(p.gpuTimedPictures) : 0.0;
    p.pendingGpu = PresenterGpuPending();
    p.gpuBound = PresenterGpuBound();
    PresenterOutputSize(p.width, p.height);
    if (g_p.factory && g_p.device)
    {
        ComPtr<IDXGIAdapter3> adapter;
        if (SUCCEEDED(g_p.factory->EnumAdapterByLuid(g_p.device->GetAdapterLuid(), IID_PPV_ARGS(&adapter))))
        {
            DXGI_QUERY_VIDEO_MEMORY_INFO local{}, shared{};
            if (SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local)))
            {
                p.vramLocalUsed = local.CurrentUsage;
                p.vramLocalBudget = local.Budget;
            }
            if (SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &shared)))
            {
                p.vramSharedUsed = shared.CurrentUsage;
                p.vramSharedBudget = shared.Budget;
            }
        }
    }
    return p;
}

static bool g_lastHeld = false; // the last picture was held back (PresenterHoldPresent)
static int g_curExtra = -1;      // the extra allocator this picture records with (-1: its back buffer's)

// allocator a's own command list, open (the GPU is done with the allocator, so the list is long handed over)
static void UseList(UINT at, ID3D12CommandAllocator* a)
{
    if (!g_p.lists[at])
        Check(g_p.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, a, nullptr, IID_PPV_ARGS(&g_p.lists[at])), "a command list");
    else
        g_p.lists[at]->Reset(a, nullptr);
    g_p.list = g_p.lists[at];
    if (g_drawAt) // (the draw notes go into the list being written)
        g_drawAtList.Reset(), g_p.list.As(&g_drawAtList);
}

// A lost device ends every fence wait. The picture waited for is the one the GPU hung in: its draw notes and marks go
// into the log now, before the next picture clears them.
static void CheckLost()
{
    if (g_p.device->GetDeviceRemovedReason() != S_OK)
        PresenterGpuFailure("waiting for a picture", DXGI_ERROR_DEVICE_REMOVED);
}

// the next picture is drawn over the last (a triple screen's views, each into its part): not cleared. False: it is the window's
// own buffer, another one each time
static bool g_keepPicture = false;
bool PresenterKeepPicture()
{
    return g_keepPicture = g_p.final;
}

ID3D12GraphicsCommandList* PresenterBeginFrame(D3D12_CPU_DESCRIPTOR_HANDLE& rtv)
{
    if (IsIconic(g_p.window))
    {
        Sleep(16);
        return nullptr;
    }
    // (while the last present runs the chain still says its buffer: the next one is the one after)
    const UINT index = PresentRunning() ? (g_frameIndex + (g_lastHeld ? 0 : 1)) % kBuffers : g_p.swapChain->GetCurrentBackBufferIndex();
    g_frameIndex = index;
    if (g_lastHeld)
    {
        // after a held picture (the same back buffer, nothing presented): an allocator of its own, no
        // wait for the GPU, not timed
        const UINT e = g_p.extraNext++ % Presenter::kExtra;
        g_curExtra = int(e);
        if (g_p.fence->GetCompletedValue() < g_p.extraFence[e])
        {
            g_p.fence->SetEventOnCompletion(g_p.extraFence[e], g_p.fenceEvent);
            WaitForSingleObject(g_p.fenceEvent, INFINITE);
            CheckLost();
        }
        g_p.extra[e]->Reset();
        UseList(kBuffers + e, g_p.extra[e].Get());
        GpuTimeStart(kBuffers + e);
    }
    else
    {
        g_curExtra = -1;
        // The back buffers normally come round in order; said in the log of a GPU hang. (The renderer's own frame slots
        // wait for their last picture themselves: DrawPicture, PresenterWaitFence.)
        static UINT last = ~0u;
        if (last != ~0u && index != (last + 1) % kBuffers && g_outOfOrder++ < 10)
            Log("presenter: back buffer %u came after %u", index, last);
        last = index;
        const bool waits = g_p.fence->GetCompletedValue() < g_p.fenceValues[index];
        g_frameWaitMs = 0;
        g_gpuWaited.store(waits, std::memory_order_relaxed);
        if (waits)
        {
            const auto t0 = std::chrono::steady_clock::now();
            g_p.fence->SetEventOnCompletion(g_p.fenceValues[index], g_p.fenceEvent);
            WaitForSingleObject(g_p.fenceEvent, INFINITE);
            NotePaced(t0); // (the buffer was still queued for a refresh)
            g_frameWaitMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            g_waitMsSum += g_frameWaitMs;
            CheckLost();
        }
        g_p.allocators[index]->Reset();
        UseList(index, g_p.allocators[index].Get());
        g_drawNotes[index].n = 0;
        if (g_drawAt)
            g_drawAt[index * 2] = g_drawAt[index * 2 + 1] = 0; // (the GPU is done with this buffer's last picture)
        GpuTimeStart(index);
    }

    D3D12_RESOURCE_BARRIER& barrier = g_backBarrier;
    barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = g_p.backBuffers[index].Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    if (!g_p.final) // (tone mapping: the picture is drawn; the back buffer only at the end, PresenterEndFrame)
        g_p.list->ResourceBarrier(1, &barrier);

    rtv = g_p.rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += SIZE_T(g_p.final ? kBuffers : index) * g_p.rtvStride;
    const float black[4] = { 0, 0, 0, 1 };
    if (!std::exchange(g_keepPicture, false) || !g_p.final)
        g_p.list->ClearRenderTargetView(rtv, black, 0, nullptr);
    return g_p.list.Get();
}

ID3D12Resource* PresenterBackBuffer() { return g_p.final ? g_p.picture.Get() : g_p.backBuffers[g_frameIndex].Get(); }
D3D12_CPU_DESCRIPTOR_HANDLE PresenterBackBufferRtv()
{
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_p.rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += SIZE_T(g_p.final ? kBuffers : g_frameIndex) * g_p.rtvStride;
    return rtv;
}

static unsigned SimRefresh()
{
    static const unsigned hz = getenv("GT4_SIM_REFRESH") ? unsigned(atoi(getenv("GT4_SIM_REFRESH"))) : 0;
    return hz;
}

unsigned PresenterPicturesPerFrame()
{
    unsigned hz = SimRefresh();
    if (!hz)
    {
        if (!g_p.window || !GetSettings().vsync || !IsWindowVisible(g_p.window) || IsIconic(g_p.window))
            return 0;
        // the window's screen's refresh, looked up again every 2 s (the window may move)
        static unsigned cached = 60;
        static ULONGLONG at = 0;
        const ULONGLONG now = GetTickCount64();
        if (!at || now - at > 2000)
        {
            at = now;
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof mi;
            DEVMODEW dm{};
            dm.dmSize = sizeof dm;
            if (GetMonitorInfoW(MonitorFromWindow(g_p.window, MONITOR_DEFAULTTONEAREST), &mi) &&
                EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
                cached = dm.dmDisplayFrequency;
        }
        hz = cached;
    }
    return std::max(1u, unsigned(hz / 59.94 + 0.05));
}

static bool g_holdPresent = false;
static const char* g_finalName = "final.png";
static ComPtr<ID3D12Resource> g_finalShot; // GT4_SHOT_FINAL's readback
static bool g_finalShotPending = false;
void PresenterHoldPresent() { g_holdPresent = true; }

static bool PresentApart() // (no vsync: Present has a thread of its own)
{
    static const bool apart = !getenv("GT4_PRESENT_THREAD") || atoi(getenv("GT4_PRESENT_THREAD")) != 0;
    return apart && !SimRefresh() && !(GetSettings().vsync && IsWindowVisible(g_p.window) && !IsIconic(g_p.window));
}

void PresenterEndFrame()
{
    D3D12_RESOURCE_BARRIER& barrier = g_backBarrier;
    if (g_p.final)
    {
        // a picture that is presented: the GT7 pass from the picture into the back buffer
        if (!g_holdPresent)
        {
            D3D12_RESOURCE_BARRIER b[2] = { barrier, barrier };
            b[0].Transition.pResource = g_p.picture.Get();
            b[0].Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET, b[0].Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            g_p.list->ResourceBarrier(2, b); // (b[1]: the back buffer PRESENT to RENDER_TARGET)
            D3D12_CPU_DESCRIPTOR_HANDLE back = g_p.rtvHeap->GetCPUDescriptorHandleForHeapStart();
            back.ptr += SIZE_T(g_frameIndex) * g_p.rtvStride;
            TonemapTarget tt;
            tt.hdr = g_p.hdr, tt.peakNits = g_p.peakNits, tt.format = g_p.format;
            PresenterGpuMark(9999u << 16);
            PhaseMark("before tonemap");
            if (!TonemapDraw(g_p.device.Get(), g_p.list.Get(), g_p.picture.Get(), back, g_p.width, g_p.height, tt))
            {
                static bool told = false;
                if (!std::exchange(told, true))
                    Log("presenter: the tone mapping pass could not be made: the picture shown black");
            }
            // GT4_SHOT_FINAL=seconds (a test aid): the back buffer after the pass, once, to final.png
            // (HDR10: its PQ signal, 10 bits a channel, cut to 8)
            static double finalAt = getenv("GT4_SHOT_FINAL") ? atof(getenv("GT4_SHOT_FINAL")) : -1; // (a,b,..: more, to final2.png and on, up to 8)
            static const auto startedAt = std::chrono::steady_clock::now();
            if (static int shots = 0; finalAt >= 0 && !g_finalShot && shots < 8 && std::chrono::duration<double>(std::chrono::steady_clock::now() - startedAt).count() >= finalAt)
            {
                const UINT pitch = (g_p.width * 4 + 255) & ~255u;
                D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_READBACK };
                D3D12_RESOURCE_DESC rd{};
                rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                rd.Width = UINT64(pitch) * g_p.height, rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
                rd.SampleDesc.Count = 1, rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                if (SUCCEEDED(g_p.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&g_finalShot))))
                {
                    D3D12_RESOURCE_BARRIER cb = b[1];
                    cb.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET, cb.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                    g_p.list->ResourceBarrier(1, &cb);
                    D3D12_TEXTURE_COPY_LOCATION dst{ g_finalShot.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT }, src{ g_p.backBuffers[g_frameIndex].Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
                    dst.PlacedFootprint.Footprint = { g_p.format, g_p.width, g_p.height, 1, pitch };
                    src.SubresourceIndex = 0;
                    g_p.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
                    std::swap(cb.Transition.StateBefore, cb.Transition.StateAfter);
                    g_p.list->ResourceBarrier(1, &cb);
                    g_finalShotPending = true;
                    const char* next = getenv("GT4_SHOT_FINAL");
                    for (int k = 0; k <= shots && next; k++)
                        next = strchr(next + 1, ',');
                    static const char* const kNames[8] = { "final.png", "final2.png", "final3.png", "final4.png", "final5.png", "final6.png", "final7.png", "final8.png" };
                    g_finalName = kNames[shots], shots++, finalAt = next && shots < 8 ? atof(next + 1) : -1;
                }
            }
            std::swap(b[0].Transition.StateBefore, b[0].Transition.StateAfter);
            std::swap(b[1].Transition.StateBefore, b[1].Transition.StateAfter);
            g_p.list->ResourceBarrier(2, b);
        }
    }
    else
    {
        std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        g_p.list->ResourceBarrier(1, &barrier);
    }
    GpuTimeEnd(g_curExtra < 0 ? g_frameIndex : kBuffers + UINT(g_curExtra));
    PhaseMark("record-end");
    g_p.list->Close();
    PhaseMark("close");
    ID3D12CommandList* lists[] = { g_p.list.Get() };
    if (!g_holdPresent || !g_p.final) // (this list draws on the next back buffer: free once the last present is back)
    {
        const auto t0 = std::chrono::steady_clock::now();
        static const unsigned most = getenv("GT4_PRESENTS") ? unsigned(std::clamp(atoi(getenv("GT4_PRESENTS")), 1, 2)) : 1; // (2: no faster)
        PresentWait(SubmitApart() && PresentApart() && !MultiviewVr() ? most : 1);
        NotePaced(t0);
        PhaseMark("present-wait");
    }
    // GT4_TEST_GPU_LOSS=n: the device goes at the nth picture, which the GPU never starts (what a hang leaves in the
    // log, without hanging the GPU)
    static const unsigned lossAt = [] { const char* e = getenv("GT4_TEST_GPU_LOSS"); return e ? unsigned(atoi(e)) : 0u; }();
    const bool apartNow = SubmitApart() && PresentApart() && !lossAt;
    if (apartNow)
    {
        QueuePush({ lists[0], 0, false, 0 });
        if (g_finalShotPending || MultiviewVr())
            QueueDrain(); // (the headset thread's copies come after it on the queue)
    }
    else
    {
        if (SubmitApart())
            QueueDrain();
        static unsigned pictures = 0;
        const bool lose = lossAt && ++pictures == lossAt;
        static ComPtr<ID3D12Fence> never;
        if (lose && SUCCEEDED(g_p.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&never))))
            g_p.queue->Wait(never.Get(), 1);
        g_p.queue->ExecuteCommandLists(1, lists);
        if (lose)
            if (ComPtr<ID3D12Device5> d5; SUCCEEDED(g_p.device.As(&d5)))
                std::thread([d5] { Sleep(1000), d5->RemoveDevice(); }).detach(); // (as Windows does: while the renderer waits for it)
    }
    const auto signal = [&](UINT64 v) { apartNow ? QueuePush({ nullptr, v, false, 0 }) : void(g_p.queue->Signal(g_p.fence.Get(), v)); };
    PhaseMark("execute");
    XrPublish(); // (VR: the headset thread may copy this picture's images from now on)
    g_lastHeld = std::exchange(g_holdPresent, false);
    g_pictures++;
    if (g_finalShotPending)
    {
        g_finalShotPending = false;
        WaitIdle();
        void* m = nullptr;
        if (SUCCEEDED(g_finalShot->Map(0, nullptr, &m)))
        {
            const UINT pitch = (g_p.width * 4 + 255) & ~255u;
            std::vector<uint8_t> rgba(size_t(g_p.width) * g_p.height * 4);
            for (UINT y = 0; y < g_p.height; y++)
                for (UINT x = 0; x < g_p.width; x++)
                {
                    const uint8_t* s = static_cast<const uint8_t*>(m) + size_t(y) * pitch + x * 4;
                    uint8_t* o = &rgba[(size_t(y) * g_p.width + x) * 4];
                    if (g_p.format == DXGI_FORMAT_R10G10B10A2_UNORM)
                    {
                        uint32_t v;
                        memcpy(&v, s, 4);
                        o[0] = uint8_t((v >> 2) & 0xFF), o[1] = uint8_t((v >> 12) & 0xFF), o[2] = uint8_t((v >> 22) & 0xFF), o[3] = 255;
                    }
                    else
                        o[0] = s[0], o[1] = s[1], o[2] = s[2], o[3] = 255;
                }
            g_finalShot->Unmap(0, nullptr), g_finalShot.Reset();
            Log("presenter: wrote %s (%ux%u, %s)%s", g_finalName, g_p.width, g_p.height, g_p.hdr ? "HDR10 PQ signal" : "SDR", WritePng(g_finalName, g_p.width, g_p.height, rgba) ? "" : " FAILED");
        }
    }
    if (g_lastHeld)
    {
        // the work only: the same back buffer is drawn again for the next picture
        const UINT64 v = g_p.nextFence++;
        signal(v);
        if (g_curExtra >= 0)
            g_p.extraFence[g_curExtra] = v;
        else
            g_p.fenceValues[g_frameIndex] = v;
        return;
    }
    if (g_curExtra >= 0)
        g_p.extraFence[g_curExtra] = g_p.nextFence; // (signalled below with the back buffer's)

    const Settings& s = GetSettings();
    // vsync only while the window shows: the system holds a hidden or minimized window's
    // presents back to a few a second, and the renderer waiting there held up the GS and the game
    const bool vsync = s.vsync && IsWindowVisible(g_p.window) && !IsIconic(g_p.window);
    const auto presentT0 = std::chrono::steady_clock::now();
    NotePresentGap(presentT0);
    if (g_flogNext.on)
    {
        g_flog[g_frameIndex] = g_flogNext;
        g_flog[g_frameIndex].present = std::chrono::duration_cast<std::chrono::nanoseconds>(presentT0.time_since_epoch()).count();
        g_flog[g_frameIndex].waitMs = g_frameWaitMs;
        g_flogNext.on = false;
    }
    if (apartNow || PresentApart())
    {
        g_p.fenceValues[g_frameIndex] = g_p.nextFence++; // (the picture drawn; the buffer's turn is the present's to say)
        signal(g_p.fenceValues[g_frameIndex]);
        g_signalled.store(g_p.fenceValues[g_frameIndex], std::memory_order_release);
        PresentStart(g_p.tearing ? DXGI_PRESENT_ALLOW_TEARING : 0);
    }
    else if (const HRESULT phr = g_p.swapChain->Present(vsync ? 1 : 0, !vsync && g_p.tearing ? DXGI_PRESENT_ALLOW_TEARING : 0);
             phr == DXGI_ERROR_DEVICE_REMOVED || phr == DXGI_ERROR_DEVICE_RESET)
        PresenterGpuFailure("presenting a picture", phr);
    PhaseMark("present");
    struct Paced { std::chrono::steady_clock::time_point t0; ~Paced() { NotePaced(t0); } } paced{ presentT0 };
    if (!vsync && SimRefresh())
    {
        // GT4_SIM_REFRESH (hidden test runs): a vsynced screen of that rate, as Present(1) on
        // this swap chain behaves. Each picture is shown at a refresh of its own, the first after
        // it was presented; the present itself returns at once, and only a picture's buffer
        // being needed again holds the renderer back: buffer k comes free when the picture after
        // it is shown, so with kBuffers of them a present waits until the one before it is up.
        static const auto epoch = std::chrono::steady_clock::now();
        static std::chrono::steady_clock::time_point shown[kBuffers]{};
        static unsigned k = 0;
        const auto period = std::chrono::nanoseconds(1'000'000'000LL / SimRefresh());
        const auto now = std::chrono::steady_clock::now();
        auto at = epoch + ((now - epoch) / period + 1) * period;
        if (const auto last = shown[(k + kBuffers - 1) % kBuffers]; last + period > at)
            at = last + period;
        shown[k % kBuffers] = at;
        const auto before = shown[(k + kBuffers - 1) % kBuffers];
        k++;
        if (before > now)
            PreciseSleepUntil(before, 500);
    }
    if (!(apartNow || PresentApart()))
    {
        g_p.fenceValues[g_frameIndex] = g_p.nextFence++;
        g_p.queue->Signal(g_p.fence.Get(), g_p.fenceValues[g_frameIndex]);
        g_signalled.store(g_p.fenceValues[g_frameIndex], std::memory_order_release);
    }

    // FPS in the title bar, once a second
    {
        static unsigned frames = 0;
        static auto since = std::chrono::steady_clock::now();
        frames++;
        const auto now = std::chrono::steady_clock::now();
        if (now - since >= std::chrono::seconds(1))
        {
            const double secs = std::chrono::duration<double>(now - since).count();
            g_liveFps.store(secs > 0.0 ? double(frames) / secs : 0.0, std::memory_order_relaxed);
            PostMessageW(g_p.window, WM_APP + 1, WPARAM(frames / secs + 0.5), 0);
            static const bool fpsLog = getenv("GT4_FPS_LOG") != nullptr; // test runs: the title's count in gt4.log
            if (fpsLog)
                Log("fps: %.1f", frames / secs);
            frames = 0;
            since = now;
        }
    }

    // Optional frame cap (max_fps in gt4.ini; off by default).
    if (s.maxFps)
    {
        g_p.nextFrame += std::chrono::nanoseconds(1'000'000'000LL / s.maxFps);
        const auto now = std::chrono::steady_clock::now();
        if (g_p.nextFrame < now - std::chrono::milliseconds(50))
            g_p.nextFrame = now; // fell far behind (a drag, a breakpoint): don't sprint to catch up
        PreciseSleepUntil(g_p.nextFrame, 500);
    }
}

void PresenterWaitIdle() { WaitIdle(); }
uint64_t PresenterLastFence() { return g_p.nextFence - 1; }
bool PresenterFenceDone(uint64_t value) { return g_p.fence && g_p.fence->GetCompletedValue() >= value; }
void PresenterWaitFence(uint64_t value)
{
    if (!g_p.fence || g_p.fence->GetCompletedValue() >= value)
        return;
    g_p.fence->SetEventOnCompletion(value, g_p.fenceEvent);
    WaitForSingleObject(g_p.fenceEvent, INFINITE);
    CheckLost();
}

void PresenterDrawTestFrame(uint64_t frame)
{
    D3D12_CPU_DESCRIPTOR_HANDLE rtv;
    if (!PresenterBeginFrame(rtv))
        return;
    // Calibration image: the picture rectangle (dark blue), the 16:9 area (blue) and the 4:3 area
    // (light blue) centred in it, and a bar sweeping the full picture width each second so tearing
    // and pacing are visible.
    uint32_t px, py, pw, ph;
    GetSettings().PictureRect(g_p.width, g_p.height, px, py, pw, ph);
    ClearRect(rtv, LONG(px), LONG(py), LONG(pw), LONG(ph), 0.05f, 0.08f, 0.20f);
    const LONG w169 = std::min<LONG>(LONG(pw), LONG(ph * 16 / 9)), w43 = std::min<LONG>(LONG(pw), LONG(ph * 4 / 3));
    ClearRect(rtv, LONG(px + (pw - w169) / 2), LONG(py), w169, LONG(ph), 0.10f, 0.18f, 0.40f);
    ClearRect(rtv, LONG(px + (pw - w43) / 2), LONG(py), w43, LONG(ph), 0.16f, 0.30f, 0.60f);
    const LONG barX = LONG(px + (frame % 60) * pw / 60);
    ClearRect(rtv, barX, LONG(py), std::max<LONG>(4, LONG(pw / 120)), LONG(ph), 0.95f, 0.75f, 0.20f);
    PresenterEndFrame();
}

void PresenterShutdown()
{
    WaitIdle();
    if (g_p.window)
        DestroyWindow(g_p.window);
}

ID3D12Device* RenderDevice() { return g_p.device.Get(); }
ID3D12CommandQueue* RenderQueue() { return g_p.queue.Get(); }
