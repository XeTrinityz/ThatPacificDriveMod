#pragma once

#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "core/engine.h"
#include "core/ue.h"
#include "tpdm.h"

// The game's whiteboards of numbers keyed by gameplay tags. The tuning board holds values like
// WB.Tuning.Tools.Scrapper.MaxDamage, filled from its .tune files. Each map has a board of its own, where junction
// conditions put modifiers like WB.Modifiers.Car.FuelConsumeMultiplier. The game looks a value up every time it uses
// one, so a change here counts at once. Game thread only.
namespace tpdm::tuning
{
    // Values held at their original times one factor, with the originals kept so they can go back.
    struct Scaled
    {
        std::vector<std::pair<ue::FName, float>> originals;
        bool logged = false;
    };

    // Reads the originals the first time, then holds each tag at original * factor. Tags the game doesn't have are
    // left out.
    void Keep(Scaled& scaled, std::span<const wchar_t* const> tags, float factor);
    void Drop(Scaled& scaled);

    // One tag held on the current map's board, with what that map had so it can go back.
    struct MapHeld
    {
        std::optional<ue::FName> tag;
        engine::Weak board;
        bool existed = false;
        float original = 0;
        bool written = false;
    };

    // Holds the tag at `value`, again on every new map. A value a condition puts in while it's held is the one that
    // goes back.
    void KeepMapTag(MapHeld& held, const wchar_t* tag, float value);
    // Puts back the map's own value, or takes the tag off a map that didn't have it.
    void DropMapTag(MapHeld& held);

    // The run's own board, where the storm keeps how far instability has got. Found field by field like the map's.
    ue::UObject* RouteBoard();
    // A value on a board, without looking at the boards above it. Empty when it isn't there.
    std::optional<float> BoardFloat(ue::UObject* board, const wchar_t* tag);
    void SetBoardFloat(ue::UObject* board, const wchar_t* tag, float value);
}
