#include <windows.h>

#include "pages/pages.h"
#include "start.h"
#include "ui/overlay.h"
#include "xt/entry.h"

XT_MOD({
    .game = "Pacific Drive",
    .version = MOD_VERSION,
    .download = "https://www.nexusmods.com/pacificdrive/mods/220",
    .pages = &tpdm::pages::Add,
    .settings = &tpdm::pages::AddSettings,
    .start = &tpdm::start::Start,
    .stop = &tpdm::start::Stop,
    .ticks = {
        .frame = &tpdm::start::Frame,
        .refresh = &tpdm::start::Refresh,
        .stopped = &tpdm::start::Stopped,
        .second = &tpdm::start::Second,
    },
    .overlay = &tpdm::ui::overlay::Frame,
});
