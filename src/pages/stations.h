#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "pages/common.h"
#include "tpdm.h"
#include "xt/features/browser.h"

// The garage's stations for the teleport page's Nearby tab: each station fitted in the garage, like the workbench or
// the route planner, named the way the game names its item.
namespace tpdm::pages::stations
{
    struct Station
    {
        // The same for a station's name for as long as the game runs.
        uint64_t id = 0;
        std::string name;
        float metres = -1;
    };

    // Before the first frame. Looks for them while the list they show in is on screen.
    void Start(const xt::Browser* shelf);

    // Any thread. The nearest of each station as last read.
    std::vector<Station> List();

    // Game thread. Takes you to one List gave.
    void Go(const Missing& missing, uint64_t id);
}
