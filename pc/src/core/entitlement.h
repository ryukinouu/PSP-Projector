/*
 * Raven Suite Pro: reading the entitlement the Raven Suite hub keeps.
 *
 * The hub activates a licence key with Raven Suite's licence service and
 * keeps the answer in %APPDATA%\Raven Suite\entitlement.json:
 *
 *     { "payload": "<base64url of the payload's bytes>",
 *       "signature": "<base64url of the Ed25519 signature over those bytes>" }
 *
 * and the payload is
 *
 *     { "v": 1, "tier": "pro", "features": ["project.upscaling", ...],
 *       "device": "<32 hex characters>", "issued": <Unix s>, "expires": <Unix s> }
 *
 * It counts when the signature is the licence service's, it was made for
 * this computer, and it has not expired (the hub renews it while the computer
 * is online; it lasts about a month without). Nothing here touches Windows:
 * pro.cpp reads the file and the computer's identity.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ppj {

struct Entitlement {
    enum class Why {
        Ok,
        Missing,            /* no file (or an empty one)                    */
        Malformed,          /* not the format above                         */
        BadSignature,       /* not signed by the licence service            */
        OtherDevice,        /* made for another computer                    */
        Expired,            /* not renewed for too long                     */
        NotYet,             /* issued in the future: the clock is wrong     */
    };

    Why why = Why::Missing;
    std::vector<std::string> features;
    int64_t issued = 0, expires = 0;

    bool valid() const { return why == Why::Ok; }
    /* True if it is valid and unlocks `feature` (e.g. "project.upscaling"). */
    bool has(const char* feature) const;
};

/* Clocks may be off by this much before "issued in the future" counts. */
const int64_t kEntitlementClockSlack = 24 * 60 * 60;

/*
 * Check the text of entitlement.json. `device` is this computer's id
 * (device_id below), `now` the time in Unix seconds.
 */
Entitlement check_entitlement(const std::string& file_text, const std::string& device, int64_t now,
                              const uint8_t public_key[32]);

/*
 * The id the licence service knows a computer by: the first 16 bytes, as
 * lowercase hex, of SHA-256 over "raven-suite-device:" and Windows' machine
 * GUID in lowercase.
 */
std::string device_id(const std::string& machine_guid);

void sha256(const uint8_t* data, size_t length, uint8_t out[32]);

/* base64url (RFC 4648 section 5), with or without padding. False if it is not. */
bool base64url_decode(const std::string& text, std::vector<uint8_t>* out);

}  // namespace ppj
