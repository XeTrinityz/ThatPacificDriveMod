#include "game/tuning.h"

#include <cmath>
#include <limits>
#include <optional>
#include <string>

#include "core/engine.h"
#include "game/game.h"
#include "tpdm.h"
#include "xt/core/log.h"

namespace tpdm::tuning
{
    namespace
    {
        ue::UObject* Board()
        {
            static engine::Weak board;
            if (const auto found = board.Get())
                return found;
            const auto subsystem = engine::FindInstance("TuningEngineSubsystem");
            const auto read = subsystem ? game::Read<ue::UObject*>(subsystem, "TuningEngineSubsystem", "TuningWhiteboard") : std::nullopt;
            if (read && *read)
                board = engine::MakeWeak(*read);
            return board.Get();
        }

        ue::UObject* Field(ue::UObject* object, const char* className, const char* name)
        {
            return object ? game::Read<ue::UObject*>(object, className, name).value_or(nullptr) : nullptr;
        }

        // The map's board, the one the resource director and car manager read their modifiers from. It's found the way
        // the game's GetMapWhiteboard finds it, field by field. That function follows WorldState and the chart manager
        // without checking either, and both are gone before the game finishes closing, while our tick still runs.
        ue::UObject* Route()
        {
            const auto instance = game::GameInstance();
            const auto progression = game::ProgressionManager();
            if (!instance || !progression)
                return nullptr;
            ue::UObject* route = nullptr;
            if (!game::Read<bool>(instance, "DrivingGameInstance", "bIsInGarage").value_or(true))
                route = Field(Field(game::ChartManager(), "BaseChartManager", "ActiveChartInstance"), "ChartInstance",
                    "WorldState");
            return route ? route : Field(progression, "BaseProgressionManager", "WorldState");
        }

        ue::UObject* MapBoard()
        {
            if (const auto board = Field(Field(Route(), "BaseRouteState", "CurrentLeg"), "BaseLegState", "LegWhiteboard"))
                return board;
            return Field(game::ProgressionManager(), "BaseProgressionManager", "TemporaryMapWhiteboard");
        }

        // Empty when the tag isn't on the board, or with `parents` on any board above it either.
        std::optional<float> Read(ue::UObject* board, ue::FName tag, bool parents)
        {
            if (!board)
                return std::nullopt;
            std::optional<float> value;
            game::Call(
                board, "GetTagFloat",
                [tag, parents](game::Params& params) {
                    return params.Set("Tag", tag) && params.Set<bool>("bParentDefer", parents) &&
                           params.Set("DefaultValue", std::numeric_limits<float>::quiet_NaN());
                },
                [&value](game::Params& params) {
                    if (const auto read = params.Get<float>("ReturnValue"); read && !std::isnan(*read))
                        value = read;
                });
            return value;
        }

        void Write(ue::UObject* board, ue::FName tag, float value)
        {
            if (board)
                game::Call(board, "SetTagFloat",
                    [tag, value](game::Params& params) { return params.Set("Tag", tag) && params.Set("Value", value); });
        }

        std::optional<float> Get(ue::FName tag)
        {
            return Read(Board(), tag, true);
        }

        void Set(ue::FName tag, float value)
        {
            Write(Board(), tag, value);
        }
    }

    ue::UObject* RouteBoard()
    {
        return Field(Route(), "BaseRouteState", "RouteWhiteboard");
    }

    std::optional<float> BoardFloat(ue::UObject* board, const wchar_t* tag)
    {
        const auto name = game::MakeName(tag);
        return name ? Read(board, *name, false) : std::nullopt;
    }

    void SetBoardFloat(ue::UObject* board, const wchar_t* tag, float value)
    {
        if (const auto name = game::MakeName(tag))
            Write(board, *name, value);
    }

    void Keep(Scaled& scaled, std::span<const wchar_t* const> tags, float factor)
    {
        if (scaled.originals.empty())
            for (const auto tag : tags)
                if (const auto name = game::MakeName(tag))
                    if (const auto value = Get(*name))
                        scaled.originals.emplace_back(*name, *value);
        for (const auto& [tag, original] : scaled.originals)
            if (Get(tag) != original * factor)
                Set(tag, original * factor);
        // Once per row, so a value the game doesn't take up shows in the log.
        if (!scaled.logged && !scaled.originals.empty())
        {
            const auto& [tag, original] = scaled.originals.front();
            log::Info("tuning holds {} of {} values, {} {} wanted {} reads {}", scaled.originals.size(), tags.size(),
                engine::Name(tag), original, original * factor, Get(tag).value_or(-1.0f));
            scaled.logged = true;
        }
    }

    void Drop(Scaled& scaled)
    {
        for (const auto& [tag, original] : scaled.originals)
            Set(tag, original);
        scaled = {};
    }

    void KeepMapTag(MapHeld& held, const wchar_t* tag, float value)
    {
        if (!held.tag)
            held.tag = game::MakeName(tag);
        const auto board = held.tag ? MapBoard() : nullptr;
        if (!board)
            return;
        if (held.board.Get() != board)
            held = {held.tag, engine::MakeWeak(board), false, 0, false};
        const auto now = Read(board, *held.tag, false);
        if (held.written && now == value)
            return;
        if (now)
        {
            held.existed = true;
            held.original = *now;
        }
        Write(board, *held.tag, value);
        // Once per map. Read back the way the game reads it, which only uses the value when the tag exists, so the log
        // shows whether the game sees it.
        if (!held.written)
            log::Info("map board {} holds {} at {}, the map had {}, the game now reads {} and the tag {}",
                engine::FullName(board), engine::Name(*held.tag), value,
                held.existed ? std::to_string(held.original) : "none",
                Read(board, *held.tag, true).value_or(std::numeric_limits<float>::quiet_NaN()),
                game::Return<bool>(board, "TagExists", [&held](game::Params& params) {
                    return params.Set("Tag", *held.tag) && params.Set<bool>("bParentDefer", true);
                }).value_or(false) ? "exists" : "is missing");
        held.written = true;
    }

    void DropMapTag(MapHeld& held)
    {
        const auto board = held.board.Get();
        if (board && held.written && held.tag)
        {
            if (held.existed)
                Write(board, *held.tag, held.original);
            else
                game::Call(board, "ClearTag", [&held](game::Params& params) { return params.Set("Tag", *held.tag); });
        }
        held = {held.tag};
    }
}
