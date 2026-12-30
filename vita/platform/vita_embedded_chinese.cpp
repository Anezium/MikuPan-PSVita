#include "mikupan/mikupan_i18n.h"

#ifdef MIKUPAN_VITA_EMBEDDED_CHINESE_UI
#include "embedded_chinese_ui.inc"
#include <cstring>
#include <zlib.h>

MIKUPAN_NAMESPACE_BEGIN

bool MikuPan_LoadEmbeddedChineseAsset(const char *relative_path,
                                      std::vector<unsigned char> &out)
{
    if (relative_path == nullptr)
    {
        return false;
    }
    for (const auto &asset : kEmbeddedChineseUiAssets)
    {
        if (std::strcmp(asset.path, relative_path) != 0)
        {
            continue;
        }
        out.resize(asset.raw_size);
        uLongf dest_len = static_cast<uLongf>(asset.raw_size);
        if (uncompress(out.data(), &dest_len, asset.compressed,
                       static_cast<uLong>(asset.compressed_size)) != Z_OK
            || dest_len != asset.raw_size)
        {
            out.clear();
            return false;
        }
        return true;
    }
    return false;
}

MIKUPAN_NAMESPACE_END
#endif
