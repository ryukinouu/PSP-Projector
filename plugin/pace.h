/*
 * When to copy the screen, so that the stream costs the game as little as it
 * can. No PSP dependencies: the same code runs in the host-side tests.
 *
 * A game shows a new picture by handing the display another buffer (a
 * "flip"). Watching which buffer is on the screen therefore tells
 *   - whether there is a new picture at all (a game that runs at 20 frames a
 *     second is not copied 30 times a second),
 *   - whether the game put up another picture while one was being copied
 *     (the copy may then hold parts of two pictures), and
 *   - how many pictures a second the game itself shows, which the PC needs to
 *     tell whether the stream is slowing it down.
 * A few games never flip: they draw into the buffer that is on the screen.
 * Those are copied by the clock alone, as is any game that has not flipped
 * for a moment (a loading screen, say).
 */
#ifndef PSPPROJECTOR_PACE_H
#define PSPPROJECTOR_PACE_H

#include <stdint.h>

/* After this many vblanks without a flip the game counts as not flipping. */
#define PACE_FRESH_VBLANKS  30
/* Flips seen before a game counts as flipping: the first sight of a buffer
   is one, and a dialog of the system coming or going makes another.        */
#define PACE_MIN_FLIPS      3
/*
 * While the capture thread runs ahead of the game's threads, the time a grab
 * took is followed by a rest of this many times as long, so that the stream
 * never takes more than a third of the processor from the game.
 */
#define PACE_REST_FACTOR    2
/* ... but no longer than this (a grab can be held up by other threads).   */
#define PACE_REST_MAX_US    100000

typedef struct {
    uint32_t shown;         /* address of the buffer last seen on screen    */
    uint32_t flips;         /* times another buffer was seen there          */
    uint32_t flip_vcount;   /* vblank counter at the last of those          */
} pace_t;

static inline void pace_reset(pace_t *p)
{
    p->shown = 0;
    p->flips = 0;
    p->flip_vcount = 0;
}

/*
 * Note which buffer is on the screen now. Returns the number of flips so
 * far. Called from two threads: the caller keeps them apart.
 */
static inline uint32_t pace_note(pace_t *p, uint32_t shown, uint32_t vcount)
{
    if (shown != p->shown || p->flips == 0) {
        p->shown = shown;
        p->flips++;
        p->flip_vcount = vcount;
    }
    return p->flips;
}

/*
 * Whether the picture on the screen is the one copied when the flip counter
 * stood at `grab_flips`: no flip since, by a game that does flip.
 */
static inline int pace_same(const pace_t *p, uint32_t grab_flips, uint32_t vcount)
{
    return p->flips == grab_flips &&
           p->flips >= PACE_MIN_FLIPS &&
           vcount - p->flip_vcount < PACE_FRESH_VBLANKS;
}

/* The earliest time for the next grab after one from `began` to `ended`. */
static inline uint32_t pace_rest_until(uint32_t began, uint32_t ended)
{
    uint32_t rest = PACE_REST_FACTOR * (ended - began);

    return ended + (rest > PACE_REST_MAX_US ? PACE_REST_MAX_US : rest);
}

/* Whether `now` is still before `until` (times wrap around). */
static inline int pace_resting(uint32_t now, uint32_t until)
{
    return (int32_t)(now - until) < 0;
}

#endif
