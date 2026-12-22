#pragma once

#include "tpdm.h"
#include "xt/features/catalog.h"

// The car page's Looks tab: paint and decals for the whole body or one part, and every cosmetic slot, like the
// antenna, the bobblehead and the stickers.
namespace tpdm::pages::looks
{
    // Before the first frame.
    void AddTab(catalog::Page& page);
}
