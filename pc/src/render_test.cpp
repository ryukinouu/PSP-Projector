/*
 * "PSP-Projector.exe --render-test FOLDER": draws made-up game pictures
 * through the Direct3D picture (gfx.cpp) without a window, and writes what
 * came out as PNG files with a report of measurements next to them. With
 * "--warp" it uses Windows' software renderer instead of the graphics card.
 *
 * The pictures between two frames are compared with the true in-between
 * picture, which a made-up scene can simply be asked for.
 */
#include "render_test.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "core/pacing.h"
#include "core/util.h"
#include "gfx.h"
#include "sysdll.h"

namespace ppj {

namespace {

const int W = 480, H = 272;

uint32_t hash2(int x, int y, uint32_t seed)
{
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + seed * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

uint32_t rgb(int r, int g, int b)
{
    r = std::max(0, std::min(255, r));
    g = std::max(0, std::min(255, g));
    b = std::max(0, std::min(255, b));
    return 0xFF000000u | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

/* The scrolling world: 32-pixel tiles, each with its own colour and drawing. */
uint32_t world(int x, int y)
{
    int tx = (int)std::floor(x / 32.0), ty = (int)std::floor(y / 32.0);
    int u = x - tx * 32, v = y - ty * 32;
    uint32_t h = hash2(tx, ty, 7);
    int r = 60 + (int)(h & 127), g = 70 + (int)((h >> 7) & 127), b = 60 + (int)((h >> 14) & 127);
    int kind = (int)((h >> 21) & 7);

    if (u == 0 || v == 0)
        return rgb(r / 3, g / 3, b / 3);                    /* the tile's edge  */
    switch (kind) {
    case 0: if (((u + v) & 7) < 2) { r += 50; g += 50; b += 50; } break;        /* stripes  */
    case 1: if ((u & 7) == 4 && (v & 7) == 4) { r -= 60; g -= 60; b -= 60; } break;     /* dots     */
    case 2: if (u > 8 && u < 24 && v > 8 && v < 24) { r += 40; b -= 30; } break;        /* a square */
    case 3: { int dx = u - 16, dy = v - 16; if (dx * dx + dy * dy < 81) { g += 60; r -= 20; } break; }   /* a disc */
    case 4: if (u == v || u == 32 - v) { r += 70; g += 70; } break;                      /* a cross  */
    case 5: r += (u * 2) - 32; g += (v * 2) - 32; break;                                 /* a shade  */
    default: if (hash2(x, y, 3) & 1) { r += 12; g += 12; b += 12; } break;               /* dither   */
    }
    return rgb(r, g, b);
}

/* The status display: it never moves. */
bool hud(int x, int y, uint32_t* c)
{
    /* a life bar */
    if (x >= 12 && x < 132 && y >= 10 && y < 22) {
        bool edge = x == 12 || x == 131 || y == 10 || y == 21;
        *c = edge ? rgb(255, 255, 255) : (x < 96 ? rgb(220, 40, 40) : rgb(40, 16, 16));
        return true;
    }
    /* letters: 5 x 7 blocks of dots, white on the picture */
    if (y >= 248 && y < 255 && x >= 300 && x < 468) {
        int cell = (x - 300) / 6, u = (x - 300) % 6, v = y - 248;
        if (u < 5 && (hash2(cell * 8 + u, v, 99) & 3) != 0) {
            *c = rgb(255, 255, 255);
            return true;
        }
    }
    return false;
}

/*
 * Frame `time` of a scene (in sixtieths of a second). The world scrolls by
 * (vx, vy) pixels a sixtieth; a ball crosses it another way; a square turns.
 */
void scene(std::vector<uint32_t>* out, double time, double vx, double vy)
{
    out->resize((size_t)W * H);
    double ox = time * vx, oy = time * vy;
    double bx = 120 + time * (vx * 0.2 + 1.5), by = 150 + 40 * std::sin(time * 0.05);
    double angle = time * 0.02;

    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint32_t c;
            if (hud(x, y, &c)) {
                (*out)[(size_t)y * W + x] = c;
                continue;
            }
            /* The world, at whole pixels when it moves by whole pixels and
               smoothed between them otherwise (as a 3D game's picture is). */
            double wx = x + ox, wy = y + oy;
            int ix = (int)std::floor(wx), iy = (int)std::floor(wy);
            double fx = wx - ix, fy = wy - iy;
            if (fx < 1e-6 && fy < 1e-6) {
                c = world(ix, iy);
            } else {
                double acc[3] = { 0, 0, 0 };
                for (int k = 0; k < 4; k++) {
                    uint32_t p = world(ix + (k & 1), iy + (k >> 1));
                    double w = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
                    acc[0] += w * ((p >> 16) & 255);
                    acc[1] += w * ((p >> 8) & 255);
                    acc[2] += w * (p & 255);
                }
                c = rgb((int)(acc[0] + 0.5), (int)(acc[1] + 0.5), (int)(acc[2] + 0.5));
            }
            /* The ball: an outline, stripes, a soft edge. */
            double dx = x - bx, dy = y - by, dist = std::sqrt(dx * dx + dy * dy);
            if (dist < 23) {
                uint32_t ball = dist > 20 ? rgb(20, 20, 30)
                              : (((int)std::floor((dx + dy + 64) / 6) & 1) ? rgb(250, 210, 60) : rgb(230, 120, 30));
                double cover = std::min(1.0, 23 - dist);
                int r = (int)(((ball >> 16) & 255) * cover + ((c >> 16) & 255) * (1 - cover));
                int g = (int)(((ball >> 8) & 255) * cover + ((c >> 8) & 255) * (1 - cover));
                int b = (int)((ball & 255) * cover + (c & 255) * (1 - cover));
                c = rgb(r, g, b);
            }
            /* The turning square. */
            double sx = (x - 380) * std::cos(angle) + (y - 90) * std::sin(angle);
            double sy = -(x - 380) * std::sin(angle) + (y - 90) * std::cos(angle);
            if (std::fabs(sx) < 26 && std::fabs(sy) < 26)
                c = (std::fabs(sx) > 22 || std::fabs(sy) > 22) ? rgb(255, 255, 255)
                    : ((((int)std::floor(sx / 8) + (int)std::floor(sy / 8)) & 1) ? rgb(40, 90, 200) : rgb(20, 40, 110));
            (*out)[(size_t)y * W + x] = c;
        }
    }
}

double psnr(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b)
{
    double sum = 0;
    for (size_t i = 0; i < a.size() && i < b.size(); i++) {
        for (int s = 0; s < 24; s += 8) {
            double d = (double)((a[i] >> s) & 255) - (double)((b[i] >> s) & 255);
            sum += d * d;
        }
    }
    double mse = sum / (3.0 * a.size());
    return mse <= 1e-9 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / mse);
}

struct Out {
    std::wstring dir;
    FILE* report = nullptr;

    void line(const char* fmt, ...) __attribute__((format(printf, 2, 3)))
    {
        va_list ap;
        va_start(ap, fmt);
        if (report != nullptr) {
            vfprintf(report, fmt, ap);
            fputc('\n', report);
            fflush(report);
        }
        va_end(ap);
    }
    void png(const wchar_t* name, const std::vector<uint32_t>& px, int w, int h)
    {
        std::vector<uint8_t> file = png_encode(px.data(), w, h);
        FILE* f = _wfopen((dir + L"\\" + name).c_str(), L"wb");
        if (f != nullptr) {
            fwrite(file.data(), 1, file.size(), f);
            fclose(f);
        }
    }
};

/* A part of a picture. */
std::vector<uint32_t> crop(const std::vector<uint32_t>& px, int w, int x0, int y0, int cw, int ch)
{
    std::vector<uint32_t> out((size_t)cw * ch);
    for (int y = 0; y < ch; y++)
        for (int x = 0; x < cw; x++)
            out[(size_t)y * cw + x] = px[(size_t)(y0 + y) * w + x0 + x];
    return out;
}

/* How unlike two pictures are, shown: grey is equal. */
std::vector<uint32_t> difference(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b)
{
    std::vector<uint32_t> out(a.size());
    for (size_t i = 0; i < a.size(); i++) {
        int d = 0;
        for (int s = 0; s < 24; s += 8)
            d = std::max(d, std::abs((int)((a[i] >> s) & 255) - (int)((b[i] >> s) & 255)));
        d = std::min(255, d * 3);
        out[i] = rgb(d, d, d);
    }
    return out;
}

double now_ms()
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return 1000.0 * (double)c.QuadPart / (double)f.QuadPart;
}

}  // namespace

int render_test_main(const wchar_t* cmd)
{
    Out out;
    const wchar_t* at = wcsstr(cmd, L"--render-test");
    at += wcslen(L"--render-test");
    while (*at == L' ' || *at == L'"')
        at++;
    while (*at != 0 && *at != L'"' && !(at[0] == L' ' && at[1] == L'-' && at[2] == L'-'))
        out.dir += *at++;
    while (!out.dir.empty() && (out.dir.back() == L' ' || out.dir.back() == L'\\' || out.dir.back() == L'/'))
        out.dir.pop_back();
    if (out.dir.empty())
        return 2;
    CreateDirectoryW(out.dir.c_str(), nullptr);
    out.report = _wfopen((out.dir + L"\\report.txt").c_str(), L"w");
    if (out.report == nullptr)
        return 2;

    const bool software = wcsstr(cmd, L"--warp") != nullptr;
    std::string why;
    std::unique_ptr<Gfx> gfx = Gfx::create(software, &why);
    if (gfx == nullptr) {
        out.line("no picture: %s", why.c_str());
        fclose(out.report);
        return 1;
    }
    out.line("renderer: %s", software ? "Windows' software renderer" : "the graphics card");

    std::vector<uint32_t> f0, f1, f2, got;
    const float black[3] = { 0, 0, 0 };

    /* ---- enlarging ---- */
    scene(&f0, 0, 0.5, 0.25);
    out.png(L"source.png", f0, W, H);
    struct { Filter f; const wchar_t* name; const char* label; } filters[] = {
        { Filter::Sharp, L"scale-sharp", "sharp" }, { Filter::Smooth, L"scale-smooth", "smooth" },
        { Filter::Upscaled, L"scale-upscaled", "upscaled" }, { Filter::PixelArt, L"scale-pixelart", "pixel art" },
    };
    const int scales[] = { 4, 3 };
    for (int k : scales) {
        int ow = W * k, oh = H * k;
        if (!gfx->offscreen(ow, oh)) {
            out.line("no target of %d x %d", ow, oh);
            continue;
        }
        gfx->push_frame(f0.data(), W, H, false);
        for (auto& f : filters) {
            Gfx::Picture p;
            p.w = (float)ow;
            p.h = (float)oh;
            p.filter = f.f;
            double t0 = now_ms();
            const int rounds = 20;
            for (int i = 0; i < rounds; i++) {
                gfx->begin(black);
                gfx->draw(p);
            }
            bool ok = gfx->read(&got);
            double each = (now_ms() - t0) / rounds;
            out.line("enlarge x%d %-10s %s  %.2f ms a picture", k, f.label, ok ? "ok" : "FAILED", each);
            if (ok && k == 4) {
                /* The ball and the letters, at full size. */
                out.png((std::wstring(f.name) + L"-ball.png").c_str(), crop(got, ow, 90 * k, 110 * k, 160 * k, 90 * k), 160 * k, 90 * k);
                out.png((std::wstring(f.name) + L"-text.png").c_str(), crop(got, ow, 300 * k, 182 * k, 160 * k, 90 * k), 160 * k, 90 * k);
            }
            if (ok && k == 3 && f.f == Filter::Upscaled)
                out.png(L"scale-upscaled-whole-x3.png", got, ow, oh);
        }
    }
    /* A size that is no whole multiple, with the picture not at the corner
       and dimmed: what the window does. */
    if (gfx->offscreen(1300, 800)) {
        const float grey[3] = { 0.035f, 0.035f, 0.043f };
        for (auto& f : filters) {
            Gfx::Picture p;
            p.w = 1235;
            p.h = 700;
            p.x = 32;
            p.y = 50;
            p.filter = f.f;
            p.opacity = f.f == Filter::Smooth ? 0.18f : 1.0f;
            p.behind[0] = grey[0];
            p.behind[1] = grey[1];
            p.behind[2] = grey[2];
            gfx->begin(grey);
            gfx->draw(p);
            if (gfx->read(&got)) {
                uint32_t corner = got[0], inside = got[(size_t)400 * 1300 + 650];
                out.line("window  %-10s corner %06x, middle %06x", f.label, corner & 0xFFFFFF, inside & 0xFFFFFF);
                if (f.f == Filter::PixelArt)
                    out.png(L"window-pixelart.png", got, 1300, 800);
            }
        }
    }

    /* ---- pictures in between ---- */
    gfx->offscreen(W, H);
    gfx->set_motion(true);
    struct { double vx, vy; const char* label; const wchar_t* name; } moves[] = {
        { 0, 0, "world still, ball and square move", L"between-still" },
        { 2, 0, "scroll 4 px a frame", L"between-scroll4" },
        { 4, 1, "scroll 8 px a frame, slanted", L"between-scroll8" },
        { 8, 0, "scroll 16 px a frame", L"between-scroll16" },
        { 1.3, 0.4, "slow drift between pixels", L"between-drift" },
        { 14, 3, "scroll 28 px a frame", L"between-scroll28" },
    };
    for (auto& m : moves) {
        /* A 30 fps stream: frames at times 2, 4, .. 12; the truth for the
           picture between the last two is the scene at 11. */
        for (int time = 2; time <= 8; time += 2) {
            scene(&f0, time, m.vx, m.vy);
            gfx->push_frame(f0.data(), W, H, time != 2);
        }
        scene(&f0, 10, m.vx, m.vy);
        scene(&f1, 11, m.vx, m.vy);
        scene(&f2, 12, m.vx, m.vy);
        gfx->push_frame(f0.data(), W, H, true);
        double t0 = now_ms();
        gfx->push_frame(f2.data(), W, H, true);
        Gfx::Picture p;
        p.w = W;
        p.h = H;
        p.filter = Filter::Smooth;
        p.t = 0.5f;
        gfx->begin(black);
        gfx->draw(p);
        bool ok = gfx->read(&got) && gfx->can_interpolate();
        double took = now_ms() - t0;

        std::vector<uint32_t> mixed(f0.size());
        for (size_t i = 0; i < f0.size(); i++) {
            uint32_t a = f0[i], b = f2[i];
            mixed[i] = rgb((int)(((a >> 16) & 255) + ((b >> 16) & 255) + 1) / 2,
                           (int)(((a >> 8) & 255) + ((b >> 8) & 255) + 1) / 2, (int)((a & 255) + (b & 255) + 1) / 2);
        }
        out.line("between %-36s %s  made %.1f dB, a plain mix %.1f dB, the frame repeated %.1f dB  (%.1f ms)",
                 m.label, ok ? "ok" : "FAILED", psnr(got, f1), psnr(mixed, f1), psnr(f0, f1), took);
        if (ok) {
            out.png((std::wstring(m.name) + L".png").c_str(), got, W, H);
            out.png((std::wstring(m.name) + L"-error.png").c_str(), difference(got, f1), W, H);
        }
        if (m.vx == 4)
            out.png(L"between-scroll8-truth.png", f1, W, H);
    }
    /* A 20 fps game: two pictures in between, a third and two thirds of the way. */
    {
        std::vector<uint32_t> truth;
        for (int time = 18; time <= 27; time += 3) {
            scene(&f0, time, 2, 0);
            gfx->push_frame(f0.data(), W, H, time != 18);
        }
        scene(&f0, 30, 2, 0);
        scene(&f2, 33, 2, 0);
        gfx->push_frame(f0.data(), W, H, true);
        gfx->push_frame(f2.data(), W, H, true);
        for (int i = 1; i <= 2; i++) {
            scene(&truth, 30 + i, 2, 0);
            Gfx::Picture p;
            p.w = W;
            p.h = H;
            p.filter = Filter::Smooth;
            p.t = i / 3.0f;
            gfx->begin(black);
            gfx->draw(p);
            if (gfx->read(&got))
                out.line("between 20 fps, picture %d of 2: made %.1f dB, the nearer frame %.1f dB", i,
                         psnr(got, truth), psnr(i == 1 ? f0 : f2, truth));
        }
    }
    /* A cut to another scene: nothing is made in between. */
    {
        scene(&f0, 0, 0, 0);
        std::vector<uint32_t> other((size_t)W * H);
        for (size_t i = 0; i < other.size(); i++)
            other[i] = rgb((int)(hash2((int)(i % W) / 16, (int)(i / W) / 16, 5) & 255), 30, 120);
        FrameLook a = frame_look(f0.data(), W, H), b = frame_look(other.data(), W, H);
        scene(&f1, 2, 2, 0);
        FrameLook c = frame_look(f1.data(), W, H);
        out.line("cut     another scene: %s (%d); the same scene moved on: %s (%d); the same frame: %s (%d)",
                 frames_follow(a, b) ? "follows (WRONG)" : "a cut", frames_apart(a, b),
                 frames_follow(a, c) ? "follows" : "a cut (WRONG)", frames_apart(a, c),
                 frames_follow(a, a) ? "follows" : "a cut (WRONG)", frames_apart(a, a));
        gfx->push_frame(f0.data(), W, H, false);
        gfx->push_frame(other.data(), W, H, frames_follow(a, b));
        out.line("cut     pictures in between after a cut: %s", gfx->can_interpolate() ? "made (WRONG)" : "none");
    }
    /* Speed of the whole of it at a real size. */
    if (gfx->offscreen(1920, 1088)) {
        scene(&f0, 50, 3, 1);
        scene(&f2, 52, 3, 1);
        gfx->push_frame(f0.data(), W, H, false);
        const int rounds = 30;
        double t0 = now_ms();
        for (int i = 0; i < rounds; i++) {
            gfx->push_frame((i & 1) ? f0.data() : f2.data(), W, H, true);
            for (int half = 0; half < 2; half++) {
                Gfx::Picture p;
                p.w = 1920;
                p.h = 1088;
                p.filter = Filter::Upscaled;
                p.t = half == 0 ? 0.5f : 1.0f;
                gfx->begin(black);
                gfx->draw(p);
            }
        }
        gfx->read(&got);
        out.line("speed   a frame with its motion, a picture in between and both enlarged to 1920 x 1088: %.2f ms",
                 (now_ms() - t0) / rounds);
    }
    /* ---- a window (never shown): the controls over the picture, a new size,
            and the window handed back to Direct2D and taken again ---- */
    {
        HWND hwnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 960, 544, nullptr, nullptr,
                                    GetModuleHandleW(nullptr), nullptr);
        ID2D1Factory* d2d = nullptr;
        auto make = system_fn<HRESULT(WINAPI*)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**)>(
            L"d2d1.dll", "D2D1CreateFactory");
        if (make != nullptr)
            make(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, (void**)&d2d);
        scene(&f0, 0, 0, 0);
        for (int round = 0; round < 2 && hwnd != nullptr && d2d != nullptr; round++) {
            int cw = 960, ch = 544;
            bool ok = gfx != nullptr && gfx->attach(hwnd, cw, ch);
            out.line("window  %s: attached %s", round == 0 ? "first" : "taken again after Direct2D", ok ? "ok" : "FAILED");
            for (int size = 0; size < 2 && ok; size++) {
                if (size == 1) {
                    cw = 1280;
                    ch = 720;
                    ok = gfx->resize(cw, ch);
                }
                gfx->push_frame(f0.data(), W, H, false);
                gfx->begin(black);
                Gfx::Picture p;
                p.w = (float)cw;
                p.h = (float)ch;
                p.filter = Filter::Upscaled;
                gfx->draw(p);
                ID2D1RenderTarget* ui = ok ? gfx->ui(d2d) : nullptr;
                ID2D1SolidColorBrush* brush = nullptr;
                bool drawn = false;
                if (ui != nullptr && SUCCEEDED(ui->CreateSolidColorBrush(D2D1::ColorF(1, 0, 0, 0.5f), &brush))) {
                    ui->BeginDraw();
                    D2D1_ROUNDED_RECT rr = { D2D1::RectF(40, 40, 240, 140), 12, 12 };
                    ui->FillRoundedRectangle(&rr, brush);
                    drawn = SUCCEEDED(ui->EndDraw(nullptr, nullptr));
                    brush->Release();
                }
                bool read_ok = gfx->read(&got) && got.size() == (size_t)cw * ch;
                bool shown = gfx->present();
                out.line("window  %d x %d: controls %s, read %s, shown %s; under the red %06x, beside it %06x", cw, ch,
                         drawn ? "ok" : "FAILED", read_ok ? "ok" : "FAILED", shown ? "ok" : "FAILED",
                         read_ok ? got[(size_t)100 * cw + 100] & 0xFFFFFF : 0u,
                         read_ok ? got[(size_t)100 * cw + 300] & 0xFFFFFF : 0u);
                if (read_ok && round == 0 && size == 0)
                    out.png(L"window-controls.png", crop(got, cw, 0, 0, 480, 272), 480, 272);
                gfx->drop_ui();
            }
            /* Direct2D alone on the same window, as without a Pro picture. */
            gfx.reset();
            ID2D1HwndRenderTarget* plain = nullptr;
            D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.0f, 96.0f);
            D2D1_HWND_RENDER_TARGET_PROPERTIES hprops = D2D1::HwndRenderTargetProperties(
                hwnd, D2D1::SizeU(960, 544), D2D1_PRESENT_OPTIONS_IMMEDIATELY);
            bool back = SUCCEEDED(d2d->CreateHwndRenderTarget(&props, &hprops, &plain));
            if (back) {
                plain->BeginDraw();
                plain->Clear(D2D1::ColorF(0, 0, 0, 1));
                back = SUCCEEDED(plain->EndDraw(nullptr, nullptr));
                plain->Release();
            }
            out.line("window  handed back to Direct2D: %s", back ? "ok" : "FAILED");
            gfx = Gfx::create(software, &why);
        }
        if (d2d != nullptr)
            d2d->Release();
        if (hwnd != nullptr)
            DestroyWindow(hwnd);
    }
    out.line("done");
    fclose(out.report);
    return 0;
}

}  // namespace ppj
