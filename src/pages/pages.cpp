#include "pages/pages.h"

#include "ui/icons.h"

namespace tpdm::pages
{
    void Add()
    {
        // Before the pages and not in the kit's art step, so a row can take an item's icon when it's made.
        ui::icons::Load();
        AddPlayer();
        AddCar();
        AddTeleport();
        AddWorld();
        AddItems();
    }
}
