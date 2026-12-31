#pragma once

#include <algorithm>
#include <cctype>
#include <string>

namespace MikuPanMovies
{
// Accept both CD names and normalized relative paths. Staff movies are
// localized EU assets, even when Japanese voices are enabled.
inline std::string SixtyHz(std::string name)
{
    std::replace(name.begin(), name.end(), '\\', '/');
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char ch) { return std::toupper(ch); });
    if (name.rfind("CDROM0:/", 0) == 0) name.erase(0, 8);
    if (name.size() >= 2 && name.compare(name.size() - 2, 2, ";1") == 0)
        name.resize(name.size() - 2);
    if (name.size() <= 12 || name.find('/', 7) != std::string::npos ||
        name.compare(name.size() - 5, 5, "P.PSS") != 0)
        return {};
    if (name.rfind("MOVIE3/", 0) == 0) name.erase(5, 1);
    else if (name.rfind("MOVIE4/", 0) == 0) name[5] = '2';
    else if (name.rfind("MOVIE5/", 0) != 0) return {};
    name.erase(name.size() - 5, 1);
    return name;
}

template<class Resolve>
bool ResolveMovie(const char* name, Resolve resolve, bool& fallback)
{
    fallback = false;
    if (resolve(name)) return true;
    if (!name) return false;
    const auto alternate = SixtyHz(name);
    fallback = !alternate.empty() && resolve(alternate.c_str());
    return fallback;
}
}
