#include "pages/stations.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <windows.h>

#include "core/engine.h"
#include "game/finder.h"
#include "game/game.h"
#include "game/inventory.h"
#include "game/travel.h"
#include "pages/common.h"
#include "tpdm.h"
#include "xt/features/ticker.h"

namespace tpdm::pages::stations
{
    namespace
    {
        // Every garage station is an item fitted to one of the garage's slots, shown as one of these.
        constexpr const char* StationClass = "BP_BaseGarageUpgrade_AttachmentManifestation_C";
        // The framed posters and photos on the walls. They're stations too, but nothing to go to.
        constexpr const char* Posters = "BP_Garage_Cosmetic_FramedMount_C";

        // One kind of station as last read, the nearest of it when there are a few, like the parts lockers.
        struct Found
        {
            engine::Weak actor;
            Station station;
        };

        std::mutex lock;
        std::vector<Found> latest;
        // Game thread. Each name's id is its place here.
        std::vector<std::string> names;

        // Game thread. Whether you could be put beside a station, worked out once since they stay put.
        bool Reachable(ue::UObject* actor)
        {
            static std::unordered_map<ue::UObject*, std::pair<engine::Weak, bool>> known;
            if (const auto found = known.find(actor); found != known.end() && found->second.first.Get() == actor)
                return found->second.second;
            const bool open = HasOpenSpot(actor);
            known[actor] = {engine::MakeWeak(actor), open};
            return open;
        }

        // Game thread, while the list is on screen.
        void Watch(const xt::Browser* shelf)
        {
            if (!shelf->Listed())
                return;
            static world::Finder finder{{StationClass}};
            static uint64_t nextRead = 0;
            const uint64_t now = GetTickCount64();
            finder.Step();
            if (now < nextRead)
                return;
            nextRead = now + 1000;

            const auto player = game::Player();
            const auto you = player ? travel::LocationOf(player) : std::nullopt;
            std::map<std::string, Found> nearest;
            for (const auto& found : you ? finder.Actors() : std::vector<world::Finder::Found>{})
            {
                const auto actor = found.actor.Get();
                if (!actor || engine::ClassIs(actor, Posters))
                    continue;
                const auto instance = game::Read<ue::UObject*>(actor, "ItemActorManifestation", "Instance");
                const auto kind = instance && *instance
                                      ? game::Read<ue::UObject*>(*instance, "ItemInstance", "Archetype").value_or(nullptr)
                                      : nullptr;
                auto name = kind ? inventory::Name(kind) : std::string{};
                if (name.empty() || !Reachable(actor))
                    continue;
                const float metres = travel::Along(found.at, *you) / 100.0f;
                auto& kept = nearest[name];
                if (kept.station.metres >= 0 && metres >= kept.station.metres)
                    continue;
                auto known = std::ranges::find(names, name);
                if (known == names.end())
                    known = names.insert(names.end(), name);
                kept = {found.actor, {static_cast<uint64_t>(known - names.begin()), std::move(name), metres}};
            }
            std::vector<Found> stations;
            for (auto& [name, station] : nearest)
                stations.push_back(std::move(station));

            std::scoped_lock guard(lock);
            latest = std::move(stations);
        }
    }

    void Start(const xt::Browser* shelf)
    {
        ticker::WhileMenuOpen([shelf] { Watch(shelf); });
    }

    std::vector<Station> List()
    {
        std::scoped_lock guard(lock);
        std::vector<Station> list;
        for (const auto& found : latest)
            list.push_back(found.station);
        return list;
    }

    void Go(const Missing& missing, uint64_t id)
    {
        engine::Weak actor;
        std::string name;
        {
            std::scoped_lock guard(lock);
            const auto found = std::ranges::find(latest, id, [](const Found& each) { return each.station.id; });
            if (found == latest.end())
                return;
            actor = found->actor;
            name = found->station.name;
        }
        if (const auto target = actor.Get())
            GoToActor(missing, target, name);
    }
}
