#pragma once

#include <string>
#include <utility>
#include <vector>

#include "core/ue.h"
#include "tpdm.h"
#include "xt/features/catalog.h"

// The Car page's Parts tab: a browser of every part under each slot it fits, with what's fitted there, and the builds.
namespace tpdm::pages::carparts
{
    // Before the first frame.
    void AddTab(catalog::Page& page);

    // Game thread. Takes every curable status effect off a part, like a flat or cracked glass. How many came off.
    int CureEffects(ue::UObject* part);

    // Render thread. The fitted parts that have health, by slot tag and slot name, as last read. Asking keeps the slots
    // being read while the menu is open, so a row that lists them stays current.
    std::vector<std::pair<ue::FName, std::string>> Repairable();

    // Game thread. Brings the part in one slot back to full health, cures it and pumps up a flat.
    void Repair(ue::FName tag);
}
