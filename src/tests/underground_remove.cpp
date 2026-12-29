/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_remove.cpp What a train stands on or has reserved stays, unless its company goes. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_train_util.h"
#include "underground_line_util.h"
#include "../company_cmd.h"
#include "../company_func.h"
#include "../economy_func.h"
#include "../landscape_cmd.h"
#include "../underground/underground_ramp.h"
#include "../safeguards.h"

namespace {

constexpr std::array DIRECTIONS{DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW};

/** What holds the track. */
enum class Holder : uint8_t {
	Path,  ///< A path that a train short of the tile has reserved through it.
	Train, ///< A train, its reservation taken away by hand.
};

/**
 * Do every command that would take away or change the track at a tile and expect it refused with nothing changed.
 * @param mouth The mouth of the ramp at the tile, or \c INVALID_TILE for a plain piece.
 */
void CheckKept(const TrainLine &line, TileIndex tile, TileIndex mouth)
{
	constexpr DoCommandFlags flags{DoCommandFlag::Execute};
	const auto pieces = GetUndergroundPieces();
	auto kept = [&](const CommandCost &result) {
		CHECK(result.Failed());
		CHECK(result.GetErrorMessage() == STR_ERROR_TRAIN_IN_THE_WAY);
		CHECK(GetUndergroundPieces() == pieces);
	};

	if (mouth == INVALID_TILE) {
		INFO("remove");
		kept(Command<Commands::RemoveUndergroundRail>::Do(flags, tile, line.GetTrack()));
		INFO("remove by dragging");
		kept(Command<Commands::RemoveUndergroundRailLong>::Do(flags, tile, tile, line.GetTrack()));
	} else {
		INFO("dynamite on the mouth");
		kept(Command<Commands::LandscapeClear>::Do(flags, mouth));
		CHECK(IsRampMouthTile(mouth));
	}
	{
		INFO("convert");
		kept(Command<Commands::ConvertUndergroundRail>::Do(flags, tile, tile, RAILTYPE_ELECTRIC, false));
	}
	{
		INFO("build the better rail over it");
		if (mouth == INVALID_TILE) {
			const Track across = DiagDirToDiagTrack(ChangeDiagDir(line.down, DiagDirDiff::Right90));
			CHECK(Command<Commands::BuildUndergroundRail>::Do(flags, tile, RAILTYPE_ELECTRIC, across).Failed());
			CHECK(GetUndergroundPieces() == pieces);
		}
	}
	{
		INFO("dynamite underground");
		kept(Command<Commands::ClearUndergroundArea>::Do(flags, tile, tile, false));
	}
}

} // namespace

TEST_CASE("Track with a train or a reserved path is not removed, converted or dynamited", "[underground][remove]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	const Holder holder = GENERATE(Holder::Path, Holder::Train);
	TrainGame game;
	TrainLine line{down, 3};
	line.Build(game);
	const uint plane = line.MouthDown() + line.height + 1;
	/* A plain piece, the piece below the mouth, a piece further down the ramp and the ramp at the far end. */
	const uint at = GENERATE_COPY(plane + 3, line.MouthDown(), line.MouthDown() + 2, line.MouthUp());
	CAPTURE(at);
	const TileIndex mouth = at >= plane && at <= plane + line.plane - 1 ? INVALID_TILE : line.Tile(at > plane ? line.MouthUp() : line.MouthDown());

	if (holder == Holder::Path) {
		_settings_game.pf.reserve_paths = true;
		Train *train = game.BuildTrain(line.Tile(0), STEAM_ENGINE, 0);
		game.Start(train);
		StopTrainWhen(game, train, [&] { return train->track != Track::Depot && train->tile == line.Tile(2); });
		REQUIRE(GetReservedTrackbits(line.At(at)).Test(line.GetTrack()));
	} else {
		Train *train = game.BuildTrain(line.Tile(0), STEAM_ENGINE, 0);
		game.Start(train);
		StopTrainWhen(game, train, [&] { return train->track != Track::Depot && train->tile == line.Tile(at); });
		REQUIRE(train->level == MapLevel::Underground);
		UnreserveRailTrack(line.At(at), line.GetTrack());
		REQUIRE(GetReservedTrackbits(line.At(at)).None());
	}
	CheckKept(line, line.Tile(at), mouth);
}

TEST_CASE("A company that goes takes its trains underground and their reservations with it", "[underground][remove]")
{
	const DiagDirection down = GENERATE(from_range(DIRECTIONS));
	TrainGame game;
	TrainLine line{down, 3};
	line.Build(game);
	/* One on a ramp, one on the plane. */
	const uint ramp = line.MouthDown() + 1;
	const uint plane = line.MouthUp() - line.height - 3;
	Train *first = game.BuildTrain(line.Tile(0), STEAM_ENGINE, 0);
	Train *second = game.BuildTrain(line.Tile(line.Last()), STEAM_ENGINE, 0);
	game.Start(second);
	StopTrainWhen(game, second, [&] { return second->track != Track::Depot && second->tile == line.Tile(plane); });
	game.ForceStart(first);
	StopTrainWhen(game, first, [&] { return first->track != Track::Depot && first->tile == line.Tile(ramp); });
	REQUIRE(GetReservedTrackbits(line.At(ramp)).Any());
	REQUIRE(GetReservedTrackbits(line.At(plane)).Any());

	AutoRestoreBackup local(_local_company, COMPANY_SPECTATOR);
	ChangeOwnershipOfCompanyItems(game.company->index, INVALID_OWNER);
	CHECK(Train::Iterate().begin() == Train::Iterate().end());
	CHECK(GetUndergroundPieces().empty());
	CHECK_FALSE(IsRampMouthTile(line.Tile(line.MouthDown())));
	CHECK_FALSE(IsRampMouthTile(line.Tile(line.MouthUp())));
	CHECK(AreRampsWhole());
}
