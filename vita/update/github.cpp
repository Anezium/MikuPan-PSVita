#include "update.h"
#include "roots.h"

#include <curl/curl.h>
#include <json/json.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#ifdef __vita__
#include "../platform/vita_diag.h"
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/sysmodule.h>
#endif

namespace VitaUpdate {
namespace {

constexpr char kFeed[] =
    "https://api.github.com/repos/Anezium/MikuPan-PSVita/releases?per_page=10";
constexpr char kReleases[] =
    "https://github.com/Anezium/MikuPan-PSVita/releases/download/";

std::string assetURL(const std::string& tag)
{
    return kReleases + tag + "/" + kAsset;
}

bool digit(char c) { return c >= '0' && c <= '9'; }

bool readAsset(const Json::Value& row, Release& release)
{
    if (!row["draft"].isBool() || row["draft"].asBool() ||
        !row["tag_name"].isString() || !row["assets"].isArray())
        return false;
    release.tag = row["tag_name"].asString();
    release.version = parseVersion(release.tag);
    if (!release.version)
        return false;
    for (const auto& asset : row["assets"]) {
        if (!asset.isObject() || !asset["name"].isString() || asset["name"].asString() != kAsset)
            continue;
        if (release.bytes || !asset["state"].isString() || asset["state"].asString() != "uploaded" ||
            !asset["browser_download_url"].isString() ||
            asset["browser_download_url"].asString() != assetURL(release.tag) ||
            !asset["size"].isUInt() || !asset["digest"].isString())
            return false;
        release.bytes = asset["size"].asUInt();
        const std::string digest = asset["digest"].asString();
        if (release.bytes < 1024 || release.bytes > kMaxVpk || digest.size() != 71 ||
            !digest.starts_with("sha256:") ||
            digest.find_first_not_of("0123456789abcdef", 7) != std::string::npos)
            return false;
        release.sha256 = digest.substr(7);
    }
    if (release.bytes != 0 && row["body"].isString())
        release.notes = formatReleaseNotes(row["body"].asString());
    return release.bytes != 0;
}

struct Network {
#ifdef __vita__
    std::unique_ptr<unsigned char[]> memory;
    bool module = false, net = false, ctl = false;
#endif
    bool curl = false;

    bool ready()
    {
#ifdef __vita__
        if (sceSysmoduleIsLoaded(SCE_SYSMODULE_NET) != SCE_SYSMODULE_LOADED) {
            if (sceSysmoduleLoadModule(SCE_SYSMODULE_NET) < 0)
                return false;
            module = true;
        }
        constexpr int bytes = 1024 * 1024;
        memory.reset(new (std::nothrow) unsigned char[bytes]);
        if (!memory)
            return false;
        SceNetInitParam params{memory.get(), bytes, 0};
        net = sceNetInit(&params) == 0;
        ctl = sceNetCtlInit() == 0;
        int state = 0;
        if (sceNetCtlInetGetState(&state) < 0 || state != SCE_NETCTL_STATE_CONNECTED) {
            MikuPan_DiagLog("Update: offline (net %d ctl %d state %d)", net, ctl, state);
            return false; // Never open Wi-Fi settings or wait for a connection.
        }
#endif
        curl = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
        return curl;
    }

    ~Network()
    {
        if (curl) curl_global_cleanup();
#ifdef __vita__
        if (ctl) sceNetCtlTerm();
        if (net) sceNetTerm();
        if (module) sceSysmoduleUnloadModule(SCE_SYSMODULE_NET);
#endif
    }
};

struct Body {
    Progress& progress;
    size_t limit;
    FILE* file;
    std::string json;
    size_t size = 0;
    CURL* handle = nullptr;
};

size_t receive(char* data, size_t width, size_t count, void* opaque)
{
    auto& body = *static_cast<Body*>(opaque);
    if (!width || count > SIZE_MAX / width || body.progress.cancel.load())
        return 0;
    const size_t n = count * width;
    long code = 0;
    if (curl_easy_getinfo(body.handle, CURLINFO_RESPONSE_CODE, &code) != CURLE_OK)
        return 0;
    if (code != 200)
        return n; // Never append a redirect page to a package.
    if (n > body.limit - body.size)
        return 0;
    if (body.file) {
        if (std::fwrite(data, 1, n, body.file) != n)
            return 0;
        body.progress.percent.store(static_cast<unsigned>((body.size + n) * 70ull / body.limit));
    } else {
        try {
            body.json.append(data, n);
        } catch (...) {
            return 0;
        }
    }
    body.size += n;
    return n;
}

int cancelled(void* data, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    return static_cast<Progress*>(data)->cancel.load() ? 1 : 0;
}

bool request(std::string url, Body& body)
{
    Network network;
    if (!network.ready())
        return false;
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(curl_easy_init(), curl_easy_cleanup);
    if (!handle)
        return false;
    CURL* h = handle.get();
    body.handle = h;
    curl_blob roots{const_cast<char*>(kTrustAnchors), sizeof(kTrustAnchors) - 1, CURL_BLOB_NOCOPY};
    // Do not silently lose TLS validation on SDKs with an incompatible curl backend.
#define SET(option, value) do { \
    if (curl_easy_setopt(h, option, value) != CURLE_OK) return false; \
} while (false)
    SET(CURLOPT_CAINFO_BLOB, &roots);
    SET(CURLOPT_SSL_VERIFYPEER, 1L);
    SET(CURLOPT_SSL_VERIFYHOST, 2L);
    SET(CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2));
    SET(CURLOPT_PROTOCOLS_STR, "https");
    SET(CURLOPT_FOLLOWLOCATION, 0L);
    SET(CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_1_1));
    SET(CURLOPT_USERAGENT, "Project-Zero-Vita-Updater");
    SET(CURLOPT_NOSIGNAL, 1L);
    SET(CURLOPT_CONNECTTIMEOUT, body.file ? 12L : 5L);
    SET(CURLOPT_TIMEOUT, body.file ? 240L : 12L);
    SET(CURLOPT_LOW_SPEED_LIMIT, 128L);
    SET(CURLOPT_LOW_SPEED_TIME, 20L);
    SET(CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(body.limit));
    SET(CURLOPT_XFERINFOFUNCTION, cancelled);
    SET(CURLOPT_XFERINFODATA, &body.progress);
    SET(CURLOPT_NOPROGRESS, 0L);
    SET(CURLOPT_WRITEFUNCTION, receive);
    SET(CURLOPT_WRITEDATA, &body);
    for (int attempt = 0; attempt < 3 && !body.progress.cancel.load(); ++attempt) {
        SET(CURLOPT_URL, url.c_str());
        const CURLcode error = curl_easy_perform(h);
        long code = 0;
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
#ifdef __vita__
        MikuPan_DiagLog("Update: HTTP %ld curl %d bytes %u", code, int(error), unsigned(body.size));
#endif
        if (error != CURLE_OK)
            return false;
        if (code == 200)
            return body.size && (!body.file || body.size == body.limit);
        char* target = nullptr;
        if (!body.file || code < 300 || code >= 400 ||
            curl_easy_getinfo(h, CURLINFO_REDIRECT_URL, &target) != CURLE_OK || !target)
            return false;
        url = target;
        if (!url.starts_with("https://release-assets.githubusercontent.com/") &&
            !url.starts_with("https://objects.githubusercontent.com/"))
            return false;
    }
#undef SET
    return false;
}
} // namespace

int parseVersion(std::string_view tag)
{
    // Both the original v1.00-beta and v1.0.1-beta map to Sony's NN.NN field.
    if (!tag.starts_with('v'))
        return 0;
    tag.remove_prefix(1);
    if (tag.ends_with("-beta"))
        tag.remove_suffix(5);
    const size_t dot = tag.find('.');
    if ((dot != 1 && dot != 2) || !digit(tag[0]) || tag[0] == '0' ||
        (dot == 2 && !digit(tag[1])))
        return 0;
    const int major = dot == 1 ? tag[0] - '0' : 10 * (tag[0] - '0') + tag[1] - '0';
    tag.remove_prefix(dot + 1);
    if ((tag.size() != 2 && !(tag.size() == 3 && tag[1] == '.')) ||
        !digit(tag.front()) || !digit(tag.back()))
        return 0;
    return major * 100 + (tag.front() - '0') * 10 + tag.back() - '0';
}

std::string displayVersion(int v)
{
    return std::to_string(v / 100) + "." + std::to_string(v / 10 % 10) + "." + std::to_string(v % 10);
}

std::string appVersion(int v)
{
    return {char('0' + v / 1000), char('0' + v / 100 % 10), '.',
            char('0' + v / 10 % 10), char('0' + v % 10)};
}

namespace {

size_t utf8CharLen(std::string_view s, size_t i)
{
    const uint8_t b = static_cast<uint8_t>(s[i]);
    size_t len = 0;
    if ((b & 0x80) == 0)
        len = 1;
    else if ((b & 0xE0) == 0xC0)
        len = 2;
    else if ((b & 0xF0) == 0xE0)
        len = 3;
    else if ((b & 0xF8) == 0xF0)
        len = 4;
    else
        return 0;
    if (i + len > s.size())
        return 0;
    for (size_t k = 1; k < len; ++k) {
        if ((static_cast<uint8_t>(s[i + k]) & 0xC0) != 0x80)
            return 0;
    }
    return len;
}

std::string truncateUtf8(std::string_view s, size_t maxBytes)
{
    if (s.size() <= maxBytes) {
        // Still validate UTF-8 end boundary in case caller passed arbitrary bytes.
        size_t i = 0;
        while (i < s.size()) {
            const size_t len = utf8CharLen(s, i);
            if (!len)
                break;
            i += len;
        }
        return std::string(s.substr(0, i));
    }
    if (maxBytes == 0)
        return {};
    constexpr std::string_view kEllipsis = "\xE2\x80\xA6";
    if (maxBytes < kEllipsis.size()) {
        size_t i = 0;
        while (i < s.size()) {
            const size_t len = utf8CharLen(s, i);
            if (!len || i + len > maxBytes)
                break;
            i += len;
        }
        return std::string(s.substr(0, i));
    }
    const size_t limit = maxBytes - kEllipsis.size();
    size_t i = 0, lastValid = 0, lastBreak = 0;
    while (i < s.size()) {
        const size_t len = utf8CharLen(s, i);
        if (!len || i + len > limit)
            break;
        if (len == 1 && (s[i] == ' ' || s[i] == '\n'))
            lastBreak = i;
        i += len;
        lastValid = i;
    }
    size_t cut = (lastBreak >= limit / 2) ? lastBreak : lastValid;
    while (cut > 0 && (s[cut - 1] == ' ' || s[cut - 1] == '\n' || s[cut - 1] == ',' || s[cut - 1] == ';'))
        --cut;
    return std::string(s.substr(0, cut)) + std::string(kEllipsis);
}

std::string_view trimSpaces(std::string_view s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.remove_suffix(1);
    return s;
}

bool isRuleLine(std::string_view s)
{
    if (s.size() < 3)
        return false;
    const char c = s.front();
    if (c != '-' && c != '*' && c != '_')
        return false;
    for (char ch : s) {
        if (ch != c && ch != ' ')
            return false;
    }
    return true;
}

std::string cleanInlineMarkdown(std::string_view line)
{
    std::string out;
    out.reserve(line.size());
    bool pendingSpace = false;
    auto pushSpace = [&]() {
        if (!out.empty())
            pendingSpace = true;
    };
    auto flushSpace = [&]() {
        if (pendingSpace) {
            out.push_back(' ');
            pendingSpace = false;
        }
    };
    for (size_t i = 0; i < line.size();) {
        // Strip inline HTML comments <!-- ... -->
        if (line.substr(i, 4) == "<!--") {
            const size_t end = line.find("-->", i + 4);
            if (end == std::string_view::npos)
                break;
            i = end + 3;
            pushSpace();
            continue;
        }
        // Convert Markdown links [label](url) -> label (skip images ![alt](url))
        if (line[i] == '!' && i + 1 < line.size() && line[i + 1] == '[') {
            const size_t closeBracket = line.find("](", i + 2);
            if (closeBracket != std::string_view::npos) {
                const size_t closeParen = line.find(')', closeBracket + 2);
                if (closeParen != std::string_view::npos) {
                    i = closeParen + 1;
                    pushSpace();
                    continue;
                }
            }
        }
        if (line[i] == '[') {
            const size_t closeBracket = line.find("](", i + 1);
            if (closeBracket != std::string_view::npos) {
                const size_t closeParen = line.find(')', closeBracket + 2);
                if (closeParen != std::string_view::npos) {
                    const std::string label = cleanInlineMarkdown(line.substr(i + 1, closeBracket - i - 1));
                    if (!label.empty()) {
                        flushSpace();
                        out += label;
                    }
                    i = closeParen + 1;
                    continue;
                }
            }
        }
        // Strip **, __, and ` formatting markers
        if ((line[i] == '*' && i + 1 < line.size() && line[i + 1] == '*') ||
            (line[i] == '_' && i + 1 < line.size() && line[i + 1] == '_')) {
            i += 2;
            continue;
        }
        if (line[i] == '`') {
            ++i;
            continue;
        }
        const uint8_t b = static_cast<uint8_t>(line[i]);
        if (b < 0x20 || b == 0x7F) {
            pushSpace();
            ++i;
            continue;
        }
        if (b == ' ') {
            pushSpace();
            ++i;
            continue;
        }
        const size_t len = utf8CharLen(line, i);
        if (!len) {
            ++i;
            continue;
        }
        flushSpace();
        out.append(line.data() + i, len);
        i += len;
    }
    return out;
}

} // namespace

std::string formatReleaseNotes(std::string_view body, size_t maxBytes)
{
    if (body.empty() || maxBytes == 0)
        return {};
    std::vector<std::string> bullets;
    std::vector<std::string> plain;
    bool inFence = false;
    bool inComment = false;
    size_t pos = 0;
    while (pos < body.size()) {
        const size_t nl = body.find('\n', pos);
        const std::string_view raw = nl == std::string_view::npos
            ? body.substr(pos) : body.substr(pos, nl - pos);
        pos = nl == std::string_view::npos ? body.size() : nl + 1;

        std::string_view line = trimSpaces(raw);
        if (inComment) {
            const size_t end = line.find("-->");
            if (end == std::string_view::npos)
                continue;
            line = trimSpaces(line.substr(end + 3));
            inComment = false;
        }
        if (line.starts_with("<!--")) {
            const size_t end = line.find("-->", 4);
            if (end == std::string_view::npos) {
                inComment = true;
                continue;
            }
            line = trimSpaces(line.substr(end + 3));
        }
        if (line.starts_with("```")) {
            inFence = !inFence;
            continue;
        }
        if (inFence || line.empty() || isRuleLine(line))
            continue;
        if (line.starts_with('#')) {
            if (!bullets.empty())
                break; // Keep only the first changelog section.
            continue;
        }
        constexpr std::string_view kBullet = "\xE2\x80\xA2 ";
        bool isBullet = false;
        if ((line.starts_with("- ") || line.starts_with("* ") || line.starts_with("+ "))) {
            line.remove_prefix(2);
            isBullet = true;
        } else if (line.starts_with(kBullet)) {
            line.remove_prefix(kBullet.size());
            isBullet = true;
        }
        const std::string cleaned = cleanInlineMarkdown(trimSpaces(line));
        if (cleaned.empty())
            continue;
        if (isBullet) {
            bullets.push_back(std::string(kBullet) + cleaned);
            if (bullets.size() >= 4)
                break;
        } else if (bullets.empty() && plain.size() < 2) {
            plain.push_back(cleaned);
        }
    }

    const auto& chosen = !bullets.empty() ? bullets : plain;
    std::string result;
    for (const auto& entry : chosen) {
        const size_t sep = result.empty() ? 0 : 1;
        if (result.size() + sep + entry.size() <= maxBytes) {
            if (sep)
                result.push_back('\n');
            result += entry;
        } else if (result.empty()) {
            return truncateUtf8(entry, maxBytes);
        } else {
            const size_t rem = maxBytes - result.size() - sep;
            if (rem >= 24) {
                result.push_back('\n');
                result += truncateUtf8(entry, rem);
            }
            break;
        }
    }
    return result;
}

std::string buildUpdatePrompt(int installed, const Release& release, std::string_view question,
                              size_t maxBytes)
{
    const auto size = (release.bytes * 10ull + 524288) / 1048576;
    const std::string header = "Project Zero  v" + displayVersion(installed) + "  \xE2\x86\x92  v" +
        displayVersion(release.version) + "  (" + std::to_string(size / 10) + "." +
        std::to_string(size % 10) + " MiB)";
    const std::string footer(question);
    const std::string base = header + "\n\n" + footer;
    if (release.notes.empty() || maxBytes <= base.size() + 26)
        return truncateUtf8(base, maxBytes);
    const size_t notesBudget = std::min<size_t>(260, maxBytes - base.size() - 2);
    const std::string fitted = truncateUtf8(release.notes, notesBudget);
    if (fitted.empty())
        return truncateUtf8(base, maxBytes);
    return header + "\n\n" + fitted + "\n\n" + footer;
}

bool selectRelease(const std::string& json, int installed, Release& selected)
{
    selected = {};
    if (json.empty() || json.size() > kMaxFeed)
        return false;
    Json::CharReaderBuilder builder;
    builder["collectComments"] = false;
    builder["allowComments"] = false;
    builder["failIfExtra"] = true;
    builder["rejectDupKeys"] = true;
    builder["stackLimit"] = 24;
    std::unique_ptr<Json::CharReader> parser(builder.newCharReader());
    Json::Value rows;
    if (!parser->parse(json.data(), json.data() + json.size(), &rows, nullptr) || !rows.isArray())
        return false;
    for (const auto& row : rows) {
        Release candidate;
        if (row.isObject() && readAsset(row, candidate) && candidate.version > installed &&
            candidate.version > selected.version)
            selected = std::move(candidate);
    }
    return selected.version > installed;
}

bool checkGitHub(int installed, Release& selected, Progress& progress)
{
    Body body{progress, kMaxFeed, nullptr, {}};
    return request(kFeed, body) && selectRelease(body.json, installed, selected);
}

bool download(const Release& release, const std::string& path, Progress& progress)
{
    if (!release.version || parseVersion(release.tag) != release.version || release.bytes > kMaxVpk)
        return false;
    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(path.c_str(), "wb"), std::fclose);
    if (!file)
        return false;
    Body body{progress, release.bytes, file.get(), {}};
    const bool ok = request(assetURL(release.tag), body);
    return std::fclose(file.release()) == 0 && ok;
}
} // namespace VitaUpdate
