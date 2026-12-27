/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_apart.cpp Trains and building on one level leave the other alone. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_train_util.h"
#include "../landscape_cmd.h"
#include "../newgrf_house.h"
#include "../road_cmd.h"
#include "../terraform_cmd.h"
#include "../town_cmd.h"
#include "../safeguards.h"

namespace {

constexpr std::array DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};

/** A line of the surface right above an underground line, between depots over its two ramps. */
struct LineAbove {
	const TrainLine &line;
	uint First() const { return this->line.MouthDown() + 2; }
	uint Last() const { return this->line.MouthUp() - 2; }
	uint Signal() const { return (this->First() + this->Last()) / 2; }

	void Build() const
	{
		constexpr DoCommandFlags flags{DoCommandFlag::Execute};
		REQUIRE(Command<Commands::BuildRailDepot>::Do(flags, this->line.Tile(this->First()), RAILTYPE_RAIL, this->line.down).Succeeded());
		REQUIRE(Command<Commands::BuildRailDepot>::Do(flags, this->line.Tile(this->Last()), RAILTYPE_RAIL, ReverseDiagDir(this->line.down)).Succeeded());
		for (uint i = this->First() + 1; i < this->Last(); i++) {
			REQUIRE(Command<Commands::BuildRail>::Do(flags, this->line.Tile(i), RAILTYPE_RAIL, this->line.GetTrack(), false).Succeeded());
		}
		REQUIRE(Command<Commands::BuildSignal>::Do(flags, this->line.Tile(this->Signal()), this->line.GetTrack(), SignalType::Block, SignalVariant::Electric, false, false, false,
				SignalType::Block, SignalType::Block, 0, 0).Succeeded());
	}

	/** Everything of the surface a train there touches: where its parts are, its signal and its reserved track. */
	std::vector<int> Look(const Train *train) const
	{
		std::vector<int> seen;
		for (const Train *u = train; u != nullptr; u = u->Next()) seen.insert(seen.end(), {u->x_pos, u->y_pos, static_cast<int>(u->track.base()), u->cur_speed});
		seen.push_back(GetSignalStates(this->line.Tile(this->Signal())));
		for (uint i = this->First(); i <= this->Last(); i++) {
			const TileIndex tile = this->line.Tile(i);
			seen.push_back(IsRailDepotTile(tile) ? HasDepotReservation(tile) : GetReservedTrackbits(tile).base());
		}
		return seen;
	}
};

/** Whether a part of one train is where a part of another is, on whatever level. */
bool SamePlace(const Train *first, const Train *second)
{
	for (const Train *u = first; u != nullptr; u = u->Next()) {
		for (const Train *w = second; w != nullptr; w = w->Next()) {
			if (u->track != Track::Depot && w->track != Track::Depot && std::abs(u->x_pos - w->x_pos) + std::abs(u->y_pos - w->y_pos) < 4) return true;
		}
	}
	return false;
}

} // namespace

TEST_CASE("Trains on two levels pass one place a hundred times and never meet", "[underground][apart]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	/* The line above runs over both ramps and over the plane. */
	std::vector<std::vector<int>> with_below;

	{
		TrainGame game;
		TrainLine line{down, 4};
		line.Build(game);
		const LineAbove above{line};
		above.Build();
		Train *top = game.BuildTrain(line.Tile(above.First()));
		Train *below = game.BuildTrain(line.Tile(0));
		game.Start(top);
		game.Start(below);

		uint meetings = 0, on_ramp = 0;
		bool together = false;
		game.RunUntil([&] { return meetings >= 100; }, [&] {
			line.Check(below);
			for (uint i = line.MouthDown(); i <= line.MouthUp(); i++) {
				CAPTURE(i);
				REQUIRE(GetReservedTrackbits(line.At(i)) == (Occupied({below}, line.At(i)) ? TrackBits{line.GetTrack()} : TrackBits{}));
			}
			REQUIRE_FALSE(top->vehstatus.Test(VehState::Crashed));
			with_below.push_back(above.Look(top));
			const bool now = SamePlace(top, below);
			if (now && !together) {
				meetings++;
				const uint i = line.IndexOf(below->GetMovingFront()->tile);
				if (i <= line.MouthDown() + line.height || i >= line.MouthUp() - line.height) on_ramp++;
			}
			together = now;
		}, 400000);
		CHECK(on_ramp > 0);
		CHECK(on_ramp < meetings);
	}

	/* The same ride above with no train below. */
	TrainGame game;
	TrainLine line{down, 4};
	line.Build(game);
	const LineAbove above{line};
	above.Build();
	Train *top = game.BuildTrain(line.Tile(above.First()));
	game.BuildTrain(line.Tile(0));
	game.Start(top);
	size_t tick = 0;
	game.RunUntil([&] { return tick == with_below.size(); }, [&] {
		CAPTURE(tick);
		REQUIRE(above.Look(top) == with_below[tick++]);
	}, 400000);
}

TEST_CASE("Everything is built above a standing underground train as if it were not there", "[underground][apart]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	TrainGame game;
	TrainLine line{down, 4};
	line.plane = 16;
	line.Build(game);
	Train *train = game.BuildTrain(line.Tile(0), STEAM_ENGINE, 6);
	game.Start(train);
	/* The front on the plane, the rear still on the ramp. */
	const uint plane = line.MouthDown() + line.height + 1;
	StopTrainWhen(game, train, [&] { return train->track != Track::Depot && train->tile == line.Tile(plane + 1); });

	std::set<TileIndex> under;
	for (const Train *u = train; u != nullptr; u = u->Next()) {
		REQUIRE(u->level == MapLevel::Underground);
		under.insert(u->tile);
	}
	REQUIRE(under.size() > 2);
	REQUIRE(line.IndexOf(train->Last()->tile) < plane);

	/* A town that lets the company take a house down again. */
	NewTown(TileXY(20, 20), "Borowice")->ratings.fill(RATING_MAXIMUM);
	InitializeBuildingCounts();
	_settings_game.economy.place_houses = PlaceHouses::Allowed;
	constexpr DoCommandFlags flags{DoCommandFlag::Execute};
	const Axis axis = DiagDirToAxis(down);
	for (TileIndex tile : under) {
		CAPTURE(line.IndexOf(tile));
		auto terraform = [&](bool up) {
			auto [cost, money, error] = Command<Commands::TerraformLand>::Do(flags, tile, SLOPE_N, up);
			return cost.Succeeded();
		};
		auto dynamite = [&] { return Command<Commands::LandscapeClear>::Do(flags, tile).Succeeded(); };

		CHECK(Command<Commands::BuildRail>::Do(flags, tile, RAILTYPE_RAIL, line.GetTrack(), false).Succeeded());
		CHECK(dynamite());
		CHECK(Command<Commands::BuildRoad>::Do(flags, tile, AxisToRoadBits(OtherAxis(axis)), ROADTYPE_ROAD, {}, TownID::Invalid()).Succeeded());
		CHECK(dynamite());
		CHECK(Command<Commands::PlaceHouse>::Do(flags, tile, HouseID{0}, false, false).Succeeded());
		CHECK(dynamite());
		CHECK(terraform(true));
		CHECK(terraform(false));
	}
}

TEST_CASE("Track is built and removed right below a standing train", "[underground][apart]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	TrainGame game;
	TrainLine line{down, 4};
	line.Build(game);
	const LineAbove above{line};
	above.Build();
	Train *top = game.BuildTrain(line.Tile(above.First()));
	game.Start(top);
	StopTrainWhen(game, top, [&] { return top->track != Track::Depot && top->tile == line.Tile(above.Signal()); });

	constexpr DoCommandFlags flags{DoCommandFlag::Execute};
	const Track across = DiagDirToDiagTrack(ChangeDiagDir(down, DiagDirDiff::Right90));
	for (const Train *u = top; u != nullptr; u = u->Next()) {
		CAPTURE(line.IndexOf(u->tile));
		CHECK(Command<Commands::BuildUndergroundRail>::Do(flags, u->tile, RAILTYPE_RAIL, across).Succeeded());
		CHECK(Command<Commands::RemoveUndergroundRail>::Do(flags, u->tile, across).Succeeded());
	}
}
