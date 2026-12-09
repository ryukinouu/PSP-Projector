/*
 * The picture drawn with Direct3D 11: the filters that enlarge it
 * ("Upscaled", "Pixel art") and the pictures made in between two frames
 * (frame generation). All of it happens on the PC's graphics card, on the
 * picture the PSP already sent.
 *
 * The app's plain picture is still drawn with Direct2D (app.cpp); this takes
 * over the window only while one of the features above is on. The bar and the
 * texts are drawn over it with Direct2D as before, through ui().
 */
#pragma once

#include <windows.h>
#include <d2d1.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ppj {

enum class Filter {
    Sharp = 0,      /* whole pixels, the last fraction smoothed (the default) */
    Smooth,         /* bilinear                                               */
    Upscaled,       /* AMD FSR 1: edges followed, then sharpened              */
    PixelArt,       /* blocks with their diagonals cut straight               */
};

class Gfx {
public:
    struct Impl;

    /*
     * Null if this PC cannot do it (no Direct3D 11 graphics, or the shader
     * compiler of Windows is missing); `why` then says which, for the log.
     * `software` uses Windows' own software renderer: for tests, far too slow
     * for a live picture.
     */
    static std::unique_ptr<Gfx> create(bool software, std::string* why);
    ~Gfx();

    /* ---- where the picture goes ---- */

    bool attach(HWND hwnd, int w, int h);       /* a window                    */
    bool offscreen(int w, int h);               /* a texture (tests)           */
    /* A new size. Release what was made on ui() first, and call drop_ui(). */
    bool resize(int w, int h);
    int width() const;
    int height() const;

    /* A Direct2D target over what was just drawn, for the bar and the texts.
       Null if it cannot be made. Owned by this object. */
    ID2D1RenderTarget* ui(ID2D1Factory* d2d);
    void drop_ui();
    /* Show it. False if the graphics device was lost: make a new Gfx. */
    bool present();
    /* The target's pixels, top row first (offscreen targets). */
    bool read(std::vector<uint32_t>* bgra);

    /* ---- the frames ---- */

    /* Frame generation is wanted: the motion between each two frames is
       worked out as they come. */
    void set_motion(bool on);
    /*
     * The newest frame (32-bit BGRA, top row first). `follows` is false when
     * it has nothing to do with the frame before (the first one, a cut to
     * another scene): then nothing is made in between.
     */
    void push_frame(const uint32_t* bgra, int w, int h, bool follows);
    bool has_frame() const;
    /* Pictures between the last two frames can be drawn. */
    bool can_interpolate() const;

    /* ---- drawing ---- */

    struct Picture {
        float x = 0, y = 0, w = 0, h = 0;   /* where, in the target's pixels  */
        Filter filter = Filter::Sharp;
        float opacity = 1;                  /* over `behind`                  */
        float behind[3] = { 0, 0, 0 };
        float t = 1;                        /* 1: the newest frame; below 1:
                                               that far from the frame before
                                               towards it                     */
    };
    void begin(const float clear[3]);
    void draw(const Picture& p);

    /* Tuning of the in-between pictures (tests). */
    struct Tuning {
        float near_weight = 0.020f;         /* cost of leaving the prediction */
        float size_weight = 0.004f;         /* cost of motion as such         */
        float same = 0.006f;                /* below: the pixel did not change */
        int still_frames = 3;               /* unchanged this long: it does not move */
        float agree = 0.08f, disagree = 0.25f;
        bool smooth = true;                 /* the vector median              */
    };
    void set_tuning(const Tuning& t);

private:
    Gfx();
    std::unique_ptr<Impl> d;
};

}  // namespace ppj
