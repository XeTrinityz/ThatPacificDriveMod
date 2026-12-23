#include "pages/pages.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include <windows.h>

#include "core/engine.h"
#include "game/finder.h"
#include "game/freecam.h"
#include "game/travel.h"
#include "game/world.h"
#include "pages/common.h"
#include "pages/route.h"
#include "pages/spots.h"
#include "pages/stations.h"
#include "tpdm.h"
#include "xt/core/log.h"
#include "xt/features/browser.h"
#include "xt/features/catalog.h"
#include "xt/features/ticker.h"
#include "xt/ui/markers.h"

namespace tpdm::pages
{
    namespace
    {
        using ui::icons::Icon;
        using xt::Browser;
        namespace browse = xt::browse;

        // A kind of place you can go to. One with a flag only counts while the flag reads `wanted`.
        struct Place
        {
            const char* id;
            const char* label;
            const char* help;
            const char* className;
            Icon icon;
            const char* flagClass = nullptr;
            const char* flag = nullptr;
            bool wanted = false;
            // Built for the car to drive into, so the car goes right in.
            bool driveIn = false;
        };

        enum Kind : size_t
        {
            Anchor,
            Exit,
            Gateway,
            Stop,
            Heart,
            Pacemaker,
            Trader,
            Gas,
            Bench,
            Transmuter,
            Dumpster,
            Vending,
            Chest,
            Box,
            Kinds,
        };

        // In the order of Kind. An actor counts as the nearest of its classes in the list, so a trader isn't also a
        // station.
        const Place Places[] = {
            {"teleport.zone.anchor", "Anchor", "The nearest anchor still out there.", "BP_Spawn_Anchor_Base_01_C",
                Icon::Anchor, "BP_Spawn_Anchor_Base_01_C", "AnchorRemoved", false},
            {"teleport.zone.exit", "Exit", "The nearest open road out.", "BP_LevelTransition_EnterExit_C", Icon::Exit,
                "BP_LevelTransition_EnterExit_C", "ExitActive", true},
            {"teleport.zone.gateway", "Gateway", "The nearest open gateway.", "BP_LevelTransition_ExitPortal_C",
                Icon::Gateway, "BP_LevelTransition_ExitPortal_C", "DataBlock_IsActive", true},
            {"teleport.boons.stop", "Service Stop", "A repair, charge or full service stop.", "BP_Boon_Shelter_Base_C",
                Icon::Stop, nullptr, nullptr, false, true},
            {"teleport.boons.heart", "Beating Heart", "The nearest healing boon.", "BP_Boon_Healer_C", Icon::Healer},
            {"teleport.boons.pacemaker", "Pacemaker", "The nearest charging boon.", "BP_Boon_Charging_C", Icon::Charger},
            {"teleport.stations.trader", "Trader", "The nearest Zone trader.", "BP_ZoneTrader_C", Icon::Trader},
            {"teleport.stations.gas", "Gas Pumps", "The nearest pumps to fill up at.", "BP_WorldStation_GasIsland_C",
                Icon::GasPump},
            {"teleport.stations.bench", "Crafting Bench", "The nearest roadside crafting bench.",
                "BP_WorldStation_CraftingBench_C", Icon::Craft},
            {"teleport.stations.transmuter", "Transmuter", "The nearest resource converter.",
                "BP_Spawn_Resource_Converter_Small_C", Icon::Scrap},
            {"teleport.stations.dumpster", "Friendly Dumpster", "The nearest friendly dumpster.",
                "BP_WorldStation_FriendlyDumpster_C", Icon::Dumpster},
            {"teleport.stations.vending", "Vending Machine", "The nearest decoration vending machine.",
                "BP_WorldStation_DecoVend_C", Icon::Brush},
            {"teleport.loot.chest", "Storm Chest", "The nearest unopened storm chest.", "BP_Lootable_StormChest_C",
                Icon::StormChest, "BP_Lootable_Base_C", "DataBlock_WasOpened", false},
            {"teleport.loot.box", "Mystery Box", "The nearest mystery box.", "BP_WorldItem_MysteryBox_C", Icon::Star},
        };
        static_assert(std::size(Places) == Kinds);

        // A kind of place found by the icon the map draws for it. Only icons the map shows count, so a cluster of
        // cabins is one place, like on the map.
        struct Landmark
        {
            const char* id;
            const char* label;
            const char* help;
            // The map icon's texture.
            const char* texture;
            Icon icon;
            // You land outside it, not at its middle.
            bool building = true;
        };

        constexpr const char* Outside = "Puts you outside the nearest one.";

        enum Mark : size_t
        {
            Cabin,
            House,
            SwampHouse,
            Barn,
            Town,
            Building,
            Trailer,
            Tower,
            Radio,
            Power,
            GasStation,
            TrainCar,
            Tape,
            Marks,
        };

        // In the order of Mark.
        const Landmark Landmarks[] = {
            {"teleport.buildings.cabin", "Cabin", Outside, "BUILDING-Small-Cabin", Icon::Cabin},
            {"teleport.buildings.house", "House", Outside, "BUILDING-Generic-House", Icon::House},
            {"teleport.buildings.swamphouse", "Swamp House", Outside, "BUILDING-Swamp-House", Icon::SwampHouse},
            {"teleport.buildings.barn", "Barn", Outside, "BUILDING-barn", Icon::Barn},
            {"teleport.buildings.town", "Town Building", Outside, "BUILDING-Town-Building", Icon::TownBuilding},
            {"teleport.buildings.building", "Building", Outside, "BUILDING-Generic", Icon::Building},
            {"teleport.buildings.trailer", "Research Trailer", Outside, "BUILDING-Research-Trailer", Icon::Trailer},
            {"teleport.buildings.tower", "Observation Tower", Outside, "BUILDING-Observation-Tower", Icon::Tower},
            {"teleport.buildings.radio", "Radio Station", Outside, "BUILDING-Radio-Station", Icon::RadioStation},
            {"teleport.buildings.power", "Power Station", Outside, "BUILDING-Swamp-Power-Station", Icon::PowerStation},
            {"teleport.buildings.gas", "Gas Station", Outside, "BUILDING-Gas-Station", Icon::GasStation},
            {"teleport.buildings.train", "Train Car", Outside, "BUILDING-Train-Car", Icon::TrainCar},
            {"teleport.loot.tape", "Tape", "The nearest tape on the map.", "Map-Tape", Icon::MapTape, false},
        };
        static_assert(std::size(Landmarks) == Marks);

        // How far short of a place or of what the crosshair hits you land, so you don't land in it. The car needs
        // more room, and more again beside a place. A building's icon sits in its middle, so you stop well short.
        constexpr float FootGap = 150.0f;
        constexpr float CarAimGap = 400.0f;
        constexpr float CarGap = 1000.0f;
        constexpr float BuildingFootGap = 1200.0f;
        constexpr float BuildingCarGap = 2000.0f;
        // How far above the landing spot the ground is looked for. Enough for a hill, short of most roofs.
        constexpr float Above = 300.0f;
        // The game takes its pin away once the camera is this close to it along the ground.
        constexpr float PinReach = 1000.0f;

        // A spot of ground, and the map it's in.
        struct Spot
        {
            ue::FVector ground;
            const ue::UObject* world = nullptr;
        };

        std::vector<std::string> ClassNames()
        {
            std::vector<std::string> names;
            for (const auto& place : Places)
                names.emplace_back(place.className);
            return names;
        }

        // What the page knows of the world. The distances are for the rows on the render thread: metres along the
        // ground, or below 0 when there's nothing there. The rest is only used on the game thread.
        struct Scan
        {
            world::Finder finder{ClassNames()};
            world::Finder icons{{"MapIconComponent"}, "K2_GetComponentLocation"};
            // To the nearest of each place.
            std::array<std::atomic<float>, Kinds> metres;
            std::array<std::atomic<float>, Marks> marks;
            // Which landmark each map icon texture is, or -1, for the world in `textureWorld`.
            std::unordered_map<const ue::UObject*, int> landmarkOf;
            const ue::UObject* textureWorld = nullptr;
            std::atomic<float> pin{-1.0f};
            std::atomic<float> aim{-1.0f};
            std::atomic<float> back{-1.0f};
            // Where you were before the last teleport.
            Spot backSpot;

            Scan()
            {
                for (auto& each : metres)
                    each = -1;
                for (auto& each : marks)
                    each = -1;
            }

            // The map you're in, by its level's name, and where you are in it. For the saved spots' rows.
            void SetPlace(std::string level, std::optional<ue::FVector> at)
            {
                std::scoped_lock guard(placeLock);
                map = std::move(level);
                you = at;
            }

            std::string Map() const
            {
                std::scoped_lock guard(placeLock);
                return map;
            }

            std::optional<ue::FVector> You() const
            {
                std::scoped_lock guard(placeLock);
                return you;
            }

        private:
            mutable std::mutex placeLock;
            std::string map;
            std::optional<ue::FVector> you;
        };

        // Shared with the camera row, which the player page makes before this page.
        Scan& Shared()
        {
            static Scan scan;
            return scan;
        }

        float Degrees(float radians)
        {
            return radians * 180.0f / std::numbers::pi_v<float>;
        }

        // The actor while it's there and still counts. A game version without the flag counts them all.
        ue::UObject* Live(const world::Finder::Found& found)
        {
            const auto actor = found.actor.Get();
            const auto& place = Places[found.kind];
            if (!actor || !place.flag)
                return actor;
            const auto offset = reflect::Offset(place.flagClass, place.flag);
            return !offset || ue::Read<bool>(actor, static_cast<size_t>(*offset)) == place.wanted ? actor : nullptr;
        }

        // The nearest place of each kind, and how far it is along the ground, in one pass. Uses where the finder last
        // saw them.
        std::array<std::pair<ue::UObject*, float>, Kinds> NearestOfEach(const world::Finder& finder, const ue::FVector& you)
        {
            std::array<std::pair<ue::UObject*, float>, Kinds> best{};
            for (const auto& found : finder.Actors())
            {
                auto& nearest = best[found.kind];
                const float distance = travel::Along(found.at, you);
                if (nearest.first && distance >= nearest.second)
                    continue;
                if (const auto actor = Live(found))
                    nearest = {actor, distance};
            }
            return best;
        }

        // Which landmark a map icon is, by its texture, or -1. Remembered per texture until the world changes.
        int LandmarkOf(Scan& scan, const ue::UObject* icon)
        {
            const auto texture = game::Read<ue::UObject*>(icon, "MapIconComponent", "IconTexture");
            if (!texture || !*texture)
                return -1;
            const auto [it, added] = scan.landmarkOf.try_emplace(*texture, -1);
            if (added)
                for (size_t mark = 0; mark < Marks; ++mark)
                    if (engine::NameEquals(ue::NameOf(*texture), Landmarks[mark].texture))
                        it->second = static_cast<int>(mark);
            return it->second;
        }

        struct Seen
        {
            ue::UObject* icon = nullptr;
            ue::FVector at;
            float distance = 0;
        };

        // The nearest shown map icon of each landmark, in one pass.
        std::array<Seen, Marks> NearestLandmarks(Scan& scan, const ue::FVector& you)
        {
            std::array<Seen, Marks> best{};
            for (const auto& found : scan.icons.Actors())
            {
                const auto icon = found.actor.Get();
                const int mark = icon ? LandmarkOf(scan, icon) : -1;
                if (mark < 0)
                    continue;
                auto& nearest = best[static_cast<size_t>(mark)];
                const float distance = travel::Along(found.at, you);
                if (nearest.icon && distance >= nearest.distance)
                    continue;
                if (Ask(icon, "IsIconVisible", "ReturnValue").value_or(false))
                    nearest = {icon, found.at, distance};
            }
            return best;
        }

        struct Aimed
        {
            ue::FVector hit;
            ue::FVector forward;
        };

        // What the crosshair is on, through you and your car.
        std::optional<Aimed> Aim(ue::UObject* player)
        {
            const auto view = world::Camera();
            if (!view)
                return std::nullopt;
            const auto forward = travel::Forward(view->rotation);
            const auto& from = view->location;
            const ue::FVector to{from.X + forward.X * travel::GroundReach, from.Y + forward.Y * travel::GroundReach,
                from.Z + forward.Z * travel::GroundReach};
            const auto hit = travel::Trace(player, from, to, game::Car());
            if (!hit)
                return std::nullopt;
            return Aimed{*hit, forward};
        }

        // The ground under you, or under the car with you in it.
        Spot GroundHere(ue::UObject* player, const ue::FVector& at)
        {
            return {travel::GroundUnder(player, at, 0.0f, game::Car()).value_or(at), engine::World()};
        }

        // The level loaded, like Wilderness_Forest_07. The world is named after it, and it's the same every time the
        // game picks that map. Game thread.
        std::string MapName()
        {
            const auto world = engine::World();
            return world ? engine::Name(world) : std::string{};
        }

        // Game thread, while the menu is open. The places are only looked for while the list of them is on screen.
        void Look(Scan& scan, bool listed)
        {
            const auto player = game::Player();
            const auto you = player ? travel::LocationOf(player) : std::nullopt;
            scan.SetPlace(you ? MapName() : std::string{}, you);
            if (!you)
            {
                for (auto& each : scan.metres)
                    each = -1;
                for (auto& each : scan.marks)
                    each = -1;
                scan.pin = scan.aim = scan.back = -1;
                return;
            }
            const auto metres = [&you](const std::optional<ue::FVector>& at) { return at ? travel::Along(*at, *you) / 100.0f : -1.0f; };
            const auto pin = game::Waypoint();
            scan.pin = metres(pin ? travel::LocationOf(pin) : std::nullopt);
            const auto aim = Aim(player);
            scan.aim = metres(aim ? std::optional(aim->hit) : std::nullopt);
            scan.back = metres(scan.backSpot.world == engine::World() ? std::optional(scan.backSpot.ground) : std::nullopt);
            if (!listed)
                return;

            // The game holds over a million objects, so a few slices a tick keep a look to about a second.
            for (int slice = 0; slice < 3; ++slice)
            {
                scan.finder.Step();
                scan.icons.Step();
            }
            const auto places = NearestOfEach(scan.finder, *you);
            for (size_t kind = 0; kind < Kinds; ++kind)
                scan.metres[kind] = places[kind].first ? places[kind].second / 100.0f : -1.0f;
            if (const auto world = engine::World(); world != scan.textureWorld)
            {
                scan.textureWorld = world;
                scan.landmarkOf.clear();
            }
            const auto landmarks = NearestLandmarks(scan, *you);
            for (size_t mark = 0; mark < Marks; ++mark)
                scan.marks[mark] = landmarks[mark].icon ? landmarks[mark].distance / 100.0f : -1.0f;
        }

        // You and where you are, at the start of a teleport.
        struct Traveller
        {
            ue::UObject* player;
            ue::FVector at;
            bool inCar;
        };

        std::optional<Traveller> Start(const Missing& missing)
        {
            const auto player = game::Player();
            const auto at = player ? travel::LocationOf(player) : std::nullopt;
            if (!at)
                return std::nullopt;
            const auto inCar = Ask(player, "IsCharacterAttached", "Attached");
            if (!inCar)
            {
                *missing = true;
                return std::nullopt;
            }
            return Traveller{player, *at, *inCar};
        }

        // Takes you, or the car with you in it, onto the first spot of ground with room. The car faces `yaw`, or the
        // way it was, and takes the first spot.
        void Arrive(const Missing& missing, const Traveller& you, const std::vector<ue::FVector>& grounds,
            std::optional<float> yaw = std::nullopt)
        {
            if (grounds.empty())
                return;
            Shared().backSpot = GroundHere(you.player, you.at);
            if (you.inCar)
            {
                const auto& ground = grounds.front();
                if (!travel::MoveCar({ground.X, ground.Y, ground.Z + travel::CarDrop}, yaw))
                    *missing = true;
                return;
            }
            for (const auto& ground : grounds)
            {
                const auto moved = travel::StandOn(you.player, ground);
                if (!moved)
                {
                    *missing = true;
                    return;
                }
                if (*moved)
                    return;
            }
            Alert(L"No room to stand there");
        }

        void Arrive(const Missing& missing, const Traveller& you, const ue::FVector& ground,
            std::optional<float> yaw = std::nullopt)
        {
            Arrive(missing, you, std::vector{ground}, yaw);
        }

        // You land `gap` short of a place on the side you came from, or in the car the car parks there facing it. The
        // walled off spots go last, or with `walledOut` aren't used at all.
        void GoNear(const Missing& missing, const Traveller& you, const ue::FVector& at, ue::UObject* ignore, float gap,
            std::string_view label, float distance, bool walledOut = false)
        {
            const float away = std::atan2(you.at.Y - at.Y, you.at.X - at.X);
            auto [grounds, walledOff] = travel::SpotsAround(you.player, at, ignore, gap, away, you.inCar || gap <= 0, Above);
            if (!walledOut)
                grounds.insert(grounds.end(), walledOff.begin(), walledOff.end());
            if (grounds.empty())
            {
                log::Info("no open spot by the {}", label);
                Alert(L"No room near it");
                return;
            }
            log::Info("going to the {} {:.0f} m away, ground at {:.0f}", label, distance / 100, grounds.front().Z);
            Arrive(missing, you, grounds, Degrees(away + std::numbers::pi_v<float>));
        }

        void GoTo(const Missing& missing, size_t kind)
        {
            const auto you = Start(missing);
            if (!you)
                return;
            const auto [target, distance] = NearestOfEach(Shared().finder, you->at)[kind];
            const auto at = target ? travel::LocationOf(target) : std::nullopt;
            if (!at)
                return;
            const auto& place = Places[kind];
            GoNear(missing, *you, *at, target, you->inCar ? (place.driveIn ? 0.0f : CarGap) : FootGap, place.label, distance);
        }

        void GoToLandmark(const Missing& missing, size_t mark)
        {
            const auto you = Start(missing);
            const auto seen = you ? NearestLandmarks(Shared(), you->at)[mark] : Seen{};
            if (!seen.icon)
                return;
            ue::UObject* owner = game::Return<ue::UObject*>(seen.icon, "GetOwner").value_or(nullptr);
            const auto& landmark = Landmarks[mark];
            const float gap = landmark.building ? (you->inCar ? BuildingCarGap : BuildingFootGap) : (you->inCar ? CarGap : FootGap);
            GoNear(missing, *you, seen.at, owner, gap, landmark.label, seen.distance);
        }

        // Just short of what the crosshair is on, so a wall leaves you in front of it. The car faces where you look.
        void GoToAim(const Missing& missing)
        {
            const auto you = Start(missing);
            const auto aim = you ? Aim(you->player) : std::nullopt;
            if (!aim)
                return;
            const float flat = std::max(std::hypot(aim->forward.X, aim->forward.Y), 0.01f);
            const float gap = (you->inCar ? CarAimGap : FootGap) / flat;
            const ue::FVector spot{aim->hit.X - aim->forward.X * gap, aim->hit.Y - aim->forward.Y * gap, aim->hit.Z};
            const auto ground = travel::GroundUnder(you->player, spot, Above, game::Car());
            Arrive(missing, *you, ground.value_or(aim->hit), Degrees(std::atan2(aim->forward.Y, aim->forward.X)));
        }

        // The game's own teleport to the pin drops you from high up, so this puts you on the ground under it.
        void GoToPin(const Missing& missing)
        {
            const auto pin = game::Waypoint();
            const auto you = pin ? Start(missing) : std::nullopt;
            const auto at = you ? travel::LocationOf(pin) : std::nullopt;
            if (!at)
                return;
            const auto ground = travel::GroundUnder(you->player, *at);
            log::Info("map pin at height {:.0f}, ground under it {}", at->Z, ground ? std::format("at {:.0f}", ground->Z) : "not found");
            if (ground)
                Arrive(missing, *you, *ground);
            // Nothing to stand on, so the game's own teleport is the best there is. The car has none.
            else if (!you->inCar)
                Run(missing, &game::Waypoint, "DbgActEvt_Teleport to Pin_Execute");
        }

        // Only within the map it was taken in.
        void GoToSpot(const Missing& missing, const Spot& spot)
        {
            const auto you = Start(missing);
            if (you && spot.world == engine::World())
                Arrive(missing, *you, spot.ground);
        }

        // The game keeps one pin, so an old one moves.
        void PinAtAim(const Missing& missing)
        {
            const auto player = game::Player();
            const auto aim = player ? Aim(player) : std::nullopt;
            if (!aim)
                return;
            if (const auto pin = engine::FindInstance("BP_WaypointActor_C"))
            {
                if (!game::Call(pin, "K2_SetActorLocation", [&aim](game::Params& params) {
                        return params.Set("NewLocation", aim->hit) && params.Set<bool>("bTeleport", true);
                    }))
                    *missing = true;
            }
            else if (!game::Spawn(player, "BP_WaypointActor_C", travel::Turned(0.0f, aim->hit)))
                *missing = true;
        }

        // A button that runs `go` on the game thread.
        Button* GoButton(const char* id, const char* label, const char* help, void (*go)(const Missing&), Icon icon)
        {
            auto* row = PostButton(id, label, help, &game::HasPlayer, go);
            row->icon = icon;
            return row;
        }

        // Locked with `why` while `metres` reads nothing there.
        std::function<std::string()> NeedsDistance(std::function<std::string()> needs, const std::atomic<float>& metres,
            const char* why)
        {
            return Also(std::move(needs), [&metres, why] { return metres < 0 ? why : std::string{}; });
        }

        // Marks open roads out, gateways and anchors still out there while their toggles are on. The finder's classes
        // follow Kind, then every other transition, which counts as a road out too.
        void MarkPlaces(Toggle* exits, Toggle* anchors)
        {
            auto finder = std::make_shared<world::Finder>(std::vector<std::string>{"BP_Spawn_Anchor_Base_01_C",
                "BP_LevelTransition_EnterExit_C", "BP_LevelTransition_ExitPortal_C", "BP_LevelTransition_Base_C"});
            world::AddSource([exits, anchors] { return exits->On() || anchors->On(); },
                [exits, anchors, finder](std::vector<world::Marker>& markers) {
                    finder->Step();
                    for (const auto& found : finder->Actors())
                    {
                        const auto actor = found.actor.Get();
                        if (!actor)
                            continue;
                        if (found.kind == Anchor)
                        {
                            // Only looked up once an anchor exists, since the class isn't loaded before that.
                            static const auto removed = reflect::Offset("BP_Spawn_Anchor_Base_01_C", "AnchorRemoved");
                            if (anchors->On() && !(removed && ue::Read<bool>(actor, static_cast<size_t>(*removed))))
                                markers.push_back({found.at, "Anchor", "beacon"});
                        }
                        else if (exits->On())
                        {
                            // Only looked up once one exists, since the classes aren't loaded before that.
                            if (found.kind == Exit)
                            {
                                static const auto open = reflect::Offset("BP_LevelTransition_EnterExit_C", "ExitActive");
                                if (open && !ue::Read<bool>(actor, static_cast<size_t>(*open)))
                                    continue;
                            }
                            if (found.kind == Gateway)
                            {
                                static const auto open = reflect::Offset("BP_LevelTransition_ExitPortal_C", "DataBlock_IsActive");
                                if (open && !ue::Read<bool>(actor, static_cast<size_t>(*open)))
                                    continue;
                            }
                            const bool gateway = found.kind == Gateway;
                            markers.push_back({found.at, gateway ? "Gateway" : "Exit", gateway ? "zap" : "road"});
                        }
                    }
                });
        }

        // The Nearby tab's categories, in the order it lists them.
        enum Shelf : int
        {
            Ways,
            Loot,
            Stops,
            Buildings,
            Garage,
        };

        Shelf ShelfOf(size_t kind)
        {
            if (kind == Anchor || kind == Exit || kind == Gateway)
                return Ways;
            return kind == Chest || kind == Box ? Loot : Stops;
        }

        // An entry's key says what it is: a place kind from PlaceKey, a landmark from LandmarkKey or a garage station
        // from StationKey. None is 0, since the menu takes that for no entry.
        constexpr uint64_t PlaceKey = 1;
        constexpr uint64_t LandmarkKey = 100;
        constexpr uint64_t StationKey = 1000;
        static_assert(PlaceKey + Kinds <= LandmarkKey && LandmarkKey + Marks <= StationKey);

        // Set when a kind of place turns out to need a piece of the game this version doesn't have.
        std::array<Missing, Kinds> placeMissing;
        std::array<Missing, Marks> markMissing;
        Missing stationMissing;

        const Missing& MissingFor(uint64_t key)
        {
            if (key >= StationKey)
                return stationMissing;
            return key >= LandmarkKey ? markMissing[key - LandmarkKey] : placeMissing[key - PlaceKey];
        }

        Icon IconFor(uint64_t key)
        {
            if (key >= StationKey)
                return Icon::Garage;
            return key >= LandmarkKey ? Landmarks[key - LandmarkKey].icon : Places[key - PlaceKey].icon;
        }

        // Any thread. Every place this map has, from what the page last read.
        std::vector<browse::Entry> NearbyList()
        {
            std::vector<browse::Entry> list;
            const auto add = [&list](uint64_t key, std::string name, std::string detail, Shelf shelf, float metres) {
                browse::Entry entry;
                entry.key = key;
                entry.name = std::move(name);
                entry.detail = std::move(detail);
                entry.category = shelf;
                entry.values[0] = metres;
                list.push_back(std::move(entry));
            };
            auto& scan = Shared();
            for (size_t kind = 0; kind < Kinds; ++kind)
                if (const float metres = scan.metres[kind]; metres >= 0)
                    add(PlaceKey + kind, Places[kind].label, Places[kind].help, ShelfOf(kind), metres);
            for (size_t mark = 0; mark < Marks; ++mark)
                if (const float metres = scan.marks[mark]; metres >= 0)
                    add(LandmarkKey + mark, Landmarks[mark].label, Landmarks[mark].help, mark == Tape ? Loot : Buildings, metres);
            for (auto& station : stations::List())
                add(StationKey + station.id, std::move(station.name), "A station in the garage.", Garage, station.metres);
            return list;
        }

        // Game thread.
        void GoToEntry(uint64_t key)
        {
            const auto& missing = MissingFor(key);
            if (key >= StationKey)
                stations::Go(missing, key - StationKey);
            else if (key >= LandmarkKey)
                GoToLandmark(missing, key - LandmarkKey);
            else
                GoTo(missing, key - PlaceKey);
        }

        // The tab of every place this map has, nearest first, since each kind only shows while there is one.
        const Browser* AddNearby(catalog::Page& page)
        {
            for (auto& missing : placeMissing)
                missing = NewMissing();
            for (auto& missing : markMissing)
                missing = NewMissing();
            stationMissing = NewMissing();

            auto* places = catalog::Make<Browser>("teleport.nearby", "Nearby", "The nearest of each place in this map.");
            places->categories = {{"Anchors and Exits", "beacon", "amber"}, {"Loot", "crate", "emerald"},
                {"Stops and Stations", "fuel", "cyan"}, {"Buildings", "cabin", "purple"}, {"Garage", "wrench", "blue"}};
            places->columns = {{"Distance", " m", Distance}};
            places->primary = {"Go",
                [](const browse::Entry& entry, int) { return Heard([key = entry.key] { GoToEntry(key); }); }, 1, "",
                "Takes you, or your car, there."};
            places->lock = [](const browse::Entry& entry) {
                return *MissingFor(entry.key) ? std::string("Not available in this version") : std::string{};
            };
            places->art = [](uint64_t key, xt::ui::icons::Image& image) { return ui::icons::Art(IconFor(key), image); };
            catalog::AddBrowser(page, "Nearby", places);
            // Nearest first.
            places->sort->Pick(2);
            Lock(*places);

            stations::Start(places);
            ticker::WhileMenuOpen([places, next = uint64_t{0}]() mutable {
                const uint64_t now = GetTickCount64();
                if (!places->Listed() || now < next)
                    return;
                auto list = NearbyList();
                // Shown as soon as the first look finds something.
                next = list.empty() ? 0 : now + 1000;
                places->Set(std::move(list));
            });
            return places;
        }

        // The car faces the way it did when the spot was saved.
        void GoToSaved(const Missing& missing, const spots::SavedSpot& spot)
        {
            const auto you = Start(missing);
            if (you && spot.map == MapName())
                Arrive(missing, *you, spot.ground, spot.yaw);
        }

        spots::Here Here()
        {
            return {Shared().Map(), Shared().You()};
        }

        spots::Spots& SavedSpots()
        {
            static spots::Spots spots(&GoToSaved, &Here);
            return spots;
        }

        // Game thread.
        void SaveHere()
        {
            const auto player = game::Player();
            const auto at = player ? travel::LocationOf(player) : std::nullopt;
            if (at)
                SavedSpots().Add({{}, MapName(), GroundHere(player, *at).ground, travel::RotationOf(player).Yaw});
        }
    }

    void MoveToCamera(const Missing& missing)
    {
        const auto you = Start(missing);
        const auto at = you ? freecam::Location() : std::nullopt;
        if (!at)
            return;
        if (!you->inCar)
        {
            Shared().backSpot = GroundHere(you->player, you->at);
            const auto moved = travel::Teleport(you->player, *at);
            if (!moved)
                *missing = true;
            else if (!*moved)
                Alert(L"No room at the camera");
            return;
        }
        // Looked for from the camera down, so the car lands on the floor under it and not on a roof above.
        const auto car = game::Car();
        const auto ground = car ? travel::GroundUnder(car, *at, 0.0f) : std::nullopt;
        Arrive(missing, *you, ground.value_or(ue::FVector{at->X, at->Y, at->Z - travel::CarDrop}));
    }

    bool HasOpenSpot(ue::UObject* target)
    {
        const auto player = game::Player();
        const auto at = player && target ? travel::LocationOf(target) : std::nullopt;
        return at && !travel::SpotsAround(player, *at, target, FootGap, 0, false, Above, true).open.empty();
    }

    void GoToActor(const Missing& missing, ue::UObject* target, const std::string& label)
    {
        const auto you = Start(missing);
        const auto at = you ? travel::LocationOf(target) : std::nullopt;
        if (at)
            GoNear(missing, *you, *at, target, you->inCar ? CarGap : FootGap, label, travel::Along(you->at, *at), true);
    }

    void AddTeleport()
    {
        using namespace catalog;
        auto& page = AddPage("Teleport", "map-pin");
        page.icon = Icon::Gateway;
        auto& trips = AddTab(page, "Travel");
        const auto* nearby = AddNearby(page);
        auto& saved = AddTab(page, "Saved");
        auto& car = AddTab(page, "Car");
        route::AddTab(page);
        AddCarMoves(car);

        auto& scan = Shared();
        ticker::WhileMenuOpen([&scan, nearby] { Look(scan, nearby->Listed()); });
        SavedSpots().Load();
        saved.more = []() -> const std::vector<Section>& { return SavedSpots().Sections(); };

        auto* aim = GoButton("teleport.travel.crosshair", "Crosshair", "Takes you, or your car, where you look.",
            &GoToAim, Icon::Crosshair);
        aim->wait = NeedsDistance(aim->wait, scan.aim, "Nothing under the crosshair");
        aim->value = [&scan] { return Distance(scan.aim); };

        // Always shown, so it says how to get a pin. The map screen keeps one.
        auto* pin = GoButton("player.player.pin", "Map Pin", "Takes you, or your car, to the pin.", &GoToPin, Icon::Pin);
        pin->wait = Also(pin->wait, [] { return game::HasWaypoint() ? std::string{} : "Put a pin on the map first"; });
        pin->value = [&scan] { return Distance(scan.pin); };

        // Undoing goes back to where the undo started, so a second press undoes the undo.
        const auto backMissing = NewMissing();
        auto* back = JobButton("teleport.travel.back", "Undo Teleport", "Back to where you were before.",
            [backMissing] { PostJob([backMissing] { GoToSpot(backMissing, Spot(Shared().backSpot)); }); });
        Lock(*back, backMissing);
        back->hidden = [&scan] { return scan.back < 0; };
        back->value = [&scan] { return Distance(scan.back); };
        back->icon = Icon::TimeShift;

        auto* save = JobButton("teleport.saved.save", "Save This Spot", "Keeps where you stand, for good.",
            [] { PostJob(&SaveHere); });
        Lock(*save);
        save->icon = Icon::Save;

        // The game takes a pin away as soon as you're near it, so one at your feet wouldn't stay.
        auto* pinAim = GoButton("teleport.mark.pin", "Pin at Crosshair", "Puts your map pin where you look.", &PinAtAim,
            Icon::Pin);
        pinAim->wait = Also(NeedsDistance(pinAim->wait, scan.aim, "Nothing under the crosshair"),
            [&scan] { return scan.aim * 100 < PinReach ? "Aim further than 10 m away" : std::string{}; });

        // What the map screen does, without its sound.
        auto* clear = ActionButton("teleport.mark.clearpin", "Remove Map Pin", "Takes the pin off the map.", &game::Waypoint,
            &game::HasPlayer, "K2_DestroyActor");
        clear->hidden = [] { return !game::HasWaypoint(); };
        clear->icon = Icon::Deny;

        auto* exits = Make<Toggle>("world.markers.exits", "Mark Exits", "Marks roads out and gateways.");
        auto* anchors = Make<Toggle>("world.markers.anchors", "Mark Anchors", "Marks every anchor still out there.");
        exits->block = anchors->block = NeedsGame();
        exits->icon = Icon::Exit;
        anchors->icon = Icon::Anchor;
        MarkPlaces(exits, anchors);

        Add(trips, "Go To", {aim, pin, back}).Look("crosshair", "blue");
        Add(trips, "Map Pin", {pinAim, clear}).Look("map-pin", "rose");
        Add(saved, "This Spot", {save}).Look("bookmark", "emerald");
        Add(trips, "Markers", {exits, anchors}).Look("eye", "amber");
        xt::markers::AddRows(trips, "world.markers.look").heading = "Marker Look";
    }
}
