#pragma once

#include "tpdm.h"
#include "xt/features/catalog.h"

// The world page's Weather and Time tabs: the weather held at a preset or a mix of your own, and the clock.
namespace tpdm::pages::sky
{
    // Before the first frame.
    void AddWeatherTab(catalog::Page& page);
    void AddTimeTab(catalog::Page& page);
}
