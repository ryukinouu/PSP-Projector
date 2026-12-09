/*
 * Raven Suite Pro: what this PC's supporter entitlement switches on here.
 *
 * The entitlement is a small signed file that Raven Suite (the hub) keeps in
 * %APPDATA%\Raven Suite\entitlement.json once a supporter has entered their
 * key there. It names this PC and the features, and is good for 30 days;
 * the hub renews it. Here it is only read and checked (core/entitlement.h):
 * nothing is sent anywhere.
 */
#pragma once

namespace ppj {

struct Pro {
    bool upscaling = false;             /* the "Upscaled" and "Pixel art" pictures */
    bool frame_generation = false;
    /* Why not, when not: */
    bool found = false;                 /* there is an entitlement file          */
    bool expired = false;               /* ...that was good, but is too old      */

    bool operator==(const Pro& o) const
    {
        return upscaling == o.upscaling && frame_generation == o.frame_generation &&
               found == o.found && expired == o.expired;
    }
    bool operator!=(const Pro& o) const { return !(*this == o); }
};

/* Reads and checks the entitlement. Takes a few milliseconds. */
Pro pro_check();

/* True in a build made for trying the Pro features without an entitlement
   (make PRO_UNLOCKED=1): never in a released one. */
bool pro_unlocked_build();

}  // namespace ppj
