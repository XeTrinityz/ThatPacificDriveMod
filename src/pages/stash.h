#pragma once

#include "tpdm.h"
#include "xt/features/catalog.h"

// The Items page's Inventory tab: what's in your backpack, your hands, the trunk, the car and the lockers, read from the
// game once a second while the tab shows.
namespace tpdm::pages::stash
{
    // Before the first frame.
    void AddTab(catalog::Page& page);
}
