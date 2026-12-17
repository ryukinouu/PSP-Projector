/*
 * Screen capture.
 *
 * The capture thread copies the displayed frame buffer into a "slot", already
 * cut into ready-to-send USB packets ("strips"). The sender thread then sends
 * the strips and returns the slot. With two slots a new frame can be grabbed
 * while the previous one is still on the wire.
 *
 * Nothing here hooks the display driver: which buffer is on the screen is
 * asked of the display driver's own getter, and a frame is copied only when
 * the game has put up a new picture (see pace.h).
 */
#ifndef PSPPROJECTOR_VIDEO_H
#define PSPPROJECTOR_VIDEO_H

/*
 * Allocate buffers and enable capture. `native32` keeps 32-bit frames
 * unconverted when memory allows. `allow_user` permits taking the buffer
 * out of the game's own memory when the spare and kernel memory are full.
 * `cached_read` reads the frame buffer through the CPU cache (see video.c).
 * `capped` makes the capture thread rest after each grab: for when it runs
 * ahead of the game's threads (see pace.h).
 * Returns the PPJ_VIDEO_* state.
 * Sender thread only, capture thread must be parked.
 */
int video_start(int native32, unsigned int fps_div, int allow_user, int cached_read,
                int capped);

/* Disable capture. The buffers stay allocated. Sender thread only. */
void video_disable(void);

/* Free the buffers. Capture must be disabled and the capture thread parked. */
void video_release(void);

int video_state(void);          /* PPJ_VIDEO_*                             */
int video_partition(void);      /* partition of the buffers, 0 if none      */
unsigned int video_capture_us(void);    /* duration of the last grab        */
unsigned int video_torn(void);          /* grabs discarded as inconsistent  */
unsigned int video_flips(void);         /* pictures the game has put up     */
unsigned int video_same(void);          /* vblanks with nothing new to copy */

/*
 * Sender thread: look which buffer is on the screen, often (every few
 * milliseconds while a stream runs). The capture thread, which the game can
 * keep off the processor, would miss pictures the game puts up meanwhile.
 */
void video_watch(void);

/*
 * Capture thread: call once after each vblank. Returns 1 if a new frame is
 * ready to be sent, 0 if there was nothing to do, -1 if a grab was thrown
 * away because the picture changed while it was copied (worth one more try
 * at once: the new picture has only just been put up).
 */
int video_capture_tick(void);

/* Sender thread: oldest frame waiting to be sent, or -1. Marks it in use. */
int video_take_ready(void);

/* Sender thread: number of strips in a taken frame. */
int video_strip_count(int slot);

/* Sender thread: packet `i` of a taken frame (64-byte aligned). */
void *video_strip(int slot, int i);

/* Sender thread: give a taken frame back. */
void video_done(int slot);

#endif
