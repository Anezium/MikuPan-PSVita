#pragma once

#ifdef __vita__
#define MIKUPAN_VITA_DATA_ROOT "ux0:data/MikuPan"
#define MIKUPAN_VITA_LEGACY_ROOT "ux0:data/Mikompilation/MikuPan"

#ifdef __cplusplus
#include <filesystem>
#include <string>
#include <string_view>

// Vita treats the device prefix as absolute, unlike std::filesystem::path.
// Accept the spellings used by homebrew and FTP, and rebase legacy ini paths.
inline std::string MikuPan_VitaDataPath(std::string path)
{
    if (path.empty())
        return {};

    for (char &ch : path)
        if (ch == '\\')
            ch = '/';

    if (path.starts_with("ux0:/"))
    {
        const auto first = path.find_first_not_of('/', 4);
        if (first == std::string::npos)
            return {};
        path.erase(4, first - 4);
    }
    else if (path.find(':') == std::string::npos && path.front() != '/')
    {
        path = MIKUPAN_VITA_DATA_ROOT "/" + path;
    }

    path = std::filesystem::path(path).lexically_normal().generic_string();
    constexpr std::string_view legacy = MIKUPAN_VITA_LEGACY_ROOT;
    if (path == legacy || path.starts_with(MIKUPAN_VITA_LEGACY_ROOT "/"))
        path.replace(0, legacy.size(), MIKUPAN_VITA_DATA_ROOT);

    return path == MIKUPAN_VITA_DATA_ROOT || path.starts_with(MIKUPAN_VITA_DATA_ROOT "/")
        ? path : std::string();
}
#endif
#endif
