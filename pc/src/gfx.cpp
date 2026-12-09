#include "gfx.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "log.h"
#include "resource.h"
#include "shaders.h"
#include "sysdll.h"

namespace ppj {

namespace {

template <typename T>
void drop(T*& p)
{
    if (p != nullptr) {
        p->Release();
        p = nullptr;
    }
}

typedef HRESULT(WINAPI* CreateDeviceFn)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*,
                                        UINT, UINT, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
typedef HRESULT(WINAPI* CompileFn)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR,
                                   UINT, UINT, ID3DBlob**, ID3DBlob**);

/* AMD's two headers are inside the program (res/app.rc). */
struct Includes : ID3DInclude {
    HRESULT STDMETHODCALLTYPE Open(D3D_INCLUDE_TYPE, LPCSTR name, LPCVOID, LPCVOID* data, UINT* bytes) override
    {
        int id = 0;
        if (std::strcmp(name, "ffx_a.h") == 0)
            id = IDR_FFX_A;
        else if (std::strcmp(name, "ffx_fsr1.h") == 0)
            id = IDR_FFX_FSR1;
        HRSRC r = id != 0 ? FindResourceW(nullptr, MAKEINTRESOURCEW(id), (LPCWSTR)RT_RCDATA) : nullptr;
        HGLOBAL h = r != nullptr ? LoadResource(nullptr, r) : nullptr;
        if (h == nullptr)
            return E_FAIL;
        *data = LockResource(h);
        *bytes = SizeofResource(nullptr, r);
        return *data != nullptr ? S_OK : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE Close(LPCVOID) override { return S_OK; }
};

/* A texture with the views it is used through. */
struct Tex {
    ID3D11Texture2D* tex = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    int w = 0, h = 0;

    void release()
    {
        drop(rtv);
        drop(srv);
        drop(tex);
        w = h = 0;
    }
};

const int kMaxLevels = 4;       /* of the motion search                     */
const int kGrid = 4;            /* one motion vector every 4 pixels         */

uint32_t float_bits(float f)
{
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

}  // namespace

struct Gfx::Impl {
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    CompileFn compile = nullptr;
    bool lost = false;

    /* The target. */
    IDXGISwapChain* swap = nullptr;
    Tex target;                         /* offscreen: its own texture; a window: the back buffer's view */
    ID2D1RenderTarget* ui = nullptr;
    int tw = 0, th = 0;

    /* Fixed state. */
    ID3D11VertexShader* vs = nullptr;
    ID3D11SamplerState *lin = nullptr, *pnt = nullptr;
    ID3D11RasterizerState* raster = nullptr;
    ID3D11Buffer* cb = nullptr;
    ID3D11PixelShader *ps_scale = nullptr, *ps_easu = nullptr, *ps_rcas = nullptr, *ps_pixel = nullptr;
    ID3D11PixelShader *ps_luma = nullptr, *ps_motion_wide = nullptr, *ps_motion = nullptr;
    ID3D11PixelShader *ps_smooth = nullptr, *ps_between = nullptr, *ps_still = nullptr;
    bool tried_fsr = false, tried_pixel = false, tried_motion = false;

    /* Frames: [newest] and the one before. */
    Tex frame[2], luma[2];
    int newest = 0, frames = 0;
    int fw = 0, fh = 0;
    bool follows = false;
    bool motion_on = false, motion_ready = false;
    Tex field[kMaxLevels], field_smooth;
    Tex still[2];                       /* for how long each pixel has not changed: [still_now] */
    int still_now = 0;
    int levels = 0;
    Tex between;                        /* a picture made in between            */
    Tex big;                            /* the enlarged picture before its last pass */
    Tuning tune;

    ~Impl()
    {
        if (ctx != nullptr)
            ctx->ClearState();
        drop(ui);
        target.release();
        drop(swap);
        for (Tex& t : frame) t.release();
        for (Tex& t : luma) t.release();
        for (Tex& t : field) t.release();
        for (Tex& t : still) t.release();
        drop(ps_still);
        field_smooth.release();
        between.release();
        big.release();
        drop(ps_scale); drop(ps_easu); drop(ps_rcas); drop(ps_pixel);
        drop(ps_luma); drop(ps_motion_wide); drop(ps_motion); drop(ps_smooth); drop(ps_between);
        drop(vs); drop(lin); drop(pnt); drop(raster); drop(cb);
        drop(ctx);
        drop(dev);
    }

    ID3DBlob* build(const char* name, const char* body, const char* entry, const char* target_model,
                    const D3D_SHADER_MACRO* macros)
    {
        std::string src = std::string(hlsl::kCommon) + body;
        Includes inc;
        ID3DBlob *code = nullptr, *errors = nullptr;
        HRESULT hr = compile(src.data(), src.size(), name, macros, &inc, entry, target_model,
                             D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
        if (FAILED(hr)) {
            log("gfx: shader %s did not compile (%08lx): %.600s", name, (unsigned long)hr,
                errors != nullptr ? (const char*)errors->GetBufferPointer() : "");
            drop(code);
        }
        drop(errors);
        return code;
    }

    ID3D11PixelShader* pixel_shader(const char* name, const char* body, const D3D_SHADER_MACRO* macros = nullptr)
    {
        ID3D11PixelShader* ps = nullptr;
        ID3DBlob* code = build(name, body, "ps_main", "ps_5_0", macros);
        if (code != nullptr) {
            if (FAILED(dev->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &ps)))
                ps = nullptr;
            code->Release();
        }
        return ps;
    }

    bool make_tex(Tex* t, int w, int h, DXGI_FORMAT fmt, bool render, int mips = 1)
    {
        if (t->tex != nullptr && t->w == w && t->h == h)
            return true;
        t->release();
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = (UINT)w;
        d.Height = (UINT)h;
        d.MipLevels = (UINT)mips;
        d.ArraySize = 1;
        d.Format = fmt;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (render ? D3D11_BIND_RENDER_TARGET : 0);
        d.MiscFlags = mips != 1 ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
        if (FAILED(dev->CreateTexture2D(&d, nullptr, &t->tex)) ||
            FAILED(dev->CreateShaderResourceView(t->tex, nullptr, &t->srv)) ||
            (render && FAILED(dev->CreateRenderTargetView(t->tex, nullptr, &t->rtv)))) {
            t->release();
            return false;
        }
        t->w = w;
        t->h = h;
        return true;
    }

    /* One pass: `ps` over the viewport of `rtv`, reading `srvs`, with `consts`. */
    void pass(ID3D11RenderTargetView* rtv, float x, float y, float w, float h, ID3D11PixelShader* ps,
              ID3D11ShaderResourceView* const* srvs, int nsrv, const void* consts, size_t bytes)
    {
        ID3D11ShaderResourceView* none[4] = { nullptr, nullptr, nullptr, nullptr };
        D3D11_VIEWPORT vp = { x, y, w, h, 0, 1 };
        D3D11_MAPPED_SUBRESOURCE m;

        ctx->PSSetShaderResources(0, 4, none);      /* nothing is read while it is written */
        if (consts != nullptr && SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            std::memcpy(m.pData, consts, bytes);
            ctx->Unmap(cb, 0);
        }
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(nullptr, 0);
        ctx->RSSetState(raster);
        ctx->RSSetViewports(1, &vp);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &cb);
        ID3D11SamplerState* samplers[2] = { lin, pnt };
        ctx->PSSetSamplers(0, 2, samplers);
        ctx->PSSetShaderResources(0, (UINT)nsrv, srvs);
        ctx->Draw(3, 0);
        ctx->PSSetShaderResources(0, 4, none);
        ID3D11RenderTargetView* no_target = nullptr;
        ctx->OMSetRenderTargets(1, &no_target, nullptr);
    }

    bool window_target()
    {
        ID3D11Texture2D* back = nullptr;
        target.release();
        if (FAILED(swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back)))
            return false;
        HRESULT hr = dev->CreateRenderTargetView(back, nullptr, &target.rtv);
        back->Release();
        return SUCCEEDED(hr);
    }

    void work_out_motion();
    ID3D11ShaderResourceView* picture_between(float t);
};

Gfx::Gfx() : d(new Impl) {}
Gfx::~Gfx() {}

std::unique_ptr<Gfx> Gfx::create(bool software, std::string* why)
{
    std::unique_ptr<Gfx> g(new Gfx);
    Impl& d = *g->d;

    CreateDeviceFn create_device = system_fn<CreateDeviceFn>(L"d3d11.dll", "D3D11CreateDevice");
    d.compile = system_fn<CompileFn>(L"d3dcompiler_47.dll", "D3DCompile");
    if (create_device == nullptr || d.compile == nullptr) {
        *why = create_device == nullptr ? "Direct3D 11 is not on this PC" : "d3dcompiler_47.dll is not on this PC";
        return nullptr;
    }
    const D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0;
    D3D_FEATURE_LEVEL got;
    HRESULT hr = create_device(nullptr, software ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                               D3D11_CREATE_DEVICE_BGRA_SUPPORT, &want, 1, D3D11_SDK_VERSION, &d.dev, &got, &d.ctx);
    if (FAILED(hr)) {
        char text[96];
        std::snprintf(text, sizeof(text), "no Direct3D 11 graphics device (%08lx)", (unsigned long)hr);
        *why = text;
        return nullptr;
    }

    ID3DBlob* code = d.build("vs", "", "vs_main", "vs_5_0", nullptr);
    if (code != nullptr) {
        d.dev->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &d.vs);
        code->Release();
    }
    d.ps_scale = d.pixel_shader("scale", hlsl::kScale);

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    d.dev->CreateSamplerState(&sd, &d.lin);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    d.dev->CreateSamplerState(&sd, &d.pnt);

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    d.dev->CreateRasterizerState(&rd, &d.raster);

    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = 128;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    d.dev->CreateBuffer(&bd, nullptr, &d.cb);

    if (d.vs == nullptr || d.ps_scale == nullptr || d.lin == nullptr || d.pnt == nullptr ||
        d.raster == nullptr || d.cb == nullptr) {
        *why = "the picture's shaders could not be made";
        return nullptr;
    }
    return g;
}

/* ---- the target ---------------------------------------------------------------- */

bool Gfx::attach(HWND hwnd, int w, int h)
{
    IDXGIDevice* xdev = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory* factory = nullptr;
    bool ok = false;

    drop_ui();
    d->target.release();
    drop(d->swap);
    if (SUCCEEDED(d->dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&xdev)) &&
        SUCCEEDED(xdev->GetAdapter(&adapter)) &&
        SUCCEEDED(adapter->GetParent(__uuidof(IDXGIFactory), (void**)&factory))) {
        /*
         * A plain copying swap chain, like the one Direct2D uses for a
         * window: the picture lands where every way of sharing a window
         * (Discord, OBS) finds it, and the window can go back to Direct2D.
         */
        DXGI_SWAP_CHAIN_DESC sc = {};
        sc.BufferDesc.Width = (UINT)std::max(1, w);
        sc.BufferDesc.Height = (UINT)std::max(1, h);
        sc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sc.SampleDesc.Count = 1;
        sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sc.BufferCount = 1;
        sc.OutputWindow = hwnd;
        sc.Windowed = TRUE;
        sc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        if (SUCCEEDED(factory->CreateSwapChain(d->dev, &sc, &d->swap))) {
            factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
            ok = d->window_target();
        }
    }
    drop(factory);
    drop(adapter);
    drop(xdev);
    if (ok) {
        d->tw = std::max(1, w);
        d->th = std::max(1, h);
    } else {
        drop(d->swap);
    }
    return ok;
}

bool Gfx::offscreen(int w, int h)
{
    drop_ui();
    drop(d->swap);
    d->target.release();
    if (!d->make_tex(&d->target, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, true))
        return false;
    d->tw = w;
    d->th = h;
    return true;
}

bool Gfx::resize(int w, int h)
{
    w = std::max(1, w);
    h = std::max(1, h);
    if (d->swap == nullptr)
        return offscreen(w, h);
    drop_ui();
    d->target.release();
    d->ctx->ClearState();
    if (FAILED(d->swap->ResizeBuffers(0, (UINT)w, (UINT)h, DXGI_FORMAT_UNKNOWN, 0)) || !d->window_target()) {
        d->lost = true;
        return false;
    }
    d->tw = w;
    d->th = h;
    return true;
}

int Gfx::width() const { return d->tw; }
int Gfx::height() const { return d->th; }

ID2D1RenderTarget* Gfx::ui(ID2D1Factory* d2d)
{
    if (d->ui != nullptr || d->swap == nullptr || d2d == nullptr)
        return d->ui;
    IDXGISurface* surface = nullptr;
    if (FAILED(d->swap->GetBuffer(0, __uuidof(IDXGISurface), (void**)&surface)))
        return nullptr;
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.0f, 96.0f);
    if (FAILED(d2d->CreateDxgiSurfaceRenderTarget(surface, &props, &d->ui)))
        d->ui = nullptr;
    surface->Release();
    return d->ui;
}

void Gfx::drop_ui()
{
    drop(d->ui);
}

bool Gfx::present()
{
    if (d->swap == nullptr)
        return !d->lost;
    HRESULT hr = d->swap->Present(0, 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || FAILED(hr))
        d->lost = true;
    return !d->lost;
}

bool Gfx::read(std::vector<uint32_t>* bgra)
{
    ID3D11Texture2D* from = d->target.tex;
    if (from != nullptr)
        from->AddRef();
    else if (d->swap == nullptr || FAILED(d->swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&from)))
        return false;
    D3D11_TEXTURE2D_DESC desc;
    from->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    ID3D11Texture2D* copy = nullptr;
    if (FAILED(d->dev->CreateTexture2D(&desc, nullptr, &copy))) {
        from->Release();
        return false;
    }
    d->ctx->CopyResource(copy, from);
    from->Release();
    D3D11_MAPPED_SUBRESOURCE m;
    bool ok = SUCCEEDED(d->ctx->Map(copy, 0, D3D11_MAP_READ, 0, &m));
    if (ok) {
        bgra->resize((size_t)desc.Width * desc.Height);
        for (UINT y = 0; y < desc.Height; y++)
            std::memcpy(bgra->data() + (size_t)y * desc.Width, (const uint8_t*)m.pData + (size_t)y * m.RowPitch,
                        (size_t)desc.Width * 4);
        d->ctx->Unmap(copy, 0);
    }
    copy->Release();
    return ok;
}

/* ---- frames -------------------------------------------------------------------- */

void Gfx::set_motion(bool on)
{
    d->motion_on = on;
    if (!on)
        d->motion_ready = false;
}

void Gfx::set_tuning(const Tuning& t)
{
    d->tune = t;
}

bool Gfx::has_frame() const
{
    return d->frames > 0;
}

bool Gfx::can_interpolate() const
{
    return d->motion_ready;
}

void Gfx::push_frame(const uint32_t* bgra, int w, int h, bool follows)
{
    if (w <= 0 || h <= 0)
        return;
    if (w != d->fw || h != d->fh) {
        /* Another size: nothing before it counts. */
        d->fw = w;
        d->fh = h;
        d->frames = 0;
        follows = false;
    }
    int slot = d->frames == 0 ? 0 : 1 - d->newest;
    if (!d->make_tex(&d->frame[slot], w, h, DXGI_FORMAT_B8G8R8A8_UNORM, false))
        return;
    d->ctx->UpdateSubresource(d->frame[slot].tex, 0, nullptr, bgra, (UINT)w * 4, 0);
    d->newest = slot;
    d->frames = std::min(2, d->frames + 1);
    d->follows = follows && d->frames == 2;
    d->motion_ready = false;
    if (d->motion_on)
        d->work_out_motion();
}

void Gfx::Impl::work_out_motion()
{
    if (!tried_motion) {
        tried_motion = true;
        const D3D_SHADER_MACRO wide[] = { { "RADIUS", "3" }, { nullptr, nullptr } };
        const D3D_SHADER_MACRO narrow[] = { { "RADIUS", "2" }, { nullptr, nullptr } };
        ps_luma = pixel_shader("luma", hlsl::kLuma);
        ps_motion_wide = pixel_shader("motion-wide", hlsl::kMotion, wide);
        ps_motion = pixel_shader("motion", hlsl::kMotion, narrow);
        ps_smooth = pixel_shader("motion-smooth", hlsl::kMotionSmooth);
        ps_between = pixel_shader("between", hlsl::kBetween);
        ps_still = pixel_shader("still", hlsl::kStill);
    }
    if (ps_luma == nullptr || ps_motion_wide == nullptr || ps_motion == nullptr || ps_smooth == nullptr ||
        ps_between == nullptr || ps_still == nullptr)
        return;

    /* How many times the picture can be halved and still be worth searching. */
    levels = 1;
    while (levels < kMaxLevels && (fw >> levels) >= 32 && (fh >> levels) >= 16)
        levels++;

    /* The newest frame's brightness, with its smaller copies. The frame
       before has its own from when it was the newest. */
    Tex& l = luma[newest];
    bool fresh = l.tex == nullptr || l.w != fw || l.h != fh;
    if (fresh) {
        l.release();
        D3D11_TEXTURE2D_DESC desc = {};
        desc.Width = (UINT)fw;
        desc.Height = (UINT)fh;
        desc.MipLevels = (UINT)levels;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        D3D11_RENDER_TARGET_VIEW_DESC rv = {};
        rv.Format = desc.Format;
        rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        if (FAILED(dev->CreateTexture2D(&desc, nullptr, &l.tex)) ||
            FAILED(dev->CreateShaderResourceView(l.tex, nullptr, &l.srv)) ||
            FAILED(dev->CreateRenderTargetView(l.tex, &rv, &l.rtv))) {
            l.release();
            return;
        }
        l.w = fw;
        l.h = fh;
    }
    pass(l.rtv, 0, 0, (float)fw, (float)fh, ps_luma, &frame[newest].srv, 1, nullptr, 0);
    ctx->GenerateMips(l.srv);

    /* For how long each pixel has stood still. A cut starts the count again. */
    for (Tex& s : still)
        if (!make_tex(&s, fw, fh, DXGI_FORMAT_R8_UNORM, true))
            return;
    Tex& before = luma[1 - newest];
    if (!follows || frames < 2 || before.tex == nullptr || before.w != fw || before.h != fh) {
        const float zero[4] = { 0, 0, 0, 0 };
        ctx->ClearRenderTargetView(still[still_now].rtv, zero);
        return;
    }
    {
        float c[4] = { tune.same, 0, 0, 0 };
        ID3D11ShaderResourceView* in[3] = { frame[1 - newest].srv, frame[newest].srv, still[still_now].srv };
        pass(still[1 - still_now].rtv, 0, 0, (float)fw, (float)fh, ps_still, in, 3, c, sizeof(c));
        still_now = 1 - still_now;
    }

    /* From the smallest copy to the full picture. */
    for (int level = levels - 1; level >= 0; level--) {
        int lw = std::max(1, fw >> level), lh = std::max(1, fh >> level);
        int gw = (lw + kGrid - 1) / kGrid, gh = (lh + kGrid - 1) / kGrid;
        if (!make_tex(&field[level], gw, gh, DXGI_FORMAT_R16G16B16A16_FLOAT, true))
            return;
        bool coarsest = level == levels - 1;
        float c[8] = { (float)lw, (float)lh, 1.0f / lw, 1.0f / lh,
                       (float)level, coarsest ? 0.0f : 1.0f, tune.near_weight, tune.size_weight };
        ID3D11ShaderResourceView* in[3] = { before.srv, l.srv, coarsest ? nullptr : field[level + 1].srv };
        pass(field[level].rtv, 0, 0, (float)gw, (float)gh, coarsest ? ps_motion_wide : ps_motion, in, 3, c, sizeof(c));
    }
    if (tune.smooth) {
        Tex& f = field[0];
        if (!make_tex(&field_smooth, f.w, f.h, DXGI_FORMAT_R16G16B16A16_FLOAT, true))
            return;
        float c[4] = { (float)f.w, (float)f.h, 1.0f / f.w, 1.0f / f.h };
        pass(field_smooth.rtv, 0, 0, (float)f.w, (float)f.h, ps_smooth, &f.srv, 1, c, sizeof(c));
    }
    motion_ready = true;
}

/* The picture a part t of the way from the frame before to the newest. */
ID3D11ShaderResourceView* Gfx::Impl::picture_between(float t)
{
    if (!motion_ready || !make_tex(&between, fw, fh, DXGI_FORMAT_B8G8R8A8_UNORM, true))
        return frame[newest].srv;
    float c[8] = { (float)fw, (float)fh, 1.0f / fw, 1.0f / fh,
                   t, ((float)tune.still_frames - 0.5f) / 255.0f, tune.agree, tune.disagree };
    ID3D11ShaderResourceView* in[4] = { frame[1 - newest].srv, frame[newest].srv,
                                        tune.smooth ? field_smooth.srv : field[0].srv, still[still_now].srv };
    pass(between.rtv, 0, 0, (float)fw, (float)fh, ps_between, in, 4, c, sizeof(c));
    return between.srv;
}

/* ---- drawing ------------------------------------------------------------------- */

void Gfx::begin(const float clear[3])
{
    if (d->target.rtv == nullptr)
        return;
    const float c[4] = { clear[0], clear[1], clear[2], 1 };
    d->ctx->ClearRenderTargetView(d->target.rtv, c);
}

void Gfx::draw(const Picture& p)
{
    Impl& d = *this->d;

    if (d.frames == 0 || d.target.rtv == nullptr || p.w < 1 || p.h < 1)
        return;
    ID3D11ShaderResourceView* src = d.frame[d.newest].srv;
    if (p.t < 0.999f && d.frames == 2) {
        if (p.t <= 0.001f)
            src = d.frame[1 - d.newest].srv;
        else if (d.motion_ready)
            src = d.picture_between(p.t);
        else if (p.t < 0.5f)
            src = d.frame[1 - d.newest].srv;
    }
    const float fw = (float)d.fw, fh = (float)d.fh;
    const float scale = p.w / fw;
    Filter filter = p.filter;

    if (filter == Filter::Upscaled && !d.tried_fsr) {
        d.tried_fsr = true;
        d.ps_easu = d.pixel_shader("fsr-easu", hlsl::kEasu);
        d.ps_rcas = d.pixel_shader("fsr-rcas", hlsl::kRcas);
    }
    if (filter == Filter::PixelArt && !d.tried_pixel) {
        d.tried_pixel = true;
        d.ps_pixel = d.pixel_shader("pixel-art", hlsl::kPixelArt);
    }
    /* Nothing to enlarge, or a filter that could not be made: the plain picture. */
    if ((filter == Filter::Upscaled && (d.ps_easu == nullptr || d.ps_rcas == nullptr || scale <= 1.01f)) ||
        (filter == Filter::PixelArt && (d.ps_pixel == nullptr || scale <= 1.01f)))
        filter = Filter::Smooth;

    struct {
        float src_size[4];
        float clear_opacity[4];
        float misc[4];
    } plain = { { fw, fh, 1 / fw, 1 / fh }, { p.behind[0], p.behind[1], p.behind[2], p.opacity }, { 1, 0, 0, 0 } };

    switch (filter) {
    case Filter::Sharp:
        plain.misc[0] = (float)std::max(1, std::min(8, (int)std::ceil(scale - 0.01f)));
        d.pass(d.target.rtv, p.x, p.y, p.w, p.h, d.ps_scale, &src, 1, &plain, sizeof(plain));
        break;
    case Filter::Smooth:
        d.pass(d.target.rtv, p.x, p.y, p.w, p.h, d.ps_scale, &src, 1, &plain, sizeof(plain));
        break;
    case Filter::Upscaled: {
        int ow = (int)p.w, oh = (int)p.h;
        if (!d.make_tex(&d.big, ow, oh, DXGI_FORMAT_B8G8R8A8_UNORM, true))
            break;
        /* EASU's constants (FsrEasuCon in ffx_fsr1.h): the whole frame to ow x oh. */
        uint32_t easu[16] = {
            float_bits(fw / ow), float_bits(fh / oh), float_bits(0.5f * fw / ow - 0.5f), float_bits(0.5f * fh / oh - 0.5f),
            float_bits(1 / fw), float_bits(1 / fh), float_bits(1 / fw), float_bits(-1 / fh),
            float_bits(-1 / fw), float_bits(2 / fh), float_bits(1 / fw), float_bits(2 / fh),
            float_bits(0), float_bits(4 / fh), 0, 0,
        };
        d.pass(d.big.rtv, 0, 0, (float)ow, (float)oh, d.ps_easu, &src, 1, easu, sizeof(easu));
        /* RCAS: 0 is the sharpest; AMD suggests 0.2. The picture was enlarged
           a lot, so a little more is left soft. */
        struct {
            uint32_t con[4];
            float clear_opacity[4];
            float origin[4];
        } rcas = { { float_bits(std::exp2(-0.25f)), 0, 0, 0 },
                   { p.behind[0], p.behind[1], p.behind[2], p.opacity }, { p.x, p.y, 0, 0 } };
        d.pass(d.target.rtv, p.x, p.y, (float)ow, (float)oh, d.ps_rcas, &d.big.srv, 1, &rcas, sizeof(rcas));
        break;
    }
    case Filter::PixelArt: {
        /* Whole blocks first (so every pixel has the same shape), then the
           last fraction smoothed, as "Sharp" does. */
        int k = std::max(1, std::min(8, (int)std::ceil(scale - 0.01f)));
        int bw = d.fw * k, bh = d.fh * k;
        if (!d.make_tex(&d.big, bw, bh, DXGI_FORMAT_B8G8R8A8_UNORM, true))
            break;
        struct {
            float src_size[4];
            float clear_opacity[4];
            float misc[4];
        } art = { { fw, fh, 1 / fw, 1 / fh }, { 0, 0, 0, 1 }, { (float)k, 0, 0, 0 } };
        d.pass(d.big.rtv, 0, 0, (float)bw, (float)bh, d.ps_pixel, &src, 1, &art, sizeof(art));
        plain.src_size[0] = (float)bw;
        plain.src_size[1] = (float)bh;
        plain.src_size[2] = 1.0f / bw;
        plain.src_size[3] = 1.0f / bh;
        d.pass(d.target.rtv, p.x, p.y, p.w, p.h, d.ps_scale, &d.big.srv, 1, &plain, sizeof(plain));
        break;
    }
    }
}

}  // namespace ppj
