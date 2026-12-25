#pragma once

#include "tpdm.h"
#include "xt/features/catalog.h"

// The car page's Handling tab: engine power, top speed, grip, steering, brakes and suspension, each as a share of how
// the car drives in the game.
namespace tpdm::pages::handling
{
    // Before the first frame.
    void AddTab(catalog::Page& page);
}
