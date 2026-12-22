#pragma once

#include "tpdm.h"
#include "xt/features/catalog.h"

// The teleport page's Garage section: one row for each station fitted in the garage, like the workbench or the route
// planner, named and drawn the way the game shows its item.
namespace tpdm::pages::stations
{
    // Before the first frame. The section shows after the tab's own ones, while the garage is loaded.
    void Add(catalog::Tab& tab);
}
