/*
 * PSP-Projector for Windows: shows the PSP's screen and plays its sound.
 *
 * The window is the product: plug in the PSP, start a game, and the picture
 * appears. Controls sit in a bar that only shows while the mouse is over the
 * window, so a shared window (Discord, OBS) shows nothing but the game.
 */
#include <windows.h>
#include <windowsx.h>
#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "audio_out.h"
#include "core/pacing.h"
#include "core/util.h"
#include "driver_setup.h"
#include "gfx.h"
#include "installer.h"
#include "log.h"
#include "pro.h"
#include "render_test.h"
#include "resource.h"
#include "session.h"
#include "settings.h"
#include "sysdll.h"
#include "ticker.h"
#include "version.h"

using namespace ppj;

namespace {

const wchar_t kClassName[] = L"PSP-Projector.Window";
const wchar_t kTitle[] = L"PSP-Projector";
const UINT WM_APP_FRAME = WM_APP + 1;
const UINT WM_APP_STATUS = WM_APP + 2;
const UINT WM_APP_DRIVER_ASK = WM_APP + 3;      /* offer to set up the USB driver   */
const UINT WM_APP_DRIVER_DONE = WM_APP + 4;     /* wParam: the helper's exit code   */
const UINT WM_APP_TICK = WM_APP + 5;            /* the next picture (ticker.h)      */
const UINT_PTR kTimer = 1;
const DWORD kOverlayHoldMs = 2500;
/* Frame generation shows a frame about this much later (one picture goes
   before it, and it waits for the screen): the sound is held back as long. */
const int kFrameGenSoundMs = 25;

enum {
    ID_FPS_60 = 100, ID_FPS_30, ID_FPS_20, ID_FPS_15,
    ID_COLOR_16 = 110, ID_COLOR_32,
    ID_SCALE_SHARP = 120, ID_SCALE_SMOOTH, ID_SCALE_WHOLE, ID_SCALE_UPSCALED, ID_SCALE_PIXELART,
    ID_PRIO_AUTO = 130, ID_PRIO_GAME, ID_PRIO_BALANCED, ID_PRIO_STREAM,
    ID_DELAY_SHORT = 140, ID_DELAY_NORMAL, ID_DELAY_SAFE,
    ID_SIZE_1 = 150, ID_SIZE_2, ID_SIZE_3, ID_SIZE_4,
    ID_TOPMOST = 160, ID_STATS, ID_FULLSCREEN, ID_SHOT_SAVE, ID_SHOT_COPY, ID_SHOT_FOLDER, ID_MUTE,
    ID_USERMEM = 170, ID_INSTALL, ID_ABOUT,
    ID_FRAMEGEN = 180
};

enum { BTN_NONE = 0, BTN_MUTE, BTN_SLIDER, BTN_SHOT, BTN_FULL, BTN_MENU, BTN_ACTION };

/* Glyphs of the "Segoe MDL2 Assets" icon font that ships with Windows. */
const wchar_t kGlyphVolume[] = L"\xE767";
const wchar_t kGlyphMute[] = L"\xE74F";
const wchar_t kGlyphCamera[] = L"\xE722";
const wchar_t kGlyphFull[] = L"\xE740";
const wchar_t kGlyphWindow[] = L"\xE73F";
const wchar_t kGlyphSettings[] = L"\xE713";

struct Hit {
    int id;
    D2D1_RECT_F rc;
};

struct App {
    HINSTANCE inst = nullptr;
    HWND hwnd = nullptr;
    Settings cfg;
    AudioMixer mixer;
    std::unique_ptr<AudioOut> audio;
    std::unique_ptr<Session> session;
    Status st;

    /* Drawing */
    ID2D1Factory* d2d = nullptr;
    IDWriteFactory* dw = nullptr;
    ID2D1RenderTarget* rt = nullptr;            /* where the interface is drawn: hwnd_rt,
                                                   or the Direct3D picture's (gfx)    */
    ID2D1HwndRenderTarget* hwnd_rt = nullptr;
    ID2D1SolidColorBrush* brush = nullptr;
    ID2D1Bitmap* frame_bmp = nullptr;
    ID2D1BitmapRenderTarget* pre_rt = nullptr;
    int pre_w = 0, pre_h = 0;
    IDWriteTextFormat *tf_title = nullptr, *tf_body = nullptr, *tf_small = nullptr;
    IDWriteTextFormat *tf_icon = nullptr, *tf_bar = nullptr, *tf_button = nullptr;
    float scale = 1.0f;         /* DPI / 96                                 */
    int cw = 1, ch = 1;         /* client size, pixels                      */

    /* Newest frame */
    std::vector<uint32_t> frame;
    int fw = 0, fh = 0;
    int bmp_w = 0, bmp_h = 0;
    uint64_t serial = 0;
    bool bmp_dirty = false;
    uint32_t frame_psp_us = 0;  /* when the PSP copied it (its clock)       */

    /* Raven Suite Pro (pro.h): the Direct3D picture, used while one of its
       features is on, and frame generation's timing. */
    Pro pro;
    std::unique_ptr<Gfx> gfx;
    bool gfx_dirty = false;     /* the newest frame is not in it yet        */
    bool gfx_off = false;       /* it does not work on this PC              */
    int gfx_lost = 0;           /* times in a row it had to be made again   */
    FramePacer pacer;
    Ticker ticker;
    FrameLook look = {};
    bool have_look = false;
    uint64_t made_seen = 0;     /* for "pictures made a second"             */
    DWORD made_at = 0;
    float made_rate = 0;

    /* Interaction */
    std::vector<Hit> hits;
    int hot = BTN_NONE, down = BTN_NONE;
    bool mouse_in = false, tracking = false, drag_volume = false;
    DWORD last_move = 0;
    float overlay = 1.0f;       /* 0 = hidden, 1 = fully shown              */
    bool cursor_hidden = false;
    bool fullscreen = false;
    WINDOWPLACEMENT saved_wp = {};
    LONG saved_style = 0;
    std::wstring toast;
    DWORD toast_until = 0;

    /* Plugin installer */
    const void* prx = nullptr;
    size_t prx_size = 0;
    std::vector<PspDrive> drives;
    DWORD drives_checked = 0;
    const wchar_t* action_label = nullptr;

    /* USB driver setup (driver_setup.h) */
    bool driver_busy = false;   /* the elevated helper is running           */
    bool driver_asked = false;  /* the automatic question was shown since
                                   the last PSP that connected              */
};

App g;

template <typename T>
void release(T*& p)
{
    if (p != nullptr) {
        p->Release();
        p = nullptr;
    }
}

std::wstring fmt(const wchar_t* f, ...)
{
    wchar_t buf[512];
    va_list ap;
    va_start(ap, f);
    int n = _vsnwprintf(buf, 511, f, ap);
    va_end(ap);
    if (n < 0 || n > 511)
        n = 511;
    buf[n] = 0;
    return buf;
}

float px(float dip) { return std::floor(dip * g.scale + 0.5f); }

bool streaming() { return g.st.state == LinkState::Streaming; }

/* ---- drawing helpers --------------------------------------------------------- */

void set_color(float r, float gr, float b, float a)
{
    D2D1_COLOR_F c = { r, gr, b, a };
    g.brush->SetColor(&c);
}

void fill(const D2D1_RECT_F& rc)
{
    g.rt->FillRectangle(&rc, g.brush);
}

void fill_round(const D2D1_RECT_F& rc, float radius)
{
    D2D1_ROUNDED_RECT rr = { rc, radius, radius };
    g.rt->FillRoundedRectangle(&rr, g.brush);
}

void text(const std::wstring& s, IDWriteTextFormat* tf, const D2D1_RECT_F& rc)
{
    if (tf != nullptr && !s.empty())
        g.rt->DrawText(s.c_str(), (UINT32)s.size(), tf, &rc, g.brush,
                       D2D1_DRAW_TEXT_OPTIONS_CLIP, DWRITE_MEASURING_MODE_NATURAL);
}

IDWriteTextFormat* make_format(const wchar_t* family, float size, DWRITE_FONT_WEIGHT weight,
                               DWRITE_TEXT_ALIGNMENT align, DWRITE_PARAGRAPH_ALIGNMENT valign)
{
    IDWriteTextFormat* tf = nullptr;
    if (g.dw == nullptr ||
        FAILED(g.dw->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                      DWRITE_FONT_STRETCH_NORMAL, size, L"", &tf)))
        return nullptr;
    tf->SetTextAlignment(align);
    tf->SetParagraphAlignment(valign);
    return tf;
}

void make_formats()
{
    release(g.tf_title);
    release(g.tf_body);
    release(g.tf_small);
    release(g.tf_icon);
    release(g.tf_bar);
    release(g.tf_button);
    const DWRITE_TEXT_ALIGNMENT C = DWRITE_TEXT_ALIGNMENT_CENTER, L = DWRITE_TEXT_ALIGNMENT_LEADING;
    const DWRITE_PARAGRAPH_ALIGNMENT N = DWRITE_PARAGRAPH_ALIGNMENT_NEAR, M = DWRITE_PARAGRAPH_ALIGNMENT_CENTER;
    g.tf_title = make_format(L"Segoe UI", px(24), DWRITE_FONT_WEIGHT_SEMI_BOLD, C, N);
    g.tf_body = make_format(L"Segoe UI", px(15), DWRITE_FONT_WEIGHT_NORMAL, C, N);
    g.tf_small = make_format(L"Consolas", px(12), DWRITE_FONT_WEIGHT_NORMAL, L, N);
    g.tf_icon = make_format(L"Segoe MDL2 Assets", px(16), DWRITE_FONT_WEIGHT_NORMAL, C, M);
    g.tf_bar = make_format(L"Segoe UI", px(13), DWRITE_FONT_WEIGHT_NORMAL, L, M);
    g.tf_button = make_format(L"Segoe UI", px(14), DWRITE_FONT_WEIGHT_SEMI_BOLD, C, M);
    if (g.tf_bar != nullptr)
        g.tf_bar->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
}

/* ---- Raven Suite Pro: which picture, drawn by what --------------------------------- */

/* The picture the settings ask for, as far as this PC may show it. */
Filter picture_filter()
{
    if (g.pro.upscaling && g.cfg.upscale == 1)
        return Filter::Upscaled;
    if (g.pro.upscaling && g.cfg.upscale == 2)
        return Filter::PixelArt;
    return g.cfg.sharp ? Filter::Sharp : Filter::Smooth;
}

bool frame_gen_on()
{
    return g.pro.frame_generation && g.cfg.frame_gen && !g.gfx_off;
}

/* True while the Direct3D picture draws the window. Without a Pro feature
   in use, the window is drawn exactly as it always was. */
bool want_gfx()
{
    Filter f = picture_filter();
    return !g.gfx_off && (frame_gen_on() || f == Filter::Upscaled || f == Filter::PixelArt);
}

void redraw();

/* After a change of the settings, or of what Pro allows on this PC. */
void apply_picture()
{
    const bool gen = frame_gen_on();
    if (gen && !g.ticker.running())
        g.ticker.start(g.hwnd, WM_APP_TICK);
    else if (!gen && g.ticker.running())
        g.ticker.stop();
    if (g.gfx != nullptr)
        g.gfx->set_motion(gen);
    g.pacer.reset();
    g.have_look = false;
    g.made_seen = 0;
    g.made_rate = 0;
    g.mixer.set_target_ms(g.cfg.audio_delay_ms + (gen ? kFrameGenSoundMs : 0));
    if (g.hwnd != nullptr)
        redraw();
}

void discard_target()
{
    release(g.pre_rt);
    release(g.frame_bmp);
    release(g.brush);
    if (g.gfx != nullptr)
        g.gfx->drop_ui();           /* g.rt was its */
    else
        release(g.hwnd_rt);
    g.rt = nullptr;
    g.hwnd_rt = nullptr;
    g.bmp_w = g.bmp_h = 0;
    g.pre_w = g.pre_h = 0;
}

void drop_gfx()
{
    discard_target();
    g.gfx.reset();
    g.gfx_dirty = true;
}

/* The Direct3D picture cannot be used on this PC: the plain one from now on. */
void gfx_failed(const std::string& why)
{
    log("gfx: given up: %s", why.c_str());
    drop_gfx();
    g.gfx_off = true;
    apply_picture();
    g.toast = L"This PC's graphics cannot draw that picture: the plain one is shown";
    g.toast_until = GetTickCount() + 6000;
}

bool ensure_target()
{
    if ((g.gfx != nullptr) != want_gfx())
        drop_gfx();                 /* the other way of drawing from now on */
    if (g.rt != nullptr)
        return true;
    if (g.d2d == nullptr)
        return false;
    if (want_gfx()) {
        if (g.gfx == nullptr) {
            std::string why;
            g.gfx = Gfx::create(false, &why);
            if (g.gfx != nullptr && !g.gfx->attach(g.hwnd, g.cw, g.ch)) {
                why = "no picture for the window";
                g.gfx.reset();
            }
            if (g.gfx == nullptr) {
                gfx_failed(why);
                return ensure_target();
            }
            g.gfx->set_motion(frame_gen_on());
            g.gfx_dirty = true;
            g.have_look = false;
            g.pacer.reset();
        }
        g.rt = g.gfx->ui(g.d2d);
        if (g.rt == nullptr) {
            gfx_failed("nothing to draw the controls on");
            return ensure_target();
        }
    } else {
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.0f, 96.0f);
        D2D1_HWND_RENDER_TARGET_PROPERTIES hprops = D2D1::HwndRenderTargetProperties(
            g.hwnd, D2D1::SizeU((UINT32)g.cw, (UINT32)g.ch), D2D1_PRESENT_OPTIONS_IMMEDIATELY);
        if (FAILED(g.d2d->CreateHwndRenderTarget(&props, &hprops, &g.hwnd_rt)))
            return false;
        g.rt = g.hwnd_rt;
    }
    D2D1_COLOR_F white = { 1, 1, 1, 1 };
    if (FAILED(g.rt->CreateSolidColorBrush(&white, nullptr, &g.brush))) {
        discard_target();
        return false;
    }
    g.bmp_dirty = true;
    return true;
}

/* Bring the Direct2D bitmap up to date with the newest frame. */
void update_bitmap()
{
    if (g.frame.empty() || g.fw <= 0 || g.fh <= 0)
        return;
    if (g.frame_bmp == nullptr || g.bmp_w != g.fw || g.bmp_h != g.fh) {
        release(g.frame_bmp);
        release(g.pre_rt);
        g.pre_w = g.pre_h = 0;
        D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.0f, 96.0f);
        if (FAILED(g.rt->CreateBitmap(D2D1::SizeU((UINT32)g.fw, (UINT32)g.fh), g.frame.data(),
                                      (UINT32)g.fw * 4, &bp, &g.frame_bmp))) {
            g.frame_bmp = nullptr;
            return;
        }
        g.bmp_w = g.fw;
        g.bmp_h = g.fh;
    } else if (g.bmp_dirty) {
        g.frame_bmp->CopyFromMemory(nullptr, g.frame.data(), (UINT32)g.fw * 4);
    }
    g.bmp_dirty = false;
}

/* Where the picture goes: as large as fits, centred, never distorted. */
D2D1_RECT_F picture_rect()
{
    int fw = g.fw > 0 ? g.fw : 480, fh = g.fh > 0 ? g.fh : 272;
    float s = std::min((float)g.cw / fw, (float)g.ch / fh);
    if (g.cfg.whole_number && s >= 1.0f)
        s = std::floor(s);
    float w = std::floor(fw * s + 0.5f), h = std::floor(fh * s + 0.5f);
    float x = std::floor((g.cw - w) / 2), y = std::floor((g.ch - h) / 2);
    return D2D1::RectF(x, y, x + w, y + h);
}

void draw_picture(float opacity)
{
    update_bitmap();
    if (g.frame_bmp == nullptr)
        return;
    D2D1_RECT_F dst = picture_rect();
    float s = (dst.right - dst.left) / (float)g.bmp_w;
    int k = (int)std::ceil(s - 0.01f);
    k = std::max(1, std::min(8, k));

    if (!g.cfg.sharp || k <= 1) {
        g.rt->DrawBitmap(g.frame_bmp, &dst, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, nullptr);
        return;
    }
    /*
     * Crisp enlargement: first multiply each pixel by a whole number with no
     * blending, then let the last fraction be smoothed. Pixels stay sharp
     * and evenly sized at any window size.
     */
    int pw = g.bmp_w * k, ph = g.bmp_h * k;
    if (g.pre_rt == nullptr || g.pre_w != pw || g.pre_h != ph) {
        release(g.pre_rt);
        D2D1_SIZE_F sz = D2D1::SizeF((float)pw, (float)ph);
        D2D1_SIZE_U szu = D2D1::SizeU((UINT32)pw, (UINT32)ph);
        if (FAILED(g.rt->CreateCompatibleRenderTarget(&sz, &szu, nullptr,
                                                      D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE, &g.pre_rt)))
            g.pre_rt = nullptr;
        g.pre_w = pw;
        g.pre_h = ph;
    }
    ID2D1Bitmap* big = nullptr;
    if (g.pre_rt != nullptr) {
        D2D1_RECT_F all = D2D1::RectF(0, 0, (float)pw, (float)ph);
        g.pre_rt->BeginDraw();
        g.pre_rt->DrawBitmap(g.frame_bmp, &all, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, nullptr);
        if (FAILED(g.pre_rt->EndDraw(nullptr, nullptr)) || FAILED(g.pre_rt->GetBitmap(&big)))
            big = nullptr;
    }
    if (big != nullptr) {
        g.rt->DrawBitmap(big, &dst, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, nullptr);
        big->Release();
    } else {
        g.rt->DrawBitmap(g.frame_bmp, &dst, opacity, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, nullptr);
    }
}

/* Give the Direct3D picture the newest frame, and frame generation its turn. */
void feed_gfx()
{
    if (g.gfx == nullptr || !g.gfx_dirty || g.frame.empty() || g.fw <= 0)
        return;
    g.gfx_dirty = false;
    const bool gen = frame_gen_on();
    bool follows = false;
    if (gen) {
        /* A cut to another scene has nothing in between. */
        FrameLook look = frame_look(g.frame.data(), g.fw, g.fh);
        follows = g.have_look && frames_follow(g.look, look);
        g.look = look;
        g.have_look = true;
    }
    g.gfx->push_frame(g.frame.data(), g.fw, g.fh, follows);
    if (gen)
        g.pacer.on_frame(g.frame_psp_us, g.gfx->can_interpolate());
}

void draw_picture_gfx(float opacity, const float behind[3])
{
    feed_gfx();
    D2D1_RECT_F dst = picture_rect();
    Gfx::Picture p;
    p.x = dst.left;
    p.y = dst.top;
    p.w = dst.right - dst.left;
    p.h = dst.bottom - dst.top;
    p.filter = picture_filter();
    p.opacity = opacity;
    p.behind[0] = behind[0];
    p.behind[1] = behind[1];
    p.behind[2] = behind[2];
    p.t = frame_gen_on() && streaming() ? g.pacer.t() : 1.0f;
    g.gfx->draw(p);
}

#ifdef PPJ_PRO_UNLOCKED
/* Test builds started with --log: two pictures of the window, one after the
   other, as files in the temporary folder (what was drawn, not the screen). */
void test_picture()
{
    static int count = 0;
    if (!log_enabled() || !streaming())
        return;
    count++;
    if (count != 240 && count != 241)
        return;
    std::vector<uint32_t> px;
    wchar_t dir[MAX_PATH];
    if (!g.gfx->read(&px) || GetTempPathW(MAX_PATH, dir) == 0)
        return;
    std::vector<uint8_t> png = png_encode(px.data(), g.gfx->width(), g.gfx->height());
    std::wstring path = std::wstring(dir) + (count == 240 ? L"psp-projector-window-a.png" : L"psp-projector-window-b.png");
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD put = 0;
    if (f != INVALID_HANDLE_VALUE) {
        WriteFile(f, png.data(), (DWORD)png.size(), &put, nullptr);
        CloseHandle(f);
    }
    log("test: picture %d saved, t=%.2f", count, (double)g.pacer.t());
}
#endif

/* ---- text for the current state ------------------------------------------------ */

const wchar_t* model_name(int model)
{
    switch (model) {
    case 0: return L"PSP-1000";
    case 1: return L"PSP-2000";
    case 2: case 3: case 6: case 8: return L"PSP-3000";
    case 4: return L"PSP Go";
    case 10: return L"PSP Street";
    default: return L"PSP";
    }
}

const PspDrive* stick()
{
    return g.drives.empty() ? nullptr : &g.drives[0];
}

/* Title, explanation and optional button for the screen shown instead of
   (or over) the picture. Returns false when the picture needs no cover. */
bool state_card(std::wstring* title, std::wstring* body, const wchar_t** action)
{
    *action = nullptr;
    DWORD age = GetTickCount() - g.st.state_since;

    switch (g.st.state) {
    case LinkState::NoDevice:
        *title = L"Waiting for your PSP";
        *body = L"Connect the PSP to this PC with a USB cable and start a game.\n"
                L"The picture appears here on its own.";
        return true;
    case LinkState::StorageMode: {
        const PspDrive* d = stick();
        *title = L"PSP is in USB mode";
        if (d == nullptr) {
            *body = L"Leave USB mode on the PSP and start a game to begin streaming.";
        } else if (d->ready()) {
            *body = L"The PSP-Projector plugin is installed on this PSP.\n"
                    L"Leave USB mode on the PSP and start a game.";
        } else if (d->plugin_present && !d->plugin_current) {
            *body = L"This PSP has a different version of the PSP-Projector plugin.";
            *action = L"Update plugin";
        } else if (d->plugin_current) {
            *body = L"The plugin is on this PSP but is switched off.";
            *action = L"Switch plugin on";
        } else {
            *body = L"The PSP-Projector plugin is not on this PSP yet.";
            *action = L"Install plugin";
        }
        return true;
    }
    case LinkState::NoDriver:
        if (g.driver_busy) {
            *title = L"Setting up the driver\x2026";
            *body = L"If Windows asks for permission, choose Yes.";
            return true;
        }
        *title = L"PSP found, but Windows has no driver for it yet";
        *body = L"PSP-Projector can set up WinUSB, the USB driver that comes with Windows.\n"
                L"Nothing is downloaded. Windows will ask for permission first.";
        *action = L"Set up driver";
        return true;
    case LinkState::Opening:
        *title = L"Connecting\x2026";
        *body = age > 4000
            ? L"Windows shows the PSP but it cannot be opened. Close other programs\n"
              L"that use it (RemoteJoyLite, PSPLink), or replug the cable."
            : L"";
        return true;
    case LinkState::WaitingPlugin:
        *title = L"PSP connected";
        *body = age > 6000
            ? L"The PSP is not answering. Make sure the PSP-Projector plugin is the only\n"
              L"screen-streaming plugin switched on, then restart the game."
            : L"Starting the stream\x2026";
        return true;
    case LinkState::BadVersion:
        *title = L"The plugin on the PSP needs updating";
        *body = L"Put the PSP in USB mode (Settings \x2192 USB Connection) and this window\n"
                L"will offer to update it.";
        return true;
    case LinkState::Streaming:
        if (g.st.have_info && g.st.info.video_state == PPJ_VIDEO_NOMEM) {
            *title = L"The PSP has no memory to spare for video";
            *body = g.cfg.stream.use_game_memory
                ? L"This game leaves too little free memory. Sound is still streamed."
                : L"Sound is still streamed. To try video anyway, open the menu and turn on\n"
                  L"Advanced \x2192 Let the plugin use game memory.";
            return true;
        }
        if (g.fw == 0) {
            *title = L"";
            *body = L"Waiting for the first picture\x2026";
            return age > 1500;
        }
        return false;
    }
    return false;
}

std::wstring bar_text()
{
    switch (g.st.state) {
    case LinkState::Streaming: {
        std::wstring s = g.st.have_info ? model_name(g.st.info.model) : L"PSP";
        if (g.fw > 0)
            s += fmt(L"   \x00B7   %d\x00D7%d", g.fw, g.fh);
        if (g.st.fps > 0)
            s += fmt(L"   \x00B7   %.0f fps", g.st.fps);
        if (g.st.have_info && g.st.info.video_state == PPJ_VIDEO_HALF)
            s += L"   \x00B7   half size (PSP low on memory)";
        if (g.st.have_info && g.st.info.audio_state != PPJ_AUDIO_ON)
            s += L"   \x00B7   no sound";
        /* An older plugin streams too, but copies more than it has to. */
        if (g.st.have_info && g.st.info.plugin_version < PPJ_PLUGIN_VERSION)
            s += L"   \x00B7   plugin update ready (put the PSP in USB mode)";
        return s;
    }
    case LinkState::StorageMode: return L"PSP in USB mode";
    case LinkState::NoDriver: return g.driver_busy ? L"Setting up driver" : L"Driver missing";
    case LinkState::Opening: return L"Connecting";
    case LinkState::WaitingPlugin: return L"PSP connected";
    case LinkState::BadVersion: return L"Plugin needs updating";
    default: return L"No PSP";
    }
}

std::wstring stats_text()
{
    const Status& s = g.st;
    AudioMixer::Stats a = g.mixer.stats();
    std::wstring t;
    t += fmt(L"picture  %.1f fps   %.2f MB/s   %d\x00D7%d\n", s.fps, s.mbps, g.fw, g.fh);
    if (g.gfx != nullptr) {
        Filter f = picture_filter();
        t += fmt(L"window   Direct3D   %ls", f == Filter::Upscaled ? L"upscaled" : f == Filter::PixelArt ? L"pixel art"
                                             : f == Filter::Sharp ? L"sharp" : L"smooth");
        if (frame_gen_on())
            t += fmt(L"   %.0f pictures a second made in between%ls   left out %llu", g.made_rate,
                     g.ticker.with_screen() ? L"" : L" (own clock)", (unsigned long long)g.pacer.skipped());
        t += L"\n";
    }
    if (s.have_stats) {
        t += fmt(L"psp      grab %.1f ms   send %.1f ms   skipped %u   priority %d%ls\n",
                 s.stats.capture_us / 1000.0, s.stats.send_us / 1000.0,
                 (unsigned)s.stats.video_torn, s.capture_priority,
                 s.held_back ? L" (ahead of the game it slowed the game)" : L"");
        if (s.game_fps >= 0)
            t += fmt(L"game     %.0f pictures a second   nothing new to copy %u times\n",
                     s.game_fps, (unsigned)s.video_same);
        if (s.have_more)
            t += fmt(L"threads  game's busiest: priority %d (%d%%), %d (%d%%)   copying %d%%\n",
                     (int)s.more.busy_prio[0], (int)s.more.busy_share[0], (int)s.more.busy_prio[1],
                     (int)s.more.busy_share[1], (int)s.more.capture_share);
    }
    t += fmt(L"sound    margin %.0f ms   speed %+.2f%%   late %llu   jumps %llu   psp-dropped %u\n",
             a.slack_ms, (a.ratio - 1.0) * 100.0, (unsigned long long)a.late_frames,
             (unsigned long long)a.resyncs, s.have_stats ? (unsigned)s.stats.audio_dropped : 0u);
    t += fmt(L"link     lost %llu   bad bytes %llu   broken frames %llu   ",
             (unsigned long long)s.lost_packets, (unsigned long long)s.bad_bytes,
             (unsigned long long)s.broken_frames);
    t += std::wstring(s.backend.begin(), s.backend.end());
    if (s.have_info) {
        t += fmt(L"   usb speed %d\n", (int)s.info.usb_speed);
        t += fmt(L"memory   video in partition %d   sound in %d   free: kernel %u K  game %u K  spare %u K",
                 (int)s.info.video_partition, (int)s.info.audio_partition,
                 (unsigned)(s.info.free_kernel / 1024), (unsigned)(s.info.free_user / 1024),
                 (unsigned)(s.info.free_ext / 1024));
    }
    return t;
}

/* ---- layout and painting --------------------------------------------------------- */

bool inside(const D2D1_RECT_F& rc, int x, int y)
{
    return x >= rc.left && x < rc.right && y >= rc.top && y < rc.bottom;
}

int hit_test(int x, int y)
{
    for (const Hit& h : g.hits)
        if (inside(h.rc, x, y))
            return h.id;
    return BTN_NONE;
}

const D2D1_RECT_F* hit_rect(int id)
{
    for (const Hit& h : g.hits)
        if (h.id == id)
            return &h.rc;
    return nullptr;
}

void draw_icon_button(int id, const wchar_t* glyph, float x, float y, float size, float alpha)
{
    D2D1_RECT_F rc = D2D1::RectF(x, y, x + size, y + size);
    g.hits.push_back({ id, rc });
    if (g.hot == id || g.down == id) {
        set_color(1, 1, 1, (g.down == id ? 0.28f : 0.16f) * alpha);
        fill_round(rc, px(6));
    }
    set_color(1, 1, 1, 0.95f * alpha);
    text(glyph, g.tf_icon, rc);
}

void draw_bar(float alpha)
{
    const float bar_h = px(48), btn = px(34), gap = px(4), margin = px(8);

    /* A soft dark fade so the controls read on any picture. */
    const int bands = 12;
    for (int i = 0; i < bands; i++) {
        float t0 = (float)i / bands, t1 = (float)(i + 1) / bands;
        float a = 0.72f * (1.0f - t0) * (1.0f - t0);
        set_color(0, 0, 0, a * alpha);
        fill(D2D1::RectF(0, t0 * bar_h * 1.5f, (float)g.cw, t1 * bar_h * 1.5f));
    }

    float y = (bar_h - btn) / 2;
    float x = g.cw - margin - btn;
    draw_icon_button(BTN_MENU, kGlyphSettings, x, y, btn, alpha);
    x -= btn + gap;
    draw_icon_button(BTN_FULL, g.fullscreen ? kGlyphWindow : kGlyphFull, x, y, btn, alpha);
    x -= btn + gap;
    draw_icon_button(BTN_SHOT, kGlyphCamera, x, y, btn, alpha);

    /* Volume: slider, then the speaker button to its left. */
    const float slider_w = px(84);
    x -= slider_w + gap * 3;
    D2D1_RECT_F slider = D2D1::RectF(x, y, x + slider_w, y + btn);
    g.hits.push_back({ BTN_SLIDER, slider });
    float mid = (slider.top + slider.bottom) / 2;
    float v = g.cfg.muted ? 0.0f : g.cfg.volume / 100.0f;
    float knob_x = slider.left + px(6) + v * (slider_w - px(12));
    set_color(1, 1, 1, 0.30f * alpha);
    fill_round(D2D1::RectF(slider.left + px(6), mid - px(1.5f), slider.right - px(6), mid + px(1.5f)), px(1.5f));
    set_color(1, 1, 1, 0.95f * alpha);
    fill_round(D2D1::RectF(slider.left + px(6), mid - px(1.5f), knob_x, mid + px(1.5f)), px(1.5f));
    D2D1_ELLIPSE knob = { { knob_x, mid }, px(6), px(6) };
    g.rt->FillEllipse(&knob, g.brush);
    x -= btn + gap;
    draw_icon_button(BTN_MUTE, (g.cfg.muted || g.cfg.volume == 0) ? kGlyphMute : kGlyphVolume, x, y, btn, alpha);

    /* Status on the left: a dot and a short line of text. */
    float dot_x = margin + px(10);
    if (streaming())
        set_color(0.30f, 0.85f, 0.45f, alpha);
    else if (g.st.state == LinkState::NoDevice)
        set_color(0.60f, 0.60f, 0.62f, alpha);
    else
        set_color(0.98f, 0.75f, 0.25f, alpha);
    D2D1_ELLIPSE dot = { { dot_x, bar_h / 2 }, px(4.5f), px(4.5f) };
    g.rt->FillEllipse(&dot, g.brush);
    set_color(1, 1, 1, 0.95f * alpha);
    text(bar_text(), g.tf_bar, D2D1::RectF(dot_x + px(14), 0, std::max(dot_x + px(14), x - gap), bar_h));
}

void draw_card()
{
    std::wstring title, body;
    const wchar_t* action = nullptr;
    g.action_label = nullptr;
    if (!state_card(&title, &body, &action))
        return;

    float w = std::min((float)g.cw - px(32), px(620));
    float x = (g.cw - w) / 2;
    float lines = 1.0f;
    for (wchar_t c : body)
        if (c == L'\n') lines += 1.0f;
    float title_h = title.empty() ? 0 : px(40);
    float body_h = body.empty() ? 0 : lines * px(22) + px(6);
    float action_h = action ? px(58) : 0;
    float total = title_h + body_h + action_h;
    float y = std::max(px(52), (g.ch - total) / 2);

    set_color(1, 1, 1, 0.96f);
    text(title, g.tf_title, D2D1::RectF(x, y, x + w, y + title_h));
    y += title_h;
    set_color(1, 1, 1, 0.72f);
    text(body, g.tf_body, D2D1::RectF(x, y, x + w, y + body_h));
    y += body_h;

    if (action != nullptr) {
        float bw = px(190), bh = px(38);
        D2D1_RECT_F rc = D2D1::RectF((g.cw - bw) / 2, y + px(14), (g.cw + bw) / 2, y + px(14) + bh);
        g.hits.push_back({ BTN_ACTION, rc });
        g.action_label = action;
        if (g.down == BTN_ACTION)
            set_color(0.16f, 0.42f, 0.86f, 1);
        else if (g.hot == BTN_ACTION)
            set_color(0.30f, 0.58f, 1.0f, 1);
        else
            set_color(0.22f, 0.50f, 0.96f, 1);
        fill_round(rc, px(6));
        set_color(1, 1, 1, 1);
        text(action, g.tf_button, rc);
    }
}

void draw_stats()
{
    std::wstring t = stats_text();
    int lines = 1;
    for (wchar_t ch : t)
        lines += ch == L'\n';
    float h = px(16) * lines + px(14), w = std::min((float)g.cw - px(16), px(640));
    D2D1_RECT_F rc = D2D1::RectF(px(8), g.ch - h - px(8), px(8) + w, g.ch - px(8));
    set_color(0, 0, 0, 0.62f);
    fill_round(rc, px(6));
    set_color(0.85f, 0.95f, 0.88f, 1);
    text(t, g.tf_small, D2D1::RectF(rc.left + px(10), rc.top + px(7), rc.right - px(8), rc.bottom));
}

void draw_toast()
{
    if (g.toast.empty())
        return;
    float w = std::min((float)g.cw - px(24), px(18) + (float)g.toast.size() * px(8.2f)), h = px(34);
    D2D1_RECT_F rc = D2D1::RectF((g.cw - w) / 2, g.ch - h - px(22), (g.cw + w) / 2, g.ch - px(22));
    set_color(0.08f, 0.08f, 0.09f, 0.88f);
    fill_round(rc, h / 2);
    set_color(1, 1, 1, 0.96f);
    text(g.toast, g.tf_button, rc);
}

void paint()
{
    if (!ensure_target()) {
        ValidateRect(g.hwnd, nullptr);
        return;
    }
    g.hits.clear();
    D2D1_COLOR_F black = { 0.035f, 0.035f, 0.043f, 1 };
    if (streaming() && g.fw > 0)
        black = D2D1_COLOR_F{ 0, 0, 0, 1 };

    std::wstring t, b;
    const wchar_t* act = nullptr;
    bool covered = state_card(&t, &b, &act);
    /* While disconnected, the last picture stays faintly visible. */
    if (g.gfx != nullptr) {
        /* The picture by Direct3D, the rest over it as always. */
        const float behind[3] = { black.r, black.g, black.b };
        g.gfx->begin(behind);
        if (g.fw > 0)
            draw_picture_gfx(covered ? 0.18f : 1.0f, behind);
        g.rt->BeginDraw();
    } else {
        g.rt->BeginDraw();
        g.rt->Clear(&black);
        if (g.fw > 0)
            draw_picture(covered ? 0.18f : 1.0f);
    }
    if (covered)
        draw_card();
    if (g.cfg.show_stats && streaming())
        draw_stats();
    draw_toast();
    if (g.overlay > 0.01f)
        draw_bar(g.overlay);

    HRESULT hr = g.rt->EndDraw(nullptr, nullptr);
    bool ok = hr != (HRESULT)D2DERR_RECREATE_TARGET && SUCCEEDED(hr);
    if (g.gfx != nullptr) {
#ifdef PPJ_PRO_UNLOCKED
        test_picture();
#endif
        if (ok && g.gfx->present()) {
            g.gfx_lost = 0;
        } else {
            if (++g.gfx_lost >= 3)
                gfx_failed("the graphics device was lost again and again");
            else
                drop_gfx();         /* the graphics driver restarted: once more */
            InvalidateRect(g.hwnd, nullptr, FALSE);
            return;
        }
    } else if (!ok) {
        discard_target();
    }
    ValidateRect(g.hwnd, nullptr);
}

void redraw()
{
    InvalidateRect(g.hwnd, nullptr, FALSE);
}

void show_toast(const std::wstring& s)
{
    g.toast = s;
    g.toast_until = GetTickCount() + 2600;
    redraw();
}

/* ---- actions ------------------------------------------------------------------------ */

void apply_audio()
{
    g.audio->set_volume(g.cfg.volume / 100.0f);
    g.audio->set_muted(g.cfg.muted);
}

void apply_stream()
{
    g.session->set_options(g.cfg.stream);
    g.cfg.save();
}

void set_volume_from_x(int x)
{
    const D2D1_RECT_F* rc = hit_rect(BTN_SLIDER);
    if (rc == nullptr)
        return;
    float t = (x - (rc->left + px(6))) / std::max(1.0f, (rc->right - rc->left) - px(12));
    g.cfg.volume = (int)std::lround(std::max(0.0f, std::min(1.0f, t)) * 100.0f);
    g.cfg.muted = false;
    apply_audio();
    redraw();
}

void set_fullscreen(bool on)
{
    if (on == g.fullscreen)
        return;
    if (on) {
        g.saved_style = GetWindowLongW(g.hwnd, GWL_STYLE);
        g.saved_wp.length = sizeof(g.saved_wp);
        GetWindowPlacement(g.hwnd, &g.saved_wp);
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(MonitorFromWindow(g.hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongW(g.hwnd, GWL_STYLE, g.saved_style & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(g.hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    } else {
        SetWindowLongW(g.hwnd, GWL_STYLE, g.saved_style);
        SetWindowPlacement(g.hwnd, &g.saved_wp);
        SetWindowPos(g.hwnd, g.cfg.always_on_top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    }
    g.fullscreen = on;
    redraw();
}

/* Resize the window so the picture is shown at a whole multiple. */
void set_window_scale(int k)
{
    if (g.fullscreen)
        set_fullscreen(false);
    if (IsZoomed(g.hwnd))
        ShowWindow(g.hwnd, SW_RESTORE);
    RECT rc = { 0, 0, 480 * k, 272 * k };
    AdjustWindowRectExForDpi(&rc, (DWORD)GetWindowLongW(g.hwnd, GWL_STYLE), FALSE,
                             (DWORD)GetWindowLongW(g.hwnd, GWL_EXSTYLE), GetDpiForWindow(g.hwnd));
    SetWindowPos(g.hwnd, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

std::wstring screenshot_dir()
{
    std::wstring dir;
    PWSTR pics = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, KF_FLAG_CREATE, nullptr, &pics)) && pics != nullptr) {
        dir = std::wstring(pics) + L"\\PSP-Projector";
        CreateDirectoryW(dir.c_str(), nullptr);
    }
    if (pics != nullptr)
        CoTaskMemFree(pics);
    return dir;
}

void save_screenshot()
{
    if (g.frame.empty() || g.fw <= 0) {
        show_toast(L"Nothing to capture yet");
        return;
    }
    std::wstring dir = screenshot_dir();
    std::vector<uint8_t> png = png_encode(g.frame.data(), g.fw, g.fh);
    if (dir.empty() || png.empty()) {
        show_toast(L"Could not save the screenshot");
        return;
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::wstring path = dir + fmt(L"\\PSP %04d-%02d-%02d %02d.%02d.%02d.%03d.png", t.wYear, t.wMonth, t.wDay,
                                  t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD put = 0;
    bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, png.data(), (DWORD)png.size(), &put, nullptr) &&
              put == png.size();
    if (f != INVALID_HANDLE_VALUE)
        CloseHandle(f);
    show_toast(ok ? L"Saved to Pictures\\PSP-Projector" : L"Could not save the screenshot");
}

void copy_screenshot()
{
    if (g.frame.empty() || g.fw <= 0) {
        show_toast(L"Nothing to copy yet");
        return;
    }
    const size_t bytes = (size_t)g.fw * g.fh * 4;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + bytes);
    if (mem == nullptr)
        return;
    BITMAPINFOHEADER* bi = (BITMAPINFOHEADER*)GlobalLock(mem);
    if (bi == nullptr) {
        GlobalFree(mem);
        return;
    }
    ZeroMemory(bi, sizeof(*bi));
    bi->biSize = sizeof(*bi);
    bi->biWidth = g.fw;
    bi->biHeight = g.fh;                 /* bottom-up, as most programs expect */
    bi->biPlanes = 1;
    bi->biBitCount = 32;
    bi->biCompression = BI_RGB;
    uint32_t* dst = (uint32_t*)(bi + 1);
    for (int y = 0; y < g.fh; y++)
        memcpy(dst + (size_t)y * g.fw, &g.frame[(size_t)(g.fh - 1 - y) * g.fw], (size_t)g.fw * 4);
    GlobalUnlock(mem);
    bool ok = false;
    if (OpenClipboard(g.hwnd)) {
        EmptyClipboard();
        ok = SetClipboardData(CF_DIB, mem) != nullptr;
        CloseClipboard();
    }
    if (!ok)
        GlobalFree(mem);
    show_toast(ok ? L"Screenshot copied" : L"Could not use the clipboard");
}

void refresh_drives()
{
    g.drives = find_psp_drives(g.prx, g.prx_size);
    g.drives_checked = GetTickCount();
}

void install_flow()
{
    refresh_drives();
    if (g.drives.empty()) {
        MessageBoxW(g.hwnd,
                    L"No PSP memory stick was found.\n\n"
                    L"On the PSP, quit the game, go to Settings \x2192 USB Connection, "
                    L"wait until Windows shows the memory stick, then try again.",
                    kTitle, MB_OK | MB_ICONINFORMATION);
        return;
    }
    for (const PspDrive& d : g.drives) {
        std::wstring name = d.root.substr(0, 2);
        if (d.ready()) {
            if (g.drives.size() == 1)
                MessageBoxW(g.hwnd,
                            (L"The plugin on the memory stick (" + name + L") is already installed and up to date.\n\n"
                             L"Leave USB mode on the PSP and start a game.").c_str(),
                            kTitle, MB_OK | MB_ICONINFORMATION);
            continue;
        }
        std::wstring q = L"Install the PSP-Projector plugin on the PSP memory stick (" + name + L")?\n\n"
                         L"This copies one file, SEPLUGINS\\psp-projector.prx, and adds up to two lines to "
                         L"SEPLUGINS\\PLUGINS.TXT so that the custom firmware (ARK-4) loads it with games "
                         L"(UMD and ISO) and with homebrew. "
                         L"Nothing else on the memory stick is changed, and a copy of the old "
                         L"PLUGINS.TXT is kept next to it.";
        if (MessageBoxW(g.hwnd, q.c_str(), kTitle, MB_OKCANCEL | MB_ICONQUESTION) != IDOK)
            continue;
        std::wstring err;
        if (install_plugin(d, g.prx, g.prx_size, &err)) {
            MessageBoxW(g.hwnd,
                        L"The plugin is installed.\n\n"
                        L"Leave USB mode on the PSP and start a game. The picture appears in this window.",
                        kTitle, MB_OK | MB_ICONINFORMATION);
        } else {
            MessageBoxW(g.hwnd, err.c_str(), kTitle, MB_OK | MB_ICONWARNING);
        }
    }
    refresh_drives();
    redraw();
}

/* Set up WinUSB for the PSP through an elevated copy of the app. `ask`: the
   app offers it on its own, so explain first; from the button, the card has
   already explained and Windows' own prompt is the confirmation. */
void driver_flow(bool ask)
{
    if (g.driver_busy)
        return;
    if (ask &&
        MessageBoxW(g.hwnd,
                    L"Your PSP is connected, but Windows doesn\x2019t have a driver for it yet.\n\n"
                    L"PSP-Projector can set one up now: WinUSB, the USB driver that comes with Windows. "
                    L"Nothing is downloaded.\n\n"
                    L"Windows will ask for permission to make this change. Set up the driver now?",
                    kTitle, MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    if (g.st.state != LinkState::NoDriver)
        return;                     /* unplugged while the question was open */

    DWORD err = 0;
    HANDLE proc = driver_setup_start(g.hwnd, &err);
    if (proc == nullptr) {
        ppj::log("driver setup not started, error 0x%08lX", (unsigned long)err);
        if (err == ERROR_CANCELLED)
            show_toast(L"Driver setup cancelled");
        else
            MessageBoxW(g.hwnd, driver_setup_message(err).c_str(), kTitle, MB_OK | MB_ICONWARNING);
        return;
    }
    g.driver_busy = true;
    redraw();
    HWND hwnd = g.hwnd;
    std::thread([proc, hwnd] {
        WaitForSingleObject(proc, INFINITE);
        DWORD code = 0;
        if (!GetExitCodeProcess(proc, &code))
            code = GetLastError();
        CloseHandle(proc);
        PostMessageW(hwnd, WM_APP_DRIVER_DONE, (WPARAM)code, 0);
    }).detach();
}

void driver_done(DWORD code)
{
    ppj::log("driver setup finished, result 0x%08lX", (unsigned long)code);
    g.driver_busy = false;
    if (code == kDriverOk) {
        show_toast(L"Driver set up");
    } else {
        MessageBoxW(g.hwnd, driver_setup_message(code).c_str(), kTitle,
                    MB_OK | (code == kDriverReboot || code == kDriverNoDevice ? MB_ICONINFORMATION : MB_ICONWARNING));
    }
    redraw();
}

void show_about()
{
    MessageBoxW(g.hwnd,
                L"PSP-Projector " PPJ_APP_VERSION_W L"\n\n"
                L"Shows the screen of a PSP running custom firmware (ARK-4) and plays its sound, "
                L"over the USB cable.\n\n"
                L"F11  fullscreen          F12  save screenshot\n"
                L"Ctrl+C  copy screenshot  M  mute\n"
                L"1\x2013" L"4  window size         Mouse wheel  volume\n\n"
                L"To share on Discord, share this window. The controls only appear while the mouse "
                L"is over it.\n\n"
                L"The \x201CUpscaled\x201D picture uses AMD FidelityFX Super Resolution 1 "
                L"(\x00A9 2021 Advanced Micro Devices, Inc., MIT licence).",
                L"About PSP-Projector", MB_OK | MB_ICONINFORMATION);
}

/*
 * A Pro feature was asked for. Looks again (the entitlement may be minutes
 * old) and says what to do when this PC has none.
 */
bool pro_allows(bool Pro::*feature, const wchar_t* what)
{
    Pro now = pro_check();
    if (now != g.pro) {
        g.pro = now;
        apply_picture();
    }
    if (g.pro.*feature)
        return true;
    std::wstring text = std::wstring(what) +
        L" is part of Raven Suite Pro, the thank-you for people who support the project.\n\n";
    if (g.pro.expired)
        text += L"Raven Suite has not been able to check this PC's licence key for 30 days, so Pro is paused. "
                L"Open Raven Suite once while the PC is online, then choose this again.";
    else if (g.pro.found)
        text += L"Raven Suite's Pro on this PC could not be confirmed. Open Raven Suite, look at its Pro page, "
                L"then choose this again.";
    else
        text += L"Supporters switch it on in Raven Suite, the app that installs PSP-Projector: open its Pro page "
                L"and enter the key. PSP-Projector then finds it by itself.\n\nMore at raven-suite.com";
    MessageBoxW(g.hwnd, text.c_str(), L"Raven Suite Pro", MB_OK | MB_ICONINFORMATION);
    return false;
}

void show_menu(POINT at)
{
    const Settings& c = g.cfg;
    /* Pro may have come or gone since the window opened. */
    Pro pro = pro_check();
    if (pro != g.pro) {
        g.pro = pro;
        apply_picture();
    }
    auto item = [](HMENU m, UINT id, const wchar_t* label, bool checked, bool radio = true) {
        MENUITEMINFOW mi = {};
        mi.cbSize = sizeof(mi);
        mi.fMask = MIIM_ID | MIIM_STRING | MIIM_STATE | MIIM_FTYPE;
        mi.fType = radio ? MFT_RADIOCHECK : 0;
        mi.fState = checked ? MFS_CHECKED : 0;
        mi.wID = id;
        mi.dwTypeData = const_cast<wchar_t*>(label);
        InsertMenuItemW(m, GetMenuItemCount(m), TRUE, &mi);
    };
    auto sub = [](HMENU parent, HMENU child, const wchar_t* label) {
        AppendMenuW(parent, MF_POPUP, (UINT_PTR)child, label);
    };

    HMENU menu = CreatePopupMenu();

    HMENU fps = CreatePopupMenu();
    item(fps, ID_FPS_60, L"60 fps", c.stream.fps_div == 1);
    item(fps, ID_FPS_30, L"30 fps  (recommended)", c.stream.fps_div == 2);
    item(fps, ID_FPS_20, L"20 fps", c.stream.fps_div == 3);
    item(fps, ID_FPS_15, L"15 fps", c.stream.fps_div == 4);
    sub(menu, fps, L"Frame rate");

    HMENU color = CreatePopupMenu();
    item(color, ID_COLOR_16, L"Standard  (smoothest)", !c.stream.full_color);
    item(color, ID_COLOR_32, L"Full colour  (twice the data)", c.stream.full_color);
    sub(menu, color, L"Picture quality");

    HMENU scale = CreatePopupMenu();
    const Filter filter = picture_filter();
    item(scale, ID_SCALE_SHARP, L"Sharp pixels", filter == Filter::Sharp);
    item(scale, ID_SCALE_SMOOTH, L"Smooth", filter == Filter::Smooth);
    item(scale, ID_SCALE_UPSCALED, g.pro.upscaling ? L"Upscaled  (finer edges; for 3D games)" : L"Upscaled  (Pro)",
         filter == Filter::Upscaled);
    item(scale, ID_SCALE_PIXELART, g.pro.upscaling ? L"Pixel art  (rounded pixels; for 2D games)" : L"Pixel art  (Pro)",
         filter == Filter::PixelArt);
    AppendMenuW(scale, MF_SEPARATOR, 0, nullptr);
    item(scale, ID_SCALE_WHOLE, L"Whole-number sizes only", c.whole_number, false);
    sub(menu, scale, L"Scaling");
    item(menu, ID_FRAMEGEN,
         g.pro.frame_generation ? L"Frame generation  (60 pictures a second)" : L"Frame generation  (Pro)",
         frame_gen_on(), false);

    HMENU prio = CreatePopupMenu();
    item(prio, ID_PRIO_AUTO, L"Automatic", c.stream.priority == 0);
    item(prio, ID_PRIO_GAME, L"Game first  (stream may skip frames)", c.stream.priority == 1);
    item(prio, ID_PRIO_BALANCED, L"Balanced", c.stream.priority == 2);
    item(prio, ID_PRIO_STREAM, L"Stream first  (game may slow slightly)", c.stream.priority == 3);
    sub(menu, prio, L"Smoothness");

    HMENU delay = CreatePopupMenu();
    item(delay, ID_DELAY_SHORT, L"Short  (may crackle)", c.audio_delay_ms <= 25);
    item(delay, ID_DELAY_NORMAL, L"Normal", c.audio_delay_ms > 25 && c.audio_delay_ms < 80);
    item(delay, ID_DELAY_SAFE, L"Long  (most robust)", c.audio_delay_ms >= 80);
    sub(menu, delay, L"Sound delay");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    HMENU size = CreatePopupMenu();
    AppendMenuW(size, MF_STRING, ID_SIZE_1, L"1\x00D7  (480 \x00D7 272)\t1");
    AppendMenuW(size, MF_STRING, ID_SIZE_2, L"2\x00D7  (960 \x00D7 544)\t2");
    AppendMenuW(size, MF_STRING, ID_SIZE_3, L"3\x00D7  (1440 \x00D7 816)\t3");
    AppendMenuW(size, MF_STRING, ID_SIZE_4, L"4\x00D7  (1920 \x00D7 1088)\t4");
    sub(menu, size, L"Window size");
    item(menu, ID_FULLSCREEN, L"Fullscreen\tF11", g.fullscreen, false);
    item(menu, ID_TOPMOST, L"Always on top", c.always_on_top, false);
    item(menu, ID_STATS, L"Show statistics", c.show_stats, false);
    item(menu, ID_MUTE, L"Mute\tM", c.muted, false);

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_SHOT_SAVE, L"Save screenshot\tF12");
    AppendMenuW(menu, MF_STRING, ID_SHOT_COPY, L"Copy screenshot\tCtrl+C");
    AppendMenuW(menu, MF_STRING, ID_SHOT_FOLDER, L"Open screenshot folder");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    HMENU adv = CreatePopupMenu();
    item(adv, ID_USERMEM, L"Let the plugin use game memory  (PSP-1000; may be unstable)",
         c.stream.use_game_memory, false);
    sub(menu, adv, L"Advanced");
    AppendMenuW(menu, MF_STRING, ID_INSTALL, L"Install plugin on PSP\x2026");
    AppendMenuW(menu, MF_STRING, ID_ABOUT, L"About PSP-Projector");

    SetForegroundWindow(g.hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, at.x, at.y, 0, g.hwnd, nullptr);
    DestroyMenu(menu);
}

void on_command(int id)
{
    Settings& c = g.cfg;
    switch (id) {
    case ID_FPS_60: case ID_FPS_30: case ID_FPS_20: case ID_FPS_15:
        c.stream.fps_div = id - ID_FPS_60 + 1;
        apply_stream();
        break;
    case ID_COLOR_16: case ID_COLOR_32:
        c.stream.full_color = (id == ID_COLOR_32);
        apply_stream();
        break;
    case ID_SCALE_SHARP: case ID_SCALE_SMOOTH:
        c.sharp = (id == ID_SCALE_SHARP);
        c.upscale = 0;
        apply_picture();
        break;
    case ID_SCALE_UPSCALED: case ID_SCALE_PIXELART:
        if (!pro_allows(&Pro::upscaling, id == ID_SCALE_UPSCALED ? L"The upscaled picture" : L"The pixel-art picture"))
            return;
        c.upscale = id == ID_SCALE_UPSCALED ? 1 : 2;
        g.gfx_off = false;          /* asked for again: tried again */
        apply_picture();
        break;
    case ID_FRAMEGEN:
        if (!pro_allows(&Pro::frame_generation, L"Frame generation"))
            return;
        c.frame_gen = !c.frame_gen;
        g.gfx_off = false;
        apply_picture();
        if (c.frame_gen)
            show_toast(L"Frame generation on: pictures are made between the game's own");
        break;
    case ID_SCALE_WHOLE:
        c.whole_number = !c.whole_number;
        break;
    case ID_PRIO_AUTO: case ID_PRIO_GAME: case ID_PRIO_BALANCED: case ID_PRIO_STREAM:
        c.stream.priority = id - ID_PRIO_AUTO;
        apply_stream();
        break;
    case ID_DELAY_SHORT: case ID_DELAY_NORMAL: case ID_DELAY_SAFE:
        c.audio_delay_ms = id == ID_DELAY_SHORT ? 20 : id == ID_DELAY_NORMAL ? 40 : 100;
        g.mixer.set_target_ms(c.audio_delay_ms + (frame_gen_on() ? kFrameGenSoundMs : 0));
        break;
    case ID_SIZE_1: case ID_SIZE_2: case ID_SIZE_3: case ID_SIZE_4:
        set_window_scale(id - ID_SIZE_1 + 1);
        break;
    case ID_TOPMOST:
        c.always_on_top = !c.always_on_top;
        SetWindowPos(g.hwnd, c.always_on_top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        break;
    case ID_STATS: c.show_stats = !c.show_stats; break;
    case ID_FULLSCREEN: set_fullscreen(!g.fullscreen); break;
    case ID_MUTE: c.muted = !c.muted; apply_audio(); break;
    case ID_SHOT_SAVE: save_screenshot(); break;
    case ID_SHOT_COPY: copy_screenshot(); break;
    case ID_SHOT_FOLDER: {
        std::wstring dir = screenshot_dir();
        if (!dir.empty())
            ShellExecuteW(g.hwnd, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    }
    case ID_USERMEM:
        c.stream.use_game_memory = !c.stream.use_game_memory;
        apply_stream();
        break;
    case ID_INSTALL: install_flow(); break;
    case ID_ABOUT: show_about(); break;
    default: return;
    }
    c.save();
    redraw();
}

void on_button(int id)
{
    switch (id) {
    case BTN_MUTE: on_command(ID_MUTE); break;
    case BTN_SHOT: on_command(ID_SHOT_SAVE); break;
    case BTN_FULL: on_command(ID_FULLSCREEN); break;
    case BTN_ACTION:
        if (g.st.state == LinkState::NoDriver)
            driver_flow(false);
        else
            install_flow();
        break;
    case BTN_MENU: {
        const D2D1_RECT_F* rc = hit_rect(BTN_MENU);
        POINT p = { rc ? (LONG)rc->left : 0, rc ? (LONG)rc->bottom : 0 };
        ClientToScreen(g.hwnd, &p);
        show_menu(p);
        break;
    }
    default: break;
    }
}

/* ---- window procedure --------------------------------------------------------------- */

void pull_status()
{
    LinkState before = g.st.state;
    g.st = g.session->status();
    if (before != g.st.state) {
        /* Another stream: its first frame follows nothing. */
        g.pacer.reset();
        g.have_look = false;
    }
    if (g.st.state == LinkState::StorageMode && (before != g.st.state || GetTickCount() - g.drives_checked > 2000))
        refresh_drives();
    /* Offer the driver once, after giving Windows a moment to find one
       itself (it does when one was set up before). Once a PSP got through,
       a PSP without a driver is a new device for Windows (another USB port),
       so it is offered again. */
    if (g.st.state == LinkState::WaitingPlugin || g.st.state == LinkState::Streaming)
        g.driver_asked = false;
    if (g.st.state == LinkState::NoDriver && !g.driver_asked && !g.driver_busy &&
        GetTickCount() - g.st.state_since >= 2500) {
        g.driver_asked = true;
        PostMessageW(g.hwnd, WM_APP_DRIVER_ASK, 0, 0);
    }
}

void on_timer()
{
    DWORD now = GetTickCount();
    bool dirty = false;

    /* The bar shows while the mouse moves over the window, and always while
       there is no picture (so the settings are easy to find). */
    bool want = !streaming() || g.down != BTN_NONE || g.drag_volume ||
                (g.mouse_in && now - g.last_move < kOverlayHoldMs);
    float target = want ? 1.0f : 0.0f;
    if (g.overlay != target) {
        float step = want ? 0.34f : 0.12f;
        g.overlay = want ? std::min(1.0f, g.overlay + step) : std::max(0.0f, g.overlay - step);
        dirty = true;
    }
    bool hide = streaming() && g.mouse_in && !want;
    if (hide != g.cursor_hidden) {
        g.cursor_hidden = hide;
        POINT p;
        if (hide && GetCursorPos(&p))
            SetCursorPos(p.x, p.y);     /* makes Windows ask for the cursor again */
    }
    if (!g.toast.empty() && (int32_t)(now - g.toast_until) >= 0) {
        g.toast.clear();
        dirty = true;
    }
    /* Status screens contain text that changes with time. */
    static DWORD last_poll = 0;
    if (now - last_poll > 500) {
        last_poll = now;
        if (g.ticker.running()) {
            uint64_t made = g.pacer.made();
            if (g.made_at != 0 && made >= g.made_seen && now != g.made_at)
                g.made_rate = (float)(made - g.made_seen) * 1000.0f / (float)(now - g.made_at);
            g.made_seen = made;
            g.made_at = now;
            static int quiet = 0;
            if (log_enabled() && ++quiet % 4 == 0)
                log("framegen: %.0f pictures a second made in between, %llu left out, steps %d, %s",
                    (double)g.made_rate, (unsigned long long)g.pacer.skipped(), g.pacer.steps(),
                    g.ticker.with_screen() ? "with the screen" : "own clock");
        }
        if (!streaming() || g.cfg.show_stats) {
            pull_status();
            dirty = true;
        }
    }
    if (dirty)
        redraw();
}

void save_window_pos()
{
    if (g.fullscreen)
        set_fullscreen(false);
    WINDOWPLACEMENT wp;
    wp.length = sizeof(wp);
    if (!GetWindowPlacement(g.hwnd, &wp))
        return;
    RECT frame = { 0, 0, 0, 0 };
    AdjustWindowRectExForDpi(&frame, (DWORD)GetWindowLongW(g.hwnd, GWL_STYLE), FALSE,
                             (DWORD)GetWindowLongW(g.hwnd, GWL_EXSTYLE), GetDpiForWindow(g.hwnd));
    RECT r = wp.rcNormalPosition;
    g.cfg.win_x = r.left;
    g.cfg.win_y = r.top;
    g.cfg.win_w = (r.right - r.left) - (frame.right - frame.left);
    g.cfg.win_h = (r.bottom - r.top) - (frame.bottom - frame.top);
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT:
        paint();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        g.cw = std::max(1, (int)LOWORD(lp));
        g.ch = std::max(1, (int)HIWORD(lp));
        if (g.gfx != nullptr) {
            discard_target();       /* the controls were drawn on the old size's picture */
            if (!g.gfx->resize(g.cw, g.ch))
                drop_gfx();
        } else if (g.hwnd_rt != nullptr) {
            D2D1_SIZE_U sz = D2D1::SizeU((UINT32)g.cw, (UINT32)g.ch);
            if (FAILED(g.hwnd_rt->Resize(&sz)))
                discard_target();
        }
        redraw();
        return 0;
    case WM_DPICHANGED: {
        g.scale = HIWORD(wp) / 96.0f;
        make_formats();
        const RECT* r = (const RECT*)lp;
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO* mm = (MINMAXINFO*)lp;
        mm->ptMinTrackSize.x = (LONG)(360 * g.scale);
        mm->ptMinTrackSize.y = (LONG)(220 * g.scale);
        return 0;
    }
    case WM_TIMER:
        if (wp == kTimer)
            on_timer();
        return 0;

    case WM_APP_FRAME:
        if (g.session->get_frame(&g.frame, &g.fw, &g.fh, &g.serial, &g.frame_psp_us)) {
            g.bmp_dirty = true;
            g.gfx_dirty = true;
            if (g.gfx != nullptr && g.ticker.running() && streaming())
                feed_gfx();         /* shown when the screen takes its next picture */
            else
                redraw();
        }
        return 0;
    case WM_APP_TICK:
        g.ticker.taken();
        if (g.gfx != nullptr && streaming() && g.pacer.tick()) {
            InvalidateRect(hwnd, nullptr, FALSE);
            UpdateWindow(hwnd);     /* now: this picture has one refresh of the screen */
        }
        return 0;
    case WM_APP_STATUS:
        pull_status();
        redraw();
        return 0;
    case WM_APP_DRIVER_ASK:
        if (g.st.state == LinkState::NoDriver)
            driver_flow(true);
        return 0;
    case WM_APP_DRIVER_DONE:
        driver_done((DWORD)wp);
        return 0;

    case WM_MOUSEMOVE: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        g.mouse_in = true;
        g.last_move = GetTickCount();
        if (!g.tracking) {
            TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, hwnd, 0 };
            g.tracking = TrackMouseEvent(&t) != 0;
        }
        if (g.drag_volume) {
            set_volume_from_x(x);
            return 0;
        }
        int hot = hit_test(x, y);
        if (hot != g.hot) {
            g.hot = hot;
            redraw();
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g.mouse_in = false;
        g.tracking = false;
        if (g.hot != BTN_NONE) {
            g.hot = BTN_NONE;
            redraw();
        }
        return 0;
    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        int id = hit_test(x, y);
        if (id == BTN_SLIDER) {
            g.drag_volume = true;
            SetCapture(hwnd);
            set_volume_from_x(x);
        } else if (id != BTN_NONE) {
            g.down = id;
            SetCapture(hwnd);
            redraw();
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        int id = hit_test(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        int was = g.down;
        bool dragged = g.drag_volume;
        g.down = BTN_NONE;
        g.drag_volume = false;
        if (GetCapture() == hwnd)
            ReleaseCapture();
        if (dragged)
            g.cfg.save();
        redraw();
        if (was != BTN_NONE && was == id)
            on_button(id);
        return 0;
    }
    case WM_CAPTURECHANGED:
        g.down = BTN_NONE;
        g.drag_volume = false;
        return 0;
    case WM_LBUTTONDBLCLK:
        if (hit_test(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)) == BTN_NONE)
            set_fullscreen(!g.fullscreen);
        return 0;
    case WM_MOUSEWHEEL: {
        int steps = GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
        if (steps != 0) {
            g.cfg.volume = std::max(0, std::min(100, g.cfg.volume + steps * 5));
            g.cfg.muted = false;
            apply_audio();
            g.cfg.save();
            g.last_move = GetTickCount();
            show_toast(fmt(L"Volume %d%%", g.cfg.volume));
        }
        return 0;
    }
    case WM_CONTEXTMENU: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (p.x == -1 && p.y == -1) {       /* keyboard */
            p.x = p.y = 20;
            ClientToScreen(hwnd, &p);
        }
        show_menu(p);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(g.cursor_hidden ? nullptr : LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_COMMAND:
        on_command(LOWORD(wp));
        return 0;
    case WM_KEYDOWN:
        switch (wp) {
        case VK_F11: set_fullscreen(!g.fullscreen); break;
        case VK_ESCAPE: set_fullscreen(false); break;
        case VK_F12: save_screenshot(); break;
        case 'M': on_command(ID_MUTE); break;
        case 'C': if (GetKeyState(VK_CONTROL) < 0) copy_screenshot(); break;
        case '1': case '2': case '3': case '4': set_window_scale((int)wp - '0'); break;
        default: break;
        }
        return 0;
    case WM_DISPLAYCHANGE:
        redraw();
        return 0;
    case WM_DEVICECHANGE:
        /* A drive or USB device came or went: look again right away. */
        g.drives_checked = 0;
        return TRUE;
    case WM_CLOSE:
        save_window_pos();
        g.cfg.save();
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        g.ticker.stop();
        KillTimer(hwnd, kTimer);
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool create_window()
{
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = g.inst;
    wc.hIcon = LoadIconW(g.inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = kClassName;
    if (!RegisterClassExW(&wc))
        return false;

    const DWORD style = WS_OVERLAPPEDWINDOW;
    const DWORD ex = g.cfg.always_on_top ? WS_EX_TOPMOST : 0;
    g.hwnd = CreateWindowExW(ex, kClassName, kTitle, style, CW_USEDEFAULT, CW_USEDEFAULT, 100, 100,
                             nullptr, nullptr, g.inst, nullptr);
    if (g.hwnd == nullptr)
        return false;

    g.scale = GetDpiForWindow(g.hwnd) / 96.0f;
    int w = g.cfg.win_w >= 240 ? g.cfg.win_w : 960;
    int h = g.cfg.win_h >= 136 ? g.cfg.win_h : 544;
    RECT rc = { 0, 0, w, h };
    AdjustWindowRectExForDpi(&rc, style, FALSE, ex, GetDpiForWindow(g.hwnd));
    int ww = rc.right - rc.left, wh = rc.bottom - rc.top;

    /* Use the remembered position only if it is still on a screen. */
    bool placed = false;
    if (g.cfg.win_x != CW_USEDEFAULT && g.cfg.win_y != CW_USEDEFAULT) {
        RECT want = { g.cfg.win_x, g.cfg.win_y, g.cfg.win_x + ww, g.cfg.win_y + wh };
        if (MonitorFromRect(&want, MONITOR_DEFAULTTONULL) != nullptr) {
            SetWindowPos(g.hwnd, nullptr, want.left, want.top, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
            placed = true;
        }
    }
    if (!placed)
        SetWindowPos(g.hwnd, nullptr, 0, 0, ww, wh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    BOOL dark = TRUE;       /* dark title bar, where Windows supports it */
    auto set_attr = system_fn<HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD)>(L"dwmapi.dll", "DwmSetWindowAttribute");
    if (set_attr != nullptr)
        set_attr(g.hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    return true;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show)
{
    /* The elevated driver setup helper (driver_setup.h): no window, and it
       must not bow out to the running copy that started it. */
    if (wcsstr(GetCommandLineW(), L"--install-winusb") != nullptr) {
        if (wcsstr(GetCommandLineW(), L"--log") != nullptr)
            log_enable(L"driver-setup-log.txt");
        return (int)driver_setup_main();
    }

    /* The Direct3D picture, tried without a window (render_test.h). */
    if (wcsstr(GetCommandLineW(), L"--render-test") != nullptr) {
        if (wcsstr(GetCommandLineW(), L"--log") != nullptr)
            log_enable(L"render-test-log.txt");
        return render_test_main(GetCommandLineW());
    }

    /* One window is enough: a second start just brings the first forward. */
    HANDLE once = CreateMutexW(nullptr, TRUE, L"PSP-Projector.SingleInstance");
    if (once != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(kClassName, nullptr);
        if (other != nullptr) {
            if (IsIconic(other))
                ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
        }
        return 0;
    }

    g.inst = inst;
    if (wcsstr(GetCommandLineW(), L"--demo") != nullptr)
        usb_set_demo(true);
    if (wcsstr(GetCommandLineW(), L"--log") != nullptr)
        log_enable();
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    g.cfg.load();
    /* Test switches for how the plugin reads the picture (see README). */
    g.cfg.stream.cached_read = wcsstr(GetCommandLineW(), L"--uncached-read") == nullptr;
    g.cfg.stream.compare_reads = wcsstr(GetCommandLineW(), L"--compare-reads") != nullptr;
    g.pro = pro_check();
    g.mixer.set_target_ms(g.cfg.audio_delay_ms);

    HRSRC res = FindResourceW(inst, MAKEINTRESOURCEW(IDR_PLUGIN), RT_RCDATA);
    if (res != nullptr) {
        HGLOBAL mem = LoadResource(inst, res);
        g.prx = mem ? LockResource(mem) : nullptr;
        g.prx_size = g.prx ? SizeofResource(inst, res) : 0;
    }

    auto d2d_create = system_fn<HRESULT(WINAPI*)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**)>(
        L"d2d1.dll", "D2D1CreateFactory");
    auto dw_create = system_fn<HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**)>(
        L"dwrite.dll", "DWriteCreateFactory");
    if (d2d_create != nullptr)
        d2d_create(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, (void**)&g.d2d);
    if (dw_create != nullptr)
        dw_create(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&g.dw);

    if (g.d2d == nullptr || !create_window()) {
        MessageBoxW(nullptr, L"PSP-Projector could not start its window (Direct2D is unavailable).", kTitle,
                    MB_OK | MB_ICONERROR);
        return 1;
    }
    make_formats();

    g.audio.reset(new AudioOut(&g.mixer));
    apply_audio();
    g.audio->start();
    g.session.reset(new Session(g.hwnd, WM_APP_FRAME, WM_APP_STATUS, &g.mixer));
    g.session->set_options(g.cfg.stream);
    g.session->start();

    SetTimer(g.hwnd, kTimer, 33, nullptr);
    apply_picture();
    ShowWindow(g.hwnd, show);
    UpdateWindow(g.hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g.session->stop();
    g.audio->stop();
    g.session.reset();
    g.audio.reset();
    g.ticker.stop();
    drop_gfx();
    release(g.tf_title);
    release(g.tf_body);
    release(g.tf_small);
    release(g.tf_icon);
    release(g.tf_bar);
    release(g.tf_button);
    release(g.dw);
    release(g.d2d);
    if (com)
        CoUninitialize();
    if (once != nullptr)
        CloseHandle(once);
    return 0;
}
