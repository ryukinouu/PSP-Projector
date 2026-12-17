#include "util.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace ppj {

/* ---- PNG -------------------------------------------------------------------- */

namespace {

uint32_t crc32(const uint8_t* p, size_t n, uint32_t crc = 0)
{
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    crc = ~crc;
    for (size_t i = 0; i < n; i++)
        crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

void put32(std::vector<uint8_t>& v, uint32_t x)
{
    v.push_back((uint8_t)(x >> 24));
    v.push_back((uint8_t)(x >> 16));
    v.push_back((uint8_t)(x >> 8));
    v.push_back((uint8_t)x);
}

void put_chunk(std::vector<uint8_t>& out, const char type[4], const std::vector<uint8_t>& data)
{
    put32(out, (uint32_t)data.size());
    size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    put32(out, crc32(out.data() + start, out.size() - start));
}

}  // namespace

std::vector<uint8_t> png_encode(const uint32_t* pixels, int width, int height)
{
    if (pixels == nullptr || width <= 0 || height <= 0 || width > 16384 || height > 16384)
        return std::vector<uint8_t>();

    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    std::vector<uint8_t> out(sig, sig + 8);

    std::vector<uint8_t> ihdr;
    put32(ihdr, (uint32_t)width);
    put32(ihdr, (uint32_t)height);
    ihdr.push_back(8);      /* bit depth                */
    ihdr.push_back(2);      /* colour type: RGB         */
    ihdr.push_back(0);      /* compression              */
    ihdr.push_back(0);      /* filter                   */
    ihdr.push_back(0);      /* no interlace             */
    put_chunk(out, "IHDR", ihdr);

    /* Raw image: each row is a filter byte (0) followed by RGB triples. */
    const size_t row = 1 + (size_t)width * 3;
    std::vector<uint8_t> raw(row * (size_t)height);
    for (int y = 0; y < height; y++) {
        uint8_t* d = &raw[row * (size_t)y];
        *d++ = 0;
        for (int x = 0; x < width; x++) {
            uint32_t p = pixels[(size_t)y * width + x];
            *d++ = (uint8_t)(p >> 16);
            *d++ = (uint8_t)(p >> 8);
            *d++ = (uint8_t)p;
        }
    }

    /* zlib stream made of "stored" deflate blocks. */
    std::vector<uint8_t> z;
    z.push_back(0x78);
    z.push_back(0x01);
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t n = std::min<size_t>(65535, raw.size() - pos);
        z.push_back(pos + n == raw.size() ? 1 : 0);
        z.push_back((uint8_t)n);
        z.push_back((uint8_t)(n >> 8));
        z.push_back((uint8_t)~n);
        z.push_back((uint8_t)(~n >> 8));
        z.insert(z.end(), raw.begin() + (std::ptrdiff_t)pos, raw.begin() + (std::ptrdiff_t)(pos + n));
        pos += n;
    }
    uint32_t a = 1, b = 0;
    for (uint8_t v : raw) {
        a = (a + v) % 65521;
        b = (b + a) % 65521;
    }
    put32(z, (b << 16) | a);
    put_chunk(out, "IDAT", z);
    put_chunk(out, "IEND", std::vector<uint8_t>());
    return out;
}

/* ---- PLUGINS.TXT ------------------------------------------------------------- */

const char kPluginFile[] = "psp-projector.prx";
/*
 * Runlevel "umd" means retail games (UMD discs and ISO/CSO images),
 * "homebrew" means homebrew apps (EBOOT.PBP; ARK-4 counts its own launcher
 * as one). Two lines rather than "game", which covers both, so that either
 * can be switched off on its own. Known limit: a homebrew app that starts
 * USB itself (for example a USB storage mode) finds the port taken.
 */
const char kPluginLine[] = "umd, ms0:/SEPLUGINS/psp-projector.prx, on";
const char kPluginLineHomebrew[] = "homebrew, ms0:/SEPLUGINS/psp-projector.prx, on";

namespace {

std::string lower(std::string s)
{
    for (char& c : s)
        c = (char)std::tolower((unsigned char)c);
    return s;
}

std::string trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) a++;
    while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

/* Split "runlevel, path, state" into its three fields. */
bool split_line(const std::string& line, std::string f[3])
{
    size_t c1 = line.find(',');
    if (c1 == std::string::npos) return false;
    size_t c2 = line.find(',', c1 + 1);
    if (c2 == std::string::npos) return false;
    f[0] = trim(line.substr(0, c1));
    f[1] = trim(line.substr(c1 + 1, c2 - c1 - 1));
    f[2] = trim(line.substr(c2 + 1));
    return true;
}

bool is_ours(const std::string& line)
{
    std::string t = trim(line);
    /* Comment markers the custom firmware recognises. */
    if (t.empty() || t[0] == '#' || t[0] == ';' || t.compare(0, 2, "//") == 0)
        return false;
    return lower(t).find(kPluginFile) != std::string::npos;
}

bool is_on(const std::string& state)
{
    std::string s = lower(state);
    return s == "on" || s == "1" || s == "true" || s == "enabled";
}

/* Does this runlevel cover retail games? */
bool covers_games(const std::string& runlevel)
{
    std::string r = lower(runlevel);
    return r == "umd" || r == "psp" || r == "umdemu" || r == "game" || r == "all" || r == "always";
}

/* Does this runlevel cover homebrew apps? */
bool covers_homebrew(const std::string& runlevel)
{
    std::string r = lower(runlevel);
    return r == "homebrew" || r == "app" || r == "game" || r == "all" || r == "always";
}

bool enabled_for(const std::string& text, bool (*covers)(const std::string&))
{
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        std::string f[3];
        if (is_ours(line) && split_line(line, f) && covers(f[0]) && is_on(f[2]))
            return true;
        pos = end + 1;
    }
    return false;
}

/* `text` with our line for one kind of program switched on or added. */
std::string enable_for(const std::string& text, bool (*covers)(const std::string&),
                       const char* new_line)
{
    if (enabled_for(text, covers))
        return text;

    const bool crlf = text.find("\r\n") != std::string::npos;
    const std::string eol = crlf ? "\r\n" : "\n";
    std::string out;
    bool done = false;
    size_t pos = 0;

    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        bool has_eol = end != std::string::npos;
        if (!has_eol) end = text.size();
        std::string line = text.substr(pos, end - pos);
        std::string body = line;
        if (!body.empty() && body.back() == '\r')
            body.pop_back();

        std::string f[3];
        if (!done && is_ours(body) && split_line(body, f) && covers(f[0])) {
            /* Our line exists but is switched off: switch it on. */
            out += f[0] + ", " + f[1] + ", on";
            out += has_eol ? eol : "";
            done = true;
        } else {
            out += line;
            if (has_eol) out += '\n';
        }
        pos = has_eol ? end + 1 : text.size();
    }

    if (!done) {
        if (!out.empty() && out.back() != '\n')
            out += eol;
        out += new_line;
        out += eol;
    }
    return out;
}

}  // namespace

bool plugins_txt_is_enabled(const std::string& text)
{
    return enabled_for(text, covers_games) && enabled_for(text, covers_homebrew);
}

std::string plugins_txt_enable(const std::string& text)
{
    return enable_for(enable_for(text, covers_games, kPluginLine), covers_homebrew,
                      kPluginLineHomebrew);
}

}  // namespace ppj
