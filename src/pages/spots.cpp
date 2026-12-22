#include "pages/spots.h"

#include <algorithm>
#include <format>

#include "game/travel.h"
#include "tpdm.h"
#include "xt/core/log.h"
#include "xt/core/tomlfile.h"

namespace tpdm::pages::spots
{
    namespace
    {
        using ui::icons::Icon;

        // The level's name as a heading, like Wilderness Forest 07.
        std::string MapTitle(std::string_view map)
        {
            std::string title(map.starts_with("RB_") ? map.substr(3) : map);
            std::ranges::replace(title, '_', ' ');
            return title;
        }
    }

    Spots::Spots(void (*goTo)(const Missing&, const SavedSpot&), Here (*whereNow)())
        : go(goTo), where(whereNow)
    {
    }

    void Spots::Load()
    {
        auto root = tomlfile::Load("spots", "starting empty");
        if (!root)
            return;
        if (const auto list = (*root)["spot"].as_array())
            for (const auto& node : *list)
            {
                const auto table = node.as_table();
                const auto name = table ? (*table)["name"].value<std::string>() : std::nullopt;
                const auto map = table ? (*table)["map"].value<std::string>() : std::nullopt;
                const auto x = table ? (*table)["x"].value<double>() : std::nullopt;
                const auto y = table ? (*table)["y"].value<double>() : std::nullopt;
                const auto z = table ? (*table)["z"].value<double>() : std::nullopt;
                if (!name || !map || !x || !y || !z)
                {
                    log::Warn("spots: skipped one without a name, map or place");
                    continue;
                }
                const ue::FVector ground{static_cast<float>(*x), static_cast<float>(*y), static_cast<float>(*z)};
                Take({*name, *map, ground, static_cast<float>((*table)["yaw"].value_or(0.0))});
            }
        log::Info("spots: loaded {}", entries.size());
    }

    void Spots::Add(SavedSpot spot)
    {
        std::scoped_lock guard(lock);
        added.push_back(std::move(spot));
    }

    void Spots::Take(SavedSpot spot)
    {
        const uint64_t id = nextId++;
        const auto key = [id](std::string_view what) { return std::format("teleport.saved.{}{}", what, id); };
        auto& made = rows.emplace_back();
        const auto missing = NewMissing();
        made.go = std::make_unique<Button>(key("spot"), spot.name, "Takes you, or your car, back here.", [this, id, missing] {
            if (const auto entry = Find(id))
                gamethread::Post([go = go, missing, spot = entry->spot] { go(missing, spot); });
        });
        made.go->block = Also(NeedsGame(missing), [this, id]() -> std::string {
            const auto entry = Find(id);
            return entry && entry->spot.map != where().map ? "In another map" : std::string{};
        });
        made.go->value = [this, id]() -> std::string {
            const auto entry = Find(id);
            const auto here = where();
            if (!entry || !here.you || entry->spot.map != here.map)
                return {};
            return Distance(travel::Along(entry->spot.ground, *here.you) / 100.0f);
        };
        made.go->icon = Icon::Save;

        made.rename = std::make_unique<TextField>(key("rename"), "Rename", "Gives the spot a new name.",
            [this, id] {
                const auto entry = Find(id);
                return entry ? entry->spot.name : std::string{};
            },
            [this, id](std::string name) { Rename(id, std::move(name)); });
        made.up = std::make_unique<Button>(key("up"), "Move Up", "Earlier in its map's list.", [this, id] { Move(id, -1); });
        made.up->block = [this, id] { return Neighbour(id, -1) < 0 ? "Already first" : std::string{}; };
        made.down = std::make_unique<Button>(key("down"), "Move Down", "Later in its map's list.", [this, id] { Move(id, 1); });
        made.down->block = [this, id] { return Neighbour(id, 1) < 0 ? "Already last" : std::string{}; };
        made.remove = std::make_unique<Button>(key("delete"), "Delete", "Forgets the spot.", [this, id] { Remove(id); });
        made.remove->confirm = std::format("{} goes from your saved spots for good.", spot.name);
        made.go->options = {made.rename.get(), made.up.get(), made.down.get(), made.remove.get()};

        entries.push_back({id, std::move(spot), &made});
        stale = true;
    }

    Spots::Entry* Spots::Find(uint64_t id)
    {
        const auto it = std::ranges::find(entries, id, &Entry::id);
        return it == entries.end() ? nullptr : &*it;
    }

    int Spots::Neighbour(uint64_t id, int direction)
    {
        const auto entry = Find(id);
        if (!entry)
            return -1;
        const int at = static_cast<int>(entry - entries.data());
        for (int i = at + direction; i >= 0 && i < static_cast<int>(entries.size()); i += direction)
            if (entries[static_cast<size_t>(i)].spot.map == entry->spot.map)
                return i;
        return -1;
    }

    void Spots::Rename(uint64_t id, std::string name)
    {
        const auto entry = Find(id);
        if (!entry)
            return;
        entry->rows->go->SetLabel(name);
        entry->rows->remove->confirm = std::format("{} goes from your saved spots for good.", name);
        entry->spot.name = std::move(name);
        Write();
    }

    void Spots::Move(uint64_t id, int direction)
    {
        const auto entry = Find(id);
        const int other = Neighbour(id, direction);
        if (!entry || other < 0)
            return;
        std::swap(*entry, entries[static_cast<size_t>(other)]);
        stale = true;
        Write();
    }

    void Spots::Remove(uint64_t id)
    {
        if (std::erase_if(entries, [id](const Entry& entry) { return entry.id == id; }))
        {
            stale = true;
            Write();
        }
    }

    const std::vector<catalog::Section>& Spots::Sections()
    {
        std::vector<SavedSpot> taken;
        {
            std::scoped_lock guard(lock);
            taken.swap(added);
        }
        for (auto& spot : taken)
        {
            // The first "Spot N" its map doesn't have yet.
            for (int number = 1; spot.name.empty(); ++number)
            {
                auto name = std::format("Spot {}", number);
                if (std::ranges::none_of(entries, [&](const Entry& entry) { return entry.spot.map == spot.map && entry.spot.name == name; }))
                    spot.name = std::move(name);
            }
            log::Info("spots: saved {} in {}", spot.name, spot.map);
            Take(std::move(spot));
        }
        if (!taken.empty())
            Write();

        const auto here = where().map;
        if (!stale && here == builtFor)
            return sections;
        stale = false;
        builtFor = here;
        // This map first, then the rest by name.
        std::vector<std::string> maps;
        for (const auto& entry : entries)
            if (std::ranges::find(maps, entry.spot.map) == maps.end())
                maps.push_back(entry.spot.map);
        std::ranges::sort(maps, {}, [&here](const std::string& map) { return std::pair(map != here, MapTitle(map)); });
        sections.clear();
        for (const auto& map : maps)
        {
            auto& section = sections.emplace_back(NewSection(MapTitle(map), nullptr, {}));
            for (const auto& entry : entries)
                if (entry.spot.map == map)
                    section.rows.push_back(entry.rows->go.get());
        }
        return sections;
    }

    void Spots::Write() const
    {
        toml::array list;
        for (const auto& entry : entries)
        {
            const auto& spot = entry.spot;
            list.push_back(toml::table{{"name", spot.name}, {"map", spot.map}, {"x", static_cast<double>(spot.ground.X)},
                {"y", static_cast<double>(spot.ground.Y)}, {"z", static_cast<double>(spot.ground.Z)},
                {"yaw", static_cast<double>(spot.yaw)}});
        }
        tomlfile::Save("spots", toml::table{{"spot", std::move(list)}});
    }
}
