#include "pages/stations.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <windows.h>

#include "core/engine.h"
#include "core/gamethread.h"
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
        using Icon = ui::icons::Icon;

        // Every garage station is an item fitted to one of the garage's slots, shown as one of these.
        constexpr const char* StationClass = "BP_BaseGarageUpgrade_AttachmentManifestation_C";
        // The framed posters and photos on the walls. They're stations too, but nothing to go to.
        constexpr const char* Posters = "BP_Garage_Cosmetic_FramedMount_C";

        // One kind of station as last read, the nearest of it when there are a few, like the parts lockers.
        struct Station
        {
            engine::Weak actor;
            std::string name;
            float metres = -1;
        };

        std::mutex lock;
        std::vector<Station> latest;
        uint64_t version = 0;
        // When the menu last listed the tab. Looking stops a second after it stops.
        std::atomic<uint64_t> askedAt = 0;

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

        // Game thread, while the menu is open.
        void Watch()
        {
            static world::Finder finder{{StationClass}};
            static uint64_t nextRead = 0;
            const uint64_t now = GetTickCount64();
            if (now - askedAt > 1000)
                return;
            finder.Step();
            if (now < nextRead)
                return;
            nextRead = now + 1000;

            const auto player = game::Player();
            const auto you = player ? travel::LocationOf(player) : std::nullopt;
            std::map<std::string, Station> nearest;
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
                if (kept.metres < 0 || metres < kept.metres)
                    kept = {found.actor, std::move(name), metres};
            }
            std::vector<Station> stations;
            for (auto& [name, station] : nearest)
                stations.push_back(std::move(station));

            std::scoped_lock guard(lock);
            latest = std::move(stations);
            ++version;
        }

        // A station's row, made the first time it shows. Kept for as long as the menu runs, since it may still hold
        // it. Render thread.
        struct Row
        {
            std::shared_ptr<Station> station = std::make_shared<Station>();
            std::unique_ptr<Button> button;
        };
        std::map<std::string, Row> rows;
        std::vector<catalog::Section> sections;
        uint64_t built = 0;

        // The name as an id key, like Mobile Workbench to mobile_workbench.
        std::string Key(const std::string& name)
        {
            std::string key;
            for (const char c : name)
                if (std::isalnum(static_cast<unsigned char>(c)))
                    key += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                else if (!key.empty() && key.back() != '_')
                    key += '_';
            while (!key.empty() && key.back() == '_')
                key.pop_back();
            return key;
        }

        Row& NewRow(const std::string& name)
        {
            auto& made = rows[name];
            const auto station = made.station;
            const auto missing = NewMissing();
            made.button = std::make_unique<Button>("teleport.garage." + Key(name), name, "Takes you to it.", [station, missing] {
                gamethread::Post([actor = station->actor, name = station->name, missing] {
                    if (const auto target = actor.Get())
                        GoToActor(missing, target, name);
                });
            });
            made.button->block = NeedsGame(missing);
            made.button->icon = Icon::Garage;
            made.button->value = [station] { return Distance(station->metres); };
            return made;
        }

        // Render thread.
        const std::vector<catalog::Section>& Sections()
        {
            askedAt = GetTickCount64();
            std::vector<Station> stations;
            {
                std::scoped_lock guard(lock);
                if (version == built)
                    return sections;
                built = version;
                stations = latest;
            }
            sections.clear();
            if (stations.empty())
                return sections;
            sections.push_back(NewSection("Garage", nullptr, {}));
            for (const auto& read : stations)
            {
                auto& made = rows.contains(read.name) ? rows[read.name] : NewRow(read.name);
                *made.station = read;
                sections.back().rows.push_back(made.button.get());
            }
            return sections;
        }
    }

    void Add(catalog::Tab& tab)
    {
        tab.more = &Sections;
        ticker::WhileMenuOpen(&Watch);
    }
}
