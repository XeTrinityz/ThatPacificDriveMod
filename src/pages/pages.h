#pragma once

#include "tpdm.h"
#include "xt/features/catalog.h"

// Each page adds its tabs and rows to the catalog once, before the first frame.
namespace tpdm::pages
{
    // Every page, in the order the menu shows them. The kit adds Settings after them.
    void Add();

    void AddPlayer();
    void AddCar();
    void AddTeleport();
    void AddWorld();
    void AddItems();

    // The mod's own cards and tabs on the kit's Settings page.
    void AddSettings(catalog::Page& page);
}
