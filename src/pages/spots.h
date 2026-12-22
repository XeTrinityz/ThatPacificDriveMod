#pragma once

#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "pages/common.h"
#include "tpdm.h"

// The Teleport page's saved spots and their rows, kept in spots.toml.
namespace tpdm::pages::spots
{
    // A spot the player saved. Kept in spots.toml, so it comes back whenever the game picks its map again.
    struct SavedSpot
    {
        std::string name;
        // The level's name, like Wilderness_Forest_07.
        std::string map;
        ue::FVector ground;
        float yaw = 0;
    };

    // Where you are, for the rows.
    struct Here
    {
        std::string map;
        std::optional<ue::FVector> you;
    };

    // The saved spots, in the player's order. The render thread owns them. A spot saved on the game thread waits
    // in `added` until the menu next lists the tab.
    class Spots
    {
    public:
        // `go` takes you to a spot on the game thread. `where` says where you are, on the render thread.
        Spots(void (*go)(const Missing&, const SavedSpot&), Here (*where)());
        // Before the first frame.
        void Load();
        // Game thread.
        void Add(SavedSpot spot);
        // One section per map, this map's first. Render thread.
        const std::vector<catalog::Section>& Sections();

    private:
        // A spot's row and its actions. Kept until the game closes, even after a delete, since the menu can still
        // hold them for a moment.
        struct Rows
        {
            std::unique_ptr<Button> go;
            std::unique_ptr<TextField> rename;
            std::unique_ptr<Button> up;
            std::unique_ptr<Button> down;
            std::unique_ptr<Button> remove;
        };

        struct Entry
        {
            uint64_t id;
            SavedSpot spot;
            Rows* rows;
        };

        void Take(SavedSpot spot);
        Entry* Find(uint64_t id);
        // The next spot in the same map, `direction` places on, or -1.
        int Neighbour(uint64_t id, int direction);
        void Rename(uint64_t id, std::string name);
        void Move(uint64_t id, int direction);
        void Remove(uint64_t id);
        void Write() const;

        std::vector<Entry> entries;
        std::deque<Rows> rows;
        uint64_t nextId = 1;
        std::mutex lock;
        std::vector<SavedSpot> added;
        std::vector<catalog::Section> sections;
        std::string builtFor;
        bool stale = true;
        void (*go)(const Missing&, const SavedSpot&);
        Here (*where)();
    };
}
