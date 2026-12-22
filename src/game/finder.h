#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "core/engine.h"
#include "core/ue.h"
#include "tpdm.h"

namespace tpdm::world
{
    // Live actors of some classes or their children, for sources that mark things in the world. Game thread.
    // Each Step looks through a slice of every object, and a new look starts two seconds after the last one
    // ended, so a frame never stalls on the whole list.
    class Finder
    {
    public:
        struct Found
        {
            engine::Weak actor;
            // Which of the class names it matched.
            size_t kind = 0;
            // Where it was when found. Fine for things that don't move.
            ue::FVector at;
        };

        // Scene components can be found too, with K2_GetComponentLocation as `locate`.
        explicit Finder(std::vector<std::string> classNames, std::string locate = "K2_GetActorLocation");

        void Step();
        // What the last finished look found.
        const std::vector<Found>& Actors() const;

    private:
        // The kind a class counts as, or -1: the nearest of it and its parents named in the list. Matched by name, so
        // classes a map loads late need no lookup. Remembered until the world changes.
        int KindOf(ue::UClass* type);

        std::vector<std::string> classNames;
        std::string locate;
        std::unordered_map<ue::UClass*, int> kinds;
        const ue::UObject* world = nullptr;
        std::vector<Found> found;
        std::vector<Found> next;
        int32_t index = -1;
        unsigned long long nextLook = 0;
    };
}
