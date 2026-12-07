#include "mikupan/mikupan_region.h"
#include "mikupan/bake/mikupan_bake.h"

MIKUPAN_NAMESPACE_BEGIN

namespace MikuPanBake
{

bool BakeTextures(const Source &source, const Options &options, Sink *sink,
                  Stats *stats, std::string *error)
{
    (void)source;
    (void)options;
    (void)sink;
    if (stats)
        *stats = Stats{};
    if (error)
    {
        *error = "On-device texture baking is disabled on PS Vita. "
                 "Bake the matching texture pack on PC and copy it to ux0:data/MikuPan/.";
    }
    return false;
}

} // namespace MikuPanBake

MIKUPAN_NAMESPACE_END
