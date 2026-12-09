#include "ticker.h"

#include <dxgi.h>

#include "core/pacing.h"
#include "log.h"
#include "sysdll.h"

namespace ppj {

namespace {

int64_t now_us()
{
    static LARGE_INTEGER freq = {};
    LARGE_INTEGER c;
    if (freq.QuadPart == 0)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    return (int64_t)(c.QuadPart / freq.QuadPart) * 1000000 + (int64_t)(c.QuadPart % freq.QuadPart) * 1000000 / freq.QuadPart;
}

/* The screen `monitor` as DXGI knows it (to wait for its refreshes), or null. */
IDXGIOutput* output_of(HMONITOR monitor)
{
    auto make = system_fn<HRESULT(WINAPI*)(REFIID, void**)>(L"dxgi.dll", "CreateDXGIFactory1");
    IDXGIFactory1* factory = nullptr;
    IDXGIOutput* found = nullptr;

    if (make == nullptr || FAILED(make(__uuidof(IDXGIFactory1), (void**)&factory)))
        return nullptr;
    IDXGIAdapter* adapter = nullptr;
    for (UINT a = 0; found == nullptr && factory->EnumAdapters(a, &adapter) == S_OK; a++) {
        IDXGIOutput* out = nullptr;
        for (UINT o = 0; found == nullptr && adapter->EnumOutputs(o, &out) == S_OK; o++) {
            DXGI_OUTPUT_DESC desc;
            if (SUCCEEDED(out->GetDesc(&desc)) && desc.Monitor == monitor)
                found = out;
            else
                out->Release();
        }
        adapter->Release();
    }
    factory->Release();
    return found;
}

}  // namespace

void Ticker::start(HWND notify, UINT message)
{
    stop();
    notify_ = notify;
    message_ = message;
    stop_ = false;
    posted_ = false;
    thread_ = std::thread([this] { run(); });
}

void Ticker::stop()
{
    if (!thread_.joinable())
        return;
    stop_ = true;
    thread_.join();
    with_screen_ = false;
}

void Ticker::run()
{
    /* A timer that is exact to well under a millisecond (Windows 10 1803 on). */
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* high resolution */, TIMER_ALL_ACCESS);
    if (timer == nullptr)
        timer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
    auto nap = [&](int64_t us) {
        LARGE_INTEGER due;
        due.QuadPart = -us * 10;
        if (timer != nullptr && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
            WaitForSingleObject(timer, 100);
        else
            Sleep(1);
    };

    IDXGIOutput* output = nullptr;      /* the screen the window is on          */
    HMONITOR monitor = nullptr;
    int64_t looked = 0;
    int64_t last = now_us(), next = last + kPspVblankUs;
    double period = 0;                  /* between that screen's refreshes; 0: not known */
    int steady = 0;                     /* refreshes measured in a row          */
    bool said = false, said_screen = false;

    while (!stop_) {
        int64_t t = now_us();
        if (looked == 0 || t - looked > 1000000) {
            /* The window may have been moved to another screen. */
            looked = t;
            HMONITOR now = MonitorFromWindow(notify_, MONITOR_DEFAULTTOPRIMARY);
            if (now != monitor || output == nullptr) {
                if (output != nullptr)
                    output->Release();
                output = output_of(now);
                monitor = now;
                period = 0;
            }
        }
        bool waited = output != nullptr && SUCCEEDED(output->WaitForVBlank());
        t = now_us();
        int64_t d = t - last;
        if (waited && d >= 1000 && d <= 50000) {
            period = period == 0 ? (double)d : period + ((double)d - period) / 16.0;
            steady++;
        } else {
            /* Nothing to wait for (the screen is off, a remote session), or
               it did not wait: the PSP's rhythm by the clock alone. */
            period = 0;
            steady = 0;
            if (!waited || d < 1000) {
                int64_t wait = next - 500 - t;
                nap(wait < 200 ? 200 : wait > 20000 ? 20000 : wait);
                t = now_us();
            }
        }
        last = t;
        const bool screen = steady >= 8;
        if (!said || screen != said_screen) {
            said = true;
            said_screen = screen;
            log("ticker: %s (every %.2f ms)",
                screen ? "pictures on the screen's refreshes" : "pictures by the clock", period / 1000.0);
        }
        with_screen_ = screen;
        /*
         * A picture every 1/59.94 s, the PSP's rhythm. With the screen's
         * refreshes known, on the refresh nearest to when it is due: on a
         * 60 Hz screen that is every refresh, on a 240 Hz one every fourth,
         * on a 144 Hz one every second or third (as even as that screen
         * allows).
         */
        const bool tick = t >= next - (screen ? (int64_t)(period / 2) : 500);
        if (tick) {
            next += kPspVblankUs;
            if (next < t)
                next = t + kPspVblankUs;    /* fell behind (a pause): from now */
            if (!posted_.exchange(true))
                PostMessageW(notify_, message_, 0, 0);
        }
    }
    if (output != nullptr)
        output->Release();
    if (timer != nullptr)
        CloseHandle(timer);
}

}  // namespace ppj
