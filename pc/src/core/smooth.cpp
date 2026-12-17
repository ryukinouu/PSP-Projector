#include "core/smooth.h"

namespace ppj {

namespace {

/* The stream is starved below this share of what it can be expected to give. */
const double kStarvedShare = 0.7;
/* ... for this many samples (seconds) in a row. */
const int kStarvedSamples = 4;
/* After a move: samples passed over, then samples the game's speed is taken from. */
const int kSettleSamples = 1;
const int kJudgeSamples = 3;
/* The game keeps its speed if it shows at least this share of its pictures. */
const double kKeptShare = 0.9;
/* Below this the game's speed says nothing (a still picture, a loading screen,
   or a game that draws into the buffer on the screen). */
const double kLeastGameFps = 5.0;

}  // namespace

void AutoSmooth::reset()
{
    *this = AutoSmooth();
}

bool AutoSmooth::on_sample(const Sample& s)
{
    if (!(s.seconds > 0.2 && s.seconds < 5.0))
        return false;

    const double fps = s.frames / s.seconds;
    const double game = s.game_known ? s.game_pictures / s.seconds : -1;
    const bool game_tells = game >= kLeastGameFps;
    game_fps_ = game;

    /* Just moved ahead: did that cost the game pictures? */
    if (judging_ > 0) {
        if (settle_ > 0) {
            settle_--;
            return false;
        }
        if (s.game_known) {
            after_sum_ += game;
            after_n_++;
        }
        if (--judging_ > 0)
            return false;
        if (before_ >= kLeastGameFps && after_n_ > 0 && after_sum_ / after_n_ < kKeptShare * before_) {
            level_--;
            held_back_ = true;
            starved_ = 0;
            return true;
        }
        return false;
    }

    /* The plugin copies a picture once, so a stream cannot give more frames
       than the game shows pictures. */
    double expected = s.asked_fps;
    if (game_tells && game < expected)
        expected = game;

    if (fps < kStarvedShare * expected && s.usb_keeps_up) {
        starved_++;
        if (game_tells) {
            before_sum_ += game;
            before_n_++;
        }
    } else {
        starved_ = 0;
        before_sum_ = 0;
        before_n_ = 0;
    }

    /* Without the game's own frame rate (an older plugin) nothing would tell
       that a move slows the game, so none is made. */
    if (starved_ < kStarvedSamples || level_ >= kTopLevel || held_back_ || !s.game_known)
        return false;

    before_ = before_n_ > 0 ? before_sum_ / before_n_ : -1;
    level_++;
    starved_ = 0;
    before_sum_ = 0;
    before_n_ = 0;
    settle_ = kSettleSamples;
    judging_ = kJudgeSamples;
    after_sum_ = 0;
    after_n_ = 0;
    return true;
}

}  // namespace ppj
