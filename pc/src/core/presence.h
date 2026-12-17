/*
 * Tells Raven Suite (the hub) which game the PSP is running, so that the hub
 * can show it, as Discord Rich Presence for example.
 *
 * While the PSP reports a game (ppj_info.game_prefix), one small file in the
 * hub's own folder says so:
 *
 *     <Raven Suite's folder>/presence/project.json
 *     { "v": 1, "id": "ULUS10391", "title": null, "since": 1797200000 }
 *
 * `id` is the game's product code and `since` the time, in Unix seconds, at
 * which this app first saw the game; the title is for the hub to find. The
 * file is there only while a PSP with a game is connected. It is replaced in
 * one step (written next to itself, then renamed), and it is made only where
 * the hub's folder is: without Raven Suite nothing is created. The app
 * itself sends nothing anywhere.
 *
 * None of this may get in the way of the stream: nothing here throws, and a
 * failure shows only in what a function returns, for the log.
 *
 * This file is also built for the unit tests and for the Linux and macOS
 * app. The few file operations in presence.cpp are written once for Windows
 * and once for the others; nothing else here differs.
 */
#pragma once

#include <cstdint>
#include <string>

namespace ppj {

/* The file's text for the game with product code `id`. */
std::string presence_text(const std::string& id, int64_t since);

class Presence {
public:
    /* `hub_dir` is Raven Suite's own folder, the one with entitlement.json,
       in UTF-8. Empty, or a folder that is not there: nothing is written. */
    explicit Presence(std::string hub_dir);

    /*
     * What an INFO packet says of the game; `now` is the time in Unix
     * seconds. The file is written if it would differ from the one written
     * last, and removed if the game is not known. `since` stays while the
     * game is the same one, also when the PSP was gone in between.
     * False if the file could not be written or removed.
     */
    bool report(uint32_t game_prefix, uint32_t game_number, int64_t now);

    /*
     * No PSP is connected: the file goes. Called when the app starts and
     * ends too, so what a run that did not end in order left behind goes as
     * well. False if a file is there and cannot be removed.
     */
    bool clear();

    /* The product code in the file, "" while there is no file. */
    std::string id() const { return written_.empty() ? std::string() : id_; }

private:
    std::string hub_;
    std::string id_;            /* the game seen last ...                   */
    int64_t since_ = 0;         /* ... and when it was first seen           */
    std::string written_;       /* the file's text, "" while there is none  */
};

}  // namespace ppj
