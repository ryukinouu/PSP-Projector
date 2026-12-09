#include "pacing.h"

#include <cstdlib>
#include <cstring>

namespace ppj {

void FramePacer::reset()
{
    count_ = pos_ = 0;
    t_ = 1.0f;
    have_ = false;
    steps_ = 1;
    made_ = skipped_ = 0;
}

void FramePacer::on_frame(uint32_t psp_us, bool between)
{
    int steps = 1;

    if (have_ && between) {
        /* How many refreshes of the PSP's screen lie between the two frames. */
        uint32_t apart = psp_us - psp_;
        int64_t n = ((int64_t)apart + kPspVblankUs / 2) / kPspVblankUs;
        if (n >= 2 && n <= kMostSteps)
            steps = (int)n;
        /* 1: a 60 fps stream, nothing to add. More than kMostSteps: the game
           stood still or frames were lost; a picture between frames so far
           apart would only be a guess. */
    }
    /*
     * The frame before, if it was not shown itself yet, is shown first: it
     * arrived only just before this one (frames come a little early and a
     * little late), and leaving it out would be a jump. Pictures between it
     * and the frame before it can no longer be made; they are left out.
     */
    bool lead = have_ && pos_ < count_;
    if (lead)
        skipped_ += (uint64_t)(count_ - pos_ - 1);
    count_ = pos_ = 0;
    if (lead)
        list_[count_++] = 0.0f;
    for (int i = 1; i <= steps; i++)
        list_[count_++] = (float)i / (float)steps;
    /* What is on the screen is, or is nearest to, the frame before. */
    t_ = have_ ? 0.0f : 1.0f;
    have_ = true;
    psp_ = psp_us;
    steps_ = steps;
}

bool FramePacer::tick()
{
    if (pos_ >= count_)
        return false;
    t_ = list_[pos_++];
    if (t_ > 0.0f && t_ < 1.0f)
        made_++;
    return true;
}

FrameLook frame_look(const uint32_t* bgra, int width, int height)
{
    FrameLook look;

    std::memset(&look, 0, sizeof(look));
    if (width <= 0 || height <= 0)
        return look;
    /* Every pixel: a grid of samples would beat against the tiles games are
       drawn from, and call a scroll of half a tile a cut. */
    const size_t n = (size_t)width * (size_t)height;
    for (size_t i = 0; i < n; i++) {
        uint32_t p = bgra[i];
        look.shades[0][(p >> 20) & 15]++;
        look.shades[1][(p >> 12) & 15]++;
        look.shades[2][(p >> 4) & 15]++;
    }
    look.pixels = (uint32_t)n;
    return look;
}

int frames_apart(const FrameLook& a, const FrameLook& b)
{
    if (a.pixels == 0 || a.pixels != b.pixels)
        return 1600;
    /*
     * Motion moves things about but keeps the picture's colours: the counts
     * stay much the same. A cut changes them. What is added up is how far,
     * in shades, pixels would have to be moved from one count to the other
     * (a slow fade moves them a little, a cut a lot).
     */
    int64_t moved = 0;
    for (int c = 0; c < 3; c++) {
        int64_t carry = 0;
        for (int i = 0; i < 16; i++) {
            carry += (int64_t)a.shades[c][i] - (int64_t)b.shades[c][i];
            moved += carry < 0 ? -carry : carry;
        }
    }
    return (int)(moved * 100 / (3 * (int64_t)a.pixels));
}

bool frames_follow(const FrameLook& a, const FrameLook& b)
{
    return frames_apart(a, b) < kCutApart;
}

}  // namespace ppj
