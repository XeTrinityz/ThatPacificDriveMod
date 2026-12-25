#pragma once

#include "tpdm.h"
#include "xt/features/catalog.h"

// The teleport page's Route tab: travel between maps, like heading home, a gateway out, and the route map's reveals and
// routes.
namespace tpdm::pages::route
{
    // Before the first frame.
    void AddTab(catalog::Page& page);
}
