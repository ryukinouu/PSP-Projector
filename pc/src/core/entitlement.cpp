#include "entitlement.h"

#include <cstring>

#include "ed25519.h"

namespace ppj {

/* ---- SHA-256 (FIPS 180-4) ----------------------------------------------------- */

namespace {

const uint32_t kSha256K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void sha256_block(uint32_t h[8], const uint8_t* p)
{
    uint32_t w[64], a[8];

    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    for (int i = 0; i < 8; i++)
        a[i] = h[i];
    for (int i = 0; i < 64; i++) {
        uint32_t s1 = rotr(a[4], 6) ^ rotr(a[4], 11) ^ rotr(a[4], 25);
        uint32_t ch = (a[4] & a[5]) ^ (~a[4] & a[6]);
        uint32_t t1 = a[7] + s1 + ch + kSha256K[i] + w[i];
        uint32_t s0 = rotr(a[0], 2) ^ rotr(a[0], 13) ^ rotr(a[0], 22);
        uint32_t maj = (a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]);
        uint32_t t2 = s0 + maj;
        a[7] = a[6]; a[6] = a[5]; a[5] = a[4]; a[4] = a[3] + t1;
        a[3] = a[2]; a[2] = a[1]; a[1] = a[0]; a[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++)
        h[i] += a[i];
}

}  // namespace

void sha256(const uint8_t* data, size_t length, uint8_t out[32])
{
    uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                      0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    uint8_t last[128];
    size_t full = length / 64, rest = length % 64, n;

    for (size_t i = 0; i < full; i++)
        sha256_block(h, data + 64 * i);
    std::memset(last, 0, sizeof(last));
    if (rest != 0)
        std::memcpy(last, data + 64 * full, rest);
    last[rest] = 0x80;
    n = rest < 56 ? 64 : 128;
    uint64_t bits = (uint64_t)length * 8;
    for (int i = 0; i < 8; i++)
        last[n - 1 - i] = (uint8_t)(bits >> (8 * i));
    sha256_block(h, last);
    if (n == 128)
        sha256_block(h, last + 64);
    for (int i = 0; i < 8; i++) {
        out[4 * i] = (uint8_t)(h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(h[i] >> 8);
        out[4 * i + 3] = (uint8_t)h[i];
    }
}

std::string device_id(const std::string& machine_guid)
{
    static const char hex[] = "0123456789abcdef";
    std::string text = "raven-suite-device:";
    uint8_t digest[32];
    std::string id;

    for (char c : machine_guid)
        text += (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    sha256((const uint8_t*)text.data(), text.size(), digest);
    for (int i = 0; i < 16; i++) {
        id += hex[digest[i] >> 4];
        id += hex[digest[i] & 15];
    }
    return id;
}

bool base64url_decode(const std::string& text, std::vector<uint8_t>* out)
{
    uint32_t acc = 0;
    int bits = 0;
    size_t n = text.size();

    out->clear();
    while (n > 0 && text[n - 1] == '=')
        n--;
    if (n % 4 == 1)
        return false;
    for (size_t i = 0; i < n; i++) {
        char c = text[i];
        int v;

        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '-') v = 62;
        else if (c == '_') v = 63;
        else return false;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out->push_back((uint8_t)(acc >> bits));
        }
    }
    return true;
}

/* ---- the little JSON the file and its payload need ------------------------------- */

namespace {

struct Reader {
    const char* p;
    const char* end;

    void space()
    {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
            p++;
    }
    bool take(char c)
    {
        space();
        if (p < end && *p == c) {
            p++;
            return true;
        }
        return false;
    }
    /* A string. Escapes other than \" \\ \/ and \uXXXX below 128 are refused:
       nothing this reads has them. */
    bool string(std::string* out)
    {
        out->clear();
        if (!take('"'))
            return false;
        while (p < end && *p != '"') {
            char c = *p++;
            if (c == '\\') {
                if (p >= end)
                    return false;
                c = *p++;
                if (c == 'u') {
                    unsigned v = 0;
                    if (end - p < 4)
                        return false;
                    for (int i = 0; i < 4; i++) {
                        char h = *p++;
                        v <<= 4;
                        if (h >= '0' && h <= '9') v |= (unsigned)(h - '0');
                        else if (h >= 'a' && h <= 'f') v |= (unsigned)(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') v |= (unsigned)(h - 'A' + 10);
                        else return false;
                    }
                    if (v == 0 || v > 127)
                        return false;
                    c = (char)v;
                } else if (c != '"' && c != '\\' && c != '/') {
                    return false;
                }
            } else if ((unsigned char)c < 0x20) {
                return false;
            }
            out->push_back(c);
        }
        if (p >= end)
            return false;
        p++;
        return true;
    }
    bool integer(int64_t* out)
    {
        int64_t v = 0;
        int digits = 0;

        space();
        while (p < end && *p >= '0' && *p <= '9' && digits < 18) {
            v = v * 10 + (*p++ - '0');
            digits++;
        }
        if (digits == 0 || (p < end && ((*p >= '0' && *p <= '9') || *p == '.' || *p == 'e' || *p == 'E')))
            return false;
        *out = v;
        return true;
    }
    /* Pass over any value. */
    bool skip(int depth)
    {
        std::string s;

        space();
        if (p >= end || depth > 8)
            return false;
        if (*p == '"')
            return string(&s);
        if (*p == '{' || *p == '[') {
            char close = *p == '{' ? '}' : ']';
            bool object = *p == '{';
            p++;
            if (take(close))
                return true;
            do {
                if (object && (!string(&s) || !take(':')))
                    return false;
                if (!skip(depth + 1))
                    return false;
            } while (take(','));
            return take(close);
        }
        const char* start = p;
        while (p < end && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
            p++;
        return p > start;
    }
};

}  // namespace

bool Entitlement::has(const char* feature) const
{
    if (!valid())
        return false;
    for (const std::string& f : features)
        if (f == feature)
            return true;
    return false;
}

Entitlement check_entitlement(const std::string& file_text, const std::string& device, int64_t now,
                              const uint8_t public_key[32])
{
    Entitlement e;
    std::string payload64, signature64, key;
    bool have_payload = false, have_signature = false;

    {
        Reader r{ file_text.data(), file_text.data() + file_text.size() };
        r.space();
        if (r.p >= r.end)
            return e;                           /* Missing */
        e.why = Entitlement::Why::Malformed;
        if (!r.take('{'))
            return e;
        if (!r.take('}')) {
            do {
                if (!r.string(&key) || !r.take(':'))
                    return e;
                if (key == "payload") {
                    if (!r.string(&payload64))
                        return e;
                    have_payload = true;
                } else if (key == "signature") {
                    if (!r.string(&signature64))
                        return e;
                    have_signature = true;
                } else if (!r.skip(0)) {
                    return e;
                }
            } while (r.take(','));
            if (!r.take('}'))
                return e;
        }
    }
    std::vector<uint8_t> payload, signature;
    if (!have_payload || !have_signature || !base64url_decode(payload64, &payload) ||
        !base64url_decode(signature64, &signature) || signature.size() != 64 || payload.empty())
        return e;

    if (!ed25519_verify(signature.data(), payload.data(), payload.size(), public_key)) {
        e.why = Entitlement::Why::BadSignature;
        return e;
    }

    /* The payload is the licence service's own: what it says is what counts. */
    int64_t version = 0;
    std::string made_for, text;
    bool have_issued = false, have_expires = false;
    Reader r{ (const char*)payload.data(), (const char*)payload.data() + payload.size() };

    if (!r.take('{'))
        return e;
    if (!r.take('}')) {
        do {
            if (!r.string(&key) || !r.take(':'))
                return e;
            if (key == "v") {
                if (!r.integer(&version))
                    return e;
            } else if (key == "device") {
                if (!r.string(&made_for))
                    return e;
            } else if (key == "issued") {
                if (!r.integer(&e.issued))
                    return e;
                have_issued = true;
            } else if (key == "expires") {
                if (!r.integer(&e.expires))
                    return e;
                have_expires = true;
            } else if (key == "features") {
                if (!r.take('['))
                    return e;
                if (!r.take(']')) {
                    do {
                        if (!r.string(&text))
                            return e;
                        e.features.push_back(text);
                    } while (r.take(','));
                    if (!r.take(']'))
                        return e;
                }
            } else if (!r.skip(0)) {
                return e;
            }
        } while (r.take(','));
        if (!r.take('}'))
            return e;
    }
    if (version != 1 || !have_issued || !have_expires || made_for.empty())
        return e;

    if (made_for != device)
        e.why = Entitlement::Why::OtherDevice;
    else if (e.expires <= now)
        e.why = Entitlement::Why::Expired;
    else if (e.issued > now + kEntitlementClockSlack)
        e.why = Entitlement::Why::NotYet;
    else
        e.why = Entitlement::Why::Ok;
    return e;
}

}  // namespace ppj
