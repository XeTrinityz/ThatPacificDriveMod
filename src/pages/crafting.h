#pragma once

#include "tpdm.h"
#include "xt/features/feature.h"

// What Free Crafting changes at a bench. The game already lets you craft, so this fixes what its screens show: counts
// read ∞, and recipes draw in the normal colour in place of the red. Game thread.
namespace tpdm::pages::crafting
{
    // Every tick while Free Crafting is on.
    void Keep(const Feature* row);
    // Puts the screens back.
    void Drop();
}
