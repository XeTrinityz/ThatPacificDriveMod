#pragma once

namespace xt
{
    class Feature;
}

// The mod's part of start, stop and each tick. The kit does the rest.
namespace tpdm::start
{
    // On the kit's start thread once the menu is up. Finds the engine and puts in the game-thread hook. The menu
    // doesn't need either, so when a patch breaks the scans it still opens and the rows that need the game lock.
    void Start();
    // At unload, after every feature is put back.
    void Stop();

    // Game thread, once per frame. The free camera and the markers follow every frame.
    void Frame();
    // Game thread, each tick before the features. Finds the game's objects again when one is gone.
    void Refresh(bool wanted);
    // Game thread, after a feature's own restore. Puts back the fields the tracker held for it.
    void Stopped(const xt::Feature* feature);
    // Game thread, about once a second. Forgets tracked fields whose object is gone.
    void Second();
}
