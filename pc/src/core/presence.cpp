#include "presence.h"

#include <cstdio>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "pspprojector_proto.h"

namespace ppj {

namespace {

/* Behind the hub's folder. Windows takes the forward slashes as well. */
const char kFolder[] = "/presence";
const char kFile[] = "/presence/project.json";
const char kTemp[] = "/presence/project.json.tmp";

/* ---- the file operations; a path is UTF-8 ----------------------------------- */

#ifdef _WIN32

/* Windows takes a name as UTF-16. Empty, which names no file, if `path` is
   not UTF-8. */
std::wstring wide(const std::string& path)
{
    std::wstring w;
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), (int)path.size(), nullptr, 0);
    if (n > 0) {
        w.resize((size_t)n);
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), (int)path.size(), &w[0], n);
    }
    return w;
}

bool is_folder(const std::string& path)
{
    const DWORD attributes = GetFileAttributesW(wide(path).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

/* If it cannot be made, writing the file fails next. */
void make_folder(const std::string& path)
{
    CreateDirectoryW(wide(path).c_str(), nullptr);
}

bool write_file(const std::string& path, const std::string& text)
{
    HANDLE f = CreateFileW(wide(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    DWORD put = 0;
    const bool ok = WriteFile(f, text.data(), (DWORD)text.size(), &put, nullptr) && put == text.size();
    return CloseHandle(f) && ok;
}

/* `from` takes the place of `to` in one step. */
bool replace_file(const std::string& from, const std::string& to)
{
    return MoveFileExW(wide(from).c_str(), wide(to).c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

/* True also if there was none. */
bool remove_file(const std::string& path)
{
    if (DeleteFileW(wide(path).c_str()))
        return true;
    const DWORD why = GetLastError();
    return why == ERROR_FILE_NOT_FOUND || why == ERROR_PATH_NOT_FOUND;
}

#else

bool is_folder(const std::string& path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

/* If it cannot be made, writing the file fails next. */
void make_folder(const std::string& path)
{
    mkdir(path.c_str(), 0700);
}

bool write_file(const std::string& path, const std::string& text)
{
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr)
        return false;
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    return std::fclose(f) == 0 && ok;
}

/* `from` takes the place of `to` in one step. */
bool replace_file(const std::string& from, const std::string& to)
{
    return std::rename(from.c_str(), to.c_str()) == 0;
}

/* True also if there was none. */
bool remove_file(const std::string& path)
{
    return unlink(path.c_str()) == 0 || errno == ENOENT || errno == ENOTDIR;
}

#endif

}  // namespace

std::string presence_text(const std::string& id, int64_t since)
{
    /* A product code is capital letters and digits (ppj_game_id), so it
       needs no escaping. */
    char text[160];
    std::snprintf(text, sizeof(text), "{ \"v\": 1, \"id\": \"%.9s\", \"title\": null, \"since\": %lld }\n",
                  id.c_str(), (long long)since);
    return text;
}

Presence::Presence(std::string hub_dir) : hub_(std::move(hub_dir)) {}

bool Presence::report(uint32_t game_prefix, uint32_t game_number, int64_t now)
{
    char id[PPJ_GAME_ID_SIZE];
    if (!ppj_game_id(game_prefix, game_number, id))
        return clear();
    try {
        if (id_ != id) {
            id_ = id;
            since_ = now;
        }
        std::string text = presence_text(id_, since_);
        /* Nothing new to say; or no hub to say it to, whose folder is never
           made here. */
        if (text == written_ || hub_.empty() || !is_folder(hub_))
            return true;
        /* Under another name first, so that the hub never reads half a file. */
        make_folder(hub_ + kFolder);
        if (write_file(hub_ + kTemp, text) && replace_file(hub_ + kTemp, hub_ + kFile)) {
            written_ = std::move(text);
            return true;
        }
    } catch (...) {
    }
    /* Better no file than one that names another game. */
    clear();
    return false;
}

bool Presence::clear()
{
    written_.clear();
    if (hub_.empty())
        return true;
    try {
        if (!is_folder(hub_ + kFolder))
            return true;
        /* The file, and what a write that was cut short left of it. */
        const bool temp = remove_file(hub_ + kTemp);
        return remove_file(hub_ + kFile) && temp;
    } catch (...) {
        return false;
    }
}

}  // namespace ppj
