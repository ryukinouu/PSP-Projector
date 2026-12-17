#include "audio_out.h"

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

#include <cwchar>
#include <string>

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

namespace ppj {

namespace {

const CLSID kClsidEnumerator = { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };
const IID kIidEnumerator = { 0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 } };
const IID kIidAudioClient = { 0x1CB9AD4C, 0xDBFA, 0x4C32, { 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2 } };
const IID kIidRenderClient = { 0xF294ACFC, 0x3146, 0x4483, { 0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2 } };

template <typename T>
void release(T*& p)
{
    if (p != nullptr) {
        p->Release();
        p = nullptr;
    }
}

/* Id of the current default playback device, "" if there is none. */
std::wstring default_device_id(IMMDeviceEnumerator* en, IMMDevice** out_dev)
{
    std::wstring id;
    IMMDevice* dev = nullptr;
    if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) || dev == nullptr)
        return id;
    LPWSTR s = nullptr;
    if (SUCCEEDED(dev->GetId(&s)) && s != nullptr) {
        id = s;
        CoTaskMemFree(s);
    }
    if (out_dev != nullptr)
        *out_dev = dev;
    else
        dev->Release();
    return id;
}

}  // namespace

void AudioOut::start()
{
    if (thread_.joinable())
        return;
    quit_ = false;
    wake_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = std::thread(&AudioOut::thread_main, this);
}

void AudioOut::stop()
{
    if (!thread_.joinable())
        return;
    quit_ = true;
    if (wake_ != nullptr)
        SetEvent((HANDLE)wake_);
    thread_.join();
    if (wake_ != nullptr) {
        CloseHandle((HANDLE)wake_);
        wake_ = nullptr;
    }
}

void AudioOut::thread_main()
{
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    HANDLE wake = (HANDLE)wake_;
    HANDLE tick = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    IMMDeviceEnumerator* en = nullptr;

    while (!quit_) {
        if (tick == nullptr) {
            WaitForSingleObject(wake, 1000);
            continue;
        }
        if (en == nullptr &&
            FAILED(CoCreateInstance(kClsidEnumerator, nullptr, CLSCTX_ALL, kIidEnumerator, (void**)&en))) {
            en = nullptr;
            WaitForSingleObject(wake, 1000);
            continue;
        }

        IMMDevice* dev = nullptr;
        IAudioClient* client = nullptr;
        IAudioRenderClient* render = nullptr;
        UINT32 buffer_frames = 0;
        bool running = false;
        std::wstring id = default_device_id(en, &dev);

        if (dev != nullptr &&
            SUCCEEDED(dev->Activate(kIidAudioClient, CLSCTX_ALL, nullptr, (void**)&client))) {
            /* Ask for the mixer's own format; Windows converts to whatever
               the device uses. */
            WAVEFORMATEX fmt = {};
            fmt.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
            fmt.nChannels = 2;
            fmt.nSamplesPerSec = AudioMixer::kRate;
            fmt.wBitsPerSample = 32;
            fmt.nBlockAlign = 8;
            fmt.nAvgBytesPerSec = AudioMixer::kRate * 8;
            if (SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                             AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                             AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                             AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                             400000 /* 40 ms */, 0, &fmt, nullptr)) &&
                SUCCEEDED(client->SetEventHandle(tick)) &&
                SUCCEEDED(client->GetBufferSize(&buffer_frames)) &&
                SUCCEEDED(client->GetService(kIidRenderClient, (void**)&render)) &&
                SUCCEEDED(client->Start())) {
                running = true;
            }
        }

        if (running) {
            /* Keep about two device periods queued: enough to never run
               dry, little enough to keep the delay short. */
            REFERENCE_TIME period = 100000, min_period = 0;
            client->GetDevicePeriod(&period, &min_period);
            UINT32 fill = (UINT32)((period * AudioMixer::kRate) / 10000000) * 2 + 64;
            if (fill > buffer_frames)
                fill = buffer_frames;

            device_ok_ = true;
            DWORD last_check = GetTickCount();
            HANDLE handles[2] = { tick, wake };
            while (!quit_) {
                DWORD w = WaitForMultipleObjects(2, handles, FALSE, 200);
                if (w == WAIT_OBJECT_0 + 1)
                    break;
                UINT32 padding = 0;
                if (FAILED(client->GetCurrentPadding(&padding)))
                    break;                              /* device lost      */
                if (padding < fill) {
                    UINT32 n = fill - padding;
                    BYTE* p = nullptr;
                    if (FAILED(render->GetBuffer(n, &p)) || p == nullptr)
                        break;
                    mixer_->render((float*)p, n, muted_ ? 0.0f : volume_.load());
                    if (FAILED(render->ReleaseBuffer(n, 0)))
                        break;
                }
                /* Follow the user's choice of default device. */
                if (GetTickCount() - last_check > 2000) {
                    last_check = GetTickCount();
                    if (default_device_id(en, nullptr) != id)
                        break;
                }
            }
            client->Stop();
            device_ok_ = false;
        }

        release(render);
        release(client);
        release(dev);
        if (!quit_ && !running)
            WaitForSingleObject(wake, 1000);            /* no device: retry */
    }

    release(en);
    if (tick != nullptr)
        CloseHandle(tick);
    if (com)
        CoUninitialize();
}

}  // namespace ppj
