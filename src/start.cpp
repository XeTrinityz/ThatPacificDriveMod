#include "start.h"

#include <stop_token>

#include "core/engine.h"
#include "core/gamethread.h"
#include "features/track.h"
#include "game/freecam.h"
#include "game/game.h"
#include "game/world.h"
#include "pages/common.h"
#include "tpdm.h"

namespace tpdm::start
{
    void Start()
    {
        // The kit can't ask a start to give up, so the engine's own wait of 60 seconds is the limit.
        if (engine::Init(std::stop_token{}))
            gamethread::Init();
    }

    void Stop()
    {
        engine::RestoreNatives();
        gamethread::Shutdown();
    }

    void Frame()
    {
        // A job that faulted never got to hand its row back.
        pages::report::row = nullptr;
        freecam::Frame();
        world::Update();
    }

    void Refresh(bool wanted)
    {
        game::Refresh(wanted);
    }

    void Stopped(const xt::Feature* feature)
    {
        track::Restore(feature);
    }

    void Second()
    {
        track::Prune();
    }
}
