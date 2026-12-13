#pragma once

#include "mikupan/mikupan_region.h"

#ifdef BUILD_EU_VERSION

#include <algorithm>
#include <array>
#include <span>

MIKUPAN_NAMESPACE_BEGIN

// Nonnegative sources are EU archive entry numbers redirected to JP data.
constexpr int kEuSubtitleSource = -1;
constexpr int kJapaneseMovieSubtitleSource = -2;

struct SubtitleTimingWindow
{
    unsigned int in;
    unsigned int out;

    constexpr bool Contains(unsigned int tick) const
    {
        return in <= tick && tick < out;
    }
};

struct SubtitleTimingTrack
{
    int type;
    int key;
    int source;
    unsigned int first;
    unsigned int count;
};

#include "data_eu/subtitles_jp_timing.h"

inline std::span<const SubtitleTimingWindow> FindJapaneseSubtitleTrack(
    int type, int key, int source)
{
    if (source == kEuSubtitleSource)
    {
        return {};
    }

    const auto track = std::lower_bound(
        kJapaneseSubtitleTracks.begin(), kJapaneseSubtitleTracks.end(), key,
        [type](const SubtitleTimingTrack& row, int key) {
            return row.type < type || (row.type == type && row.key < key);
        });
    if (track == kJapaneseSubtitleTracks.end() || track->type != type ||
        track->key != key || track->source != source)
    {
        return {};
    }
    return std::span{kJapaneseSubtitleWindows}.subspan(track->first, track->count);
}

inline SubtitleTimingWindow GetSubtitleTimingWindow(
    std::span<const SubtitleTimingWindow> japanese, unsigned int cue,
    SubtitleTimingWindow european)
{
    if (cue < japanese.size() && japanese[cue].out != 0)
    {
        return japanese[cue];
    }
    return european;
}

MIKUPAN_NAMESPACE_END
#endif // BUILD_EU_VERSION
