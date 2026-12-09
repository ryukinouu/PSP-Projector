/*
 * Frame generation: which picture is shown when.
 *
 * The PSP sends a picture when the game has made one: 30 a second, or 20, or
 * fewer. Between two of them the PC can make the pictures that were never
 * drawn (gfx.cpp), so the window shows 60 a second. That needs both frames,
 * so a frame is held back until the pictures before it are shown: a 30 fps
 * game is seen about one sixtieth of a second later than without.
 *
 * The pictures are handed out one for each refresh of the screen ("tick"),
 * not at times worked out from when a frame arrived: frames arrive a few
 * milliseconds early or late, and a picture that is shown for two refreshes
 * or for none is exactly the stutter this is meant to remove.
 *
 * Nothing here touches Windows or the graphics card.
 */
#pragma once

#include <cstdint>

namespace ppj {

/* One refresh of the PSP's screen, in microseconds (59.94 a second). */
const int64_t kPspVblankUs = 16683;

class FramePacer {
public:
    /* The most pictures shown for one frame: a 15 fps game still gets 60. */
    static const int kMostSteps = 4;

    void reset();

    /*
     * A frame arrived; the PSP copied it at `psp_us` (its own clock, 32
     * bits, wraps). `between` says pictures can be made between the frame
     * before and this one. From now on t() counts from the frame before (0)
     * to this one (1).
     */
    void on_frame(uint32_t psp_us, bool between);

    /*
     * The screen takes its next picture. True if there is another one to
     * show: t() is it. False: what is shown stays.
     */
    bool tick();

    /* What is to be on the screen: 1 is the newest frame, 0 the frame
       before, anything else a picture made that far between the two. */
    float t() const { return t_; }

    /* Pictures for the newest frame (1: only itself). */
    int steps() const { return steps_; }
    /* True while pictures wait to be shown. */
    bool waiting() const { return pos_ < count_; }

    /* Counted since reset(), for the statistics. */
    uint64_t made() const { return made_; }         /* pictures in between that were shown */
    uint64_t skipped() const { return skipped_; }   /* pictures a newer frame overtook     */

private:
    float list_[kMostSteps + 1];
    int count_ = 0, pos_ = 0;
    float t_ = 1.0f;
    bool have_ = false;
    uint32_t psp_ = 0;
    int steps_ = 1;
    uint64_t made_ = 0, skipped_ = 0;
};

/* What a frame looks like, in a few numbers: enough to tell a cut from motion. */
struct FrameLook {
    uint32_t shades[3][16];     /* how many pixels have each brightness of
                                   red, green and blue                      */
    uint32_t pixels;
};

FrameLook frame_look(const uint32_t* bgra, int width, int height);

/*
 * How unlike two frames' colours are: by how many hundredths of a shade (of
 * 16) the pixels would have to change on average to turn the one's counts
 * into the other's. Motion within a scene leaves it small.
 */
int frames_apart(const FrameLook& a, const FrameLook& b);

/* Above this, frames_apart means a cut. */
const int kCutApart = 125;

/*
 * True if b may be the same scene a moment after a: then pictures between
 * the two make sense. False for a cut to something else, and for frames of
 * different sizes.
 */
bool frames_follow(const FrameLook& a, const FrameLook& b);

}  // namespace ppj
