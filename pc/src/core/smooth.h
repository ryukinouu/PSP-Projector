/*
 * Automatic smoothness: how far ahead of the game the PSP's capture thread
 * may run.
 *
 * The capture thread starts below the game's threads, where it can only cost
 * the stream frames. Some games leave it nothing there although they would
 * not miss the time (they wait in a loop, for instance), so when the stream
 * is clearly starved the thread is moved ahead of them, one level at a time.
 * A game that needs all the processor is slowed by that. The plugin counts
 * the pictures the game puts up, so this can be seen: if the game shows
 * fewer pictures a second after the move than before, the move is undone and
 * not tried again while the PSP stays connected.
 */
#pragma once

#include <cstdint>

namespace ppj {

class AutoSmooth {
public:
    /* Levels: 0 the game first, 1 balanced, 2 the stream first. */
    static const int kTopLevel = 2;

    /* About a second of the stream: the difference of two statistics
       packets of the PSP. */
    struct Sample {
        double seconds = 0;         /* between the two packets              */
        uint32_t frames = 0;        /* frames the PSP sent in that time     */
        bool game_known = false;    /* the plugin counts the game's pictures
                                       (plugin 1.1)                         */
        uint32_t game_pictures = 0; /* pictures the game put up             */
        double asked_fps = 30;      /* frame rate asked of the stream       */
        bool usb_keeps_up = true;   /* sending a frame takes clearly less
                                       than a frame's time                  */
    };

    /* A new connection, or other options. */
    void reset();

    /* Returns true if the level changed: the stream is to be started again
       with it. */
    bool on_sample(const Sample& s);

    int level() const { return level_; }
    /* Running ahead of the game cost the game speed: not tried again. */
    bool held_back() const { return held_back_; }
    /* Pictures a second the game showed in the last sample; < 0 if unknown. */
    double game_fps() const { return game_fps_; }

private:
    int level_ = 0;
    bool held_back_ = false;
    double game_fps_ = -1;
    int starved_ = 0;           /* samples in a row with a starved stream   */
    double before_sum_ = 0;     /* the game's speed in those samples        */
    int before_n_ = 0;
    int settle_ = 0;            /* samples to pass over after a move        */
    int judging_ = 0;           /* samples left to judge the move by        */
    double before_ = -1;        /* the game's speed before the move         */
    double after_sum_ = 0;
    int after_n_ = 0;
};

}  // namespace ppj
