/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_signal.cpp Signals underground: the commands beside their surface twins, counts and load. */

#include "../stdafx.h"

#include "../3rdparty/catch2/catch.hpp"

#include "underground_line_util.h"
#include "underground_save_util.h"

#include "../company_func.h"
#include "../company_base.h"
#include "../rail_map.h"
#include "../saveload/saveload.h"
#include "../tile_cmd.h"
#include "../underground/underground_ramp.h"

#include "../table/strings.h"

#include "../safeguards.h"

void AfterLoadCompanyStats();

namespace {

constexpr auto Execute = DoCommandFlag::Execute;

struct SignalFixture : UndergroundFixture {
	AutoRestoreBackup<Money> build_signals{_price[Price::BuildSignals], Money{400}};
	AutoRestoreBackup<Money> clear_signals{_price[Price::ClearSignals], Money{70}};
};

/** What stands on a track: the sides as surface rail keeps them, type and variant. */
struct Signals {
	uint8_t present = 0;
	SignalType type = SignalType::Block;
	SignalVariant variant = SignalVariant::Electric;
	bool operator==(const Signals &) const = default;
};

Signals SurfaceSignals(TileIndex tile, Track track)
{
	if (!HasSignalOnTrack(tile, track)) return {};
	return {static_cast<uint8_t>(GetPresentSignals(tile) & SignalOnTrack(track)), GetSignalType(tile, track), GetSignalVariant(tile, track)};
}

Signals SignalsBelow(TileIndex tile, Track track)
{
	const UndergroundRail &rail = PieceAt(tile)->rail;
	Signals signals;
	for (Trackdir trackdir : TrackToTrackdirBits(track)) {
		if (rail.signals.Test(trackdir)) signals.present |= SignalAlongTrackdir(trackdir);
	}
	if (signals.present == 0) return {};
	signals.type = static_cast<SignalType>(GB(rail.signal_types, to_underlying(track) * 3, 3));
	signals.variant = rail.semaphores.Test(track) ? SignalVariant::Semaphore : SignalVariant::Electric;
	return signals;
}

struct Step {
	SignalType type;
	SignalVariant variant;
	bool convert = false;
	bool ctrl = false;
	SignalType start = SignalType::Block;
	SignalType stop = SignalType::PathOneWay;
	uint8_t cycles = 0;
};

CommandCost BuildAbove(TileIndex tile, Track track, const Step &step, DoCommandFlags flags = Execute)
{
	return Command<Commands::BuildSignal>::Do(flags, tile, track, step.type, step.variant, step.convert, false, step.ctrl, step.start, step.stop, step.cycles, 0);
}

CommandCost BuildBelow(TileIndex tile, Track track, const Step &step, DoCommandFlags flags = Execute)
{
	return Command<Commands::BuildUndergroundSignal>::Do(flags, tile, track, step.type, step.variant, step.convert, false, step.ctrl, step.start, step.stop, step.cycles, 0);
}

/** Every signal type in both variants, each built, cycled, converted and removed. */
std::vector<std::vector<Step>> Sequences()
{
	std::vector<std::vector<Step>> sequences;
	for (SignalType type : {SignalType::Block, SignalType::Entry, SignalType::Exit, SignalType::Combo, SignalType::Path, SignalType::PathOneWay}) {
		for (SignalVariant variant : {SignalVariant::Electric, SignalVariant::Semaphore}) {
			std::vector<Step> steps;
			steps.push_back({type, variant});
			for (int i = 0; i < 3; i++) steps.push_back({type, variant}); // the sides
			for (int i = 0; i < 6; i++) steps.push_back({type, variant, false, true}); // every type, and the variant toggled
			for (SignalType to : {SignalType::Path, SignalType::Block, SignalType::PathOneWay, type}) {
				steps.push_back({to, variant, true});
				steps.push_back({to, variant == SignalVariant::Electric ? SignalVariant::Semaphore : SignalVariant::Electric, true});
				steps.push_back({to, variant, true, true});
			}
			sequences.push_back(steps);
			sequences.push_back({{type, variant, false, false, SignalType::Block, SignalType::PathOneWay, 1}, {type, variant}});
			sequences.push_back({{type, variant, false, false, SignalType::Block, SignalType::PathOneWay, 2}, {type, variant}});
		}
	}
	return sequences;
}

/** Run every sequence on a surface tile and on an underground one and expect the same of both. */
void CompareWithSurface(TileIndex above, TileIndex below, Track track)
{
	Company *company = Company::Get(_current_company);
	for (const std::vector<Step> &steps : Sequences()) {
		for (const Step &step : steps) {
			const CommandCost quote = BuildBelow(below, track, step, {});
			const CommandCost surface = BuildAbove(above, track, step);
			const CommandCost underground = BuildBelow(below, track, step);
			REQUIRE(surface.Succeeded());
			REQUIRE(underground.Succeeded());
			CHECK(underground.GetCost() == surface.GetCost());
			CHECK(quote.GetCost() == surface.GetCost());
			REQUIRE(SignalsBelow(below, track) == SurfaceSignals(above, track));
			/* The company counts both alike. */
			CHECK(company->infrastructure.signal == 2 * CountBits(GetPresentSignals(above)));
			/* Once the signals are brought up to date, as after every command of a game, both levels show the same. */
			UpdateSignalsInBuffer();
			const UndergroundRail &rail = PieceAt(below)->rail;
			for (Trackdir trackdir : TrackToTrackdirBits(track)) {
				if (rail.signals.Test(trackdir)) CHECK(rail.green.Test(trackdir) == (GetSignalStateByTrackdir(above, trackdir) == SignalState::Green));
			}
		}
		const CommandCost surface = Command<Commands::RemoveSignal>::Do(Execute, above, track);
		const CommandCost underground = Command<Commands::RemoveUndergroundSignal>::Do(Execute, below, track);
		REQUIRE(surface.Succeeded());
		REQUIRE(underground.Succeeded());
		CHECK(underground.GetCost() == surface.GetCost());
		const UndergroundRail &rail = PieceAt(below)->rail;
		CHECK((rail.signals.None() && rail.green.None() && rail.signal_types == 0 && rail.semaphores.base() == 0));
		CHECK(company->infrastructure.signal == 0);
	}
}

/** The signals of every track of a piece, counted as the company is charged for them. */
uint SignalCount()
{
	return Company::Get(_current_company)->infrastructure.signal;
}

} // namespace

TEST_CASE("Underground signals are built, cycled, converted and removed as on the surface", "[underground][signal]")
{
	SignalFixture fixture;
	const TestLine line = LayLine(DiagDirection::SW, 2, 2, 4);
	SECTION("on the plane") { CompareWithSurface(line.Front(2).tile, line.Under(line.Last() - 1).tile, line.GetTrack()); }
	SECTION("on a ramp") { CompareWithSurface(line.Front(2).tile, line.Under(2).tile, line.GetTrack()); }
}

TEST_CASE("Underground signals stand on the parallel tracks of a tile as on the surface", "[underground][signal]")
{
	SignalFixture fixture;
	const TileIndex above = TileXY(10, 10);
	const TileIndex below = TileXY(20, 20);
	for (Track track : {Track::Upper, Track::Lower, Track::Left, Track::Right}) {
		REQUIRE(Command<Commands::BuildRail>::Do(Execute, above, RAILTYPE_RAIL, track, false).Succeeded());
		REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, below, RAILTYPE_RAIL, track).Succeeded());
		CompareWithSurface(above, below, track);
		REQUIRE(Command<Commands::RemoveRail>::Do(Execute, above, track).Succeeded());
		REQUIRE(Command<Commands::RemoveUndergroundRail>::Do(Execute, below, track).Succeeded());
	}
}

TEST_CASE("Signals stand on every tile of a ramp but the mouth", "[underground][signal]")
{
	SignalFixture fixture;
	const DiagDirection down = GENERATE(DiagDirection::NE, DiagDirection::SE, DiagDirection::SW, DiagDirection::NW);
	const TestLine line = LayLine(down, 12, 1, 2);
	const Money money = Company::Get(_current_company)->money;

	CHECK(BuildBelow(line.Under(0).tile, line.GetTrack(), {SignalType::Block, SignalVariant::Electric}).GetErrorMessage() == STR_ERROR_NO_SUITABLE_RAILROAD_TRACK);
	CHECK(PieceAt(line.Under(0).tile)->rail.signals.None());
	for (uint i = 1; i <= 12; i++) {
		INFO("tile " << i);
		CHECK(BuildBelow(line.Under(i).tile, line.GetTrack(), {SignalType::Path, SignalVariant::Electric}).Succeeded());
	}
	CHECK(money - Company::Get(_current_company)->money == 12 * _price[Price::BuildSignals]);
	CHECK(SignalCount() == 12);
}

/* Item 14 of the spec: a one-way signal adds 1 signal and a two-way pair 2, and the track stays 4 pieces a tile. */
TEST_CASE("Underground signals are counted when built and after load", "[underground][signal]")
{
	SignalFixture fixture;
	const TestLine line = LayLine(DiagDirection::SW, 2, 1, 4);
	Company *company = Company::Get(_current_company);
	const auto rail_before = company->infrastructure.rail;

	REQUIRE(BuildBelow(line.Under(4).tile, line.GetTrack(), {SignalType::Path, SignalVariant::Electric}).Succeeded());
	CHECK(SignalCount() == 1);
	REQUIRE(BuildBelow(line.Under(5).tile, line.GetTrack(), {SignalType::Block, SignalVariant::Semaphore}).Succeeded());
	CHECK(SignalCount() == 3);
	REQUIRE(BuildBelow(line.Under(1).tile, line.GetTrack(), {SignalType::Block, SignalVariant::Electric}).Succeeded());
	CHECK(SignalCount() == 5);
	CHECK(company->infrastructure.rail == rail_before);

	const auto pieces = GetUndergroundPieces();
	/* The load makes the companies anew, so the pointer to this one does not outlive it. */
	const CompanyID id = company->index;
	std::string data = Save();
	CHECK(PreviewError(data).empty());
	ResetUnderground();
	Map::Allocate(64, 64);
	CHECK(Refusal(WithUnknownChunk(data)).find("Unknown chunk type") != std::string::npos);
	REQUIRE(GetUndergroundPieces() == pieces);
	CHECK(IsUndergroundSupported());
	AfterLoadCompanyStats();
	CHECK(Company::Get(id)->infrastructure.signal == 5);
}

TEST_CASE("Underground signal commands refuse what the surface ones refuse, and a train", "[underground][signal]")
{
	SignalFixture fixture;
	const TestLine line = LayLine(DiagDirection::SW, 2, 1, 6);
	const TileIndex plain = line.Under(5).tile;
	const Step block{SignalType::Block, SignalVariant::Electric};

	CHECK(BuildBelow(TileXY(1, 1), Track::X, block).GetErrorMessage() == STR_ERROR_THERE_IS_NO_RAILROAD_TRACK);
	CHECK(BuildBelow(plain, Track::Y, block).GetErrorMessage() == STR_ERROR_THERE_IS_NO_RAILROAD_TRACK);
	CHECK(Command<Commands::RemoveUndergroundSignal>::Do(Execute, plain, line.GetTrack()).GetErrorMessage() == STR_ERROR_THERE_ARE_NO_SIGNALS);
	CHECK(BuildBelow(plain, line.GetTrack(), {SignalType::Block, SignalVariant::Electric, true}).GetErrorMessage() == STR_ERROR_THERE_ARE_NO_SIGNALS);

	REQUIRE(BuildBelow(plain, line.GetTrack(), block).Succeeded());
	/* Crossing track would leave no room for the signal. */
	CHECK(Command<Commands::BuildUndergroundRail>::Do(Execute, plain, RAILTYPE_RAIL, Track::Y).GetErrorMessage() == STR_ERROR_MUST_REMOVE_SIGNALS_FIRST);
	REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, line.Under(6).tile, RAILTYPE_RAIL, Track::Y).Succeeded());
	CHECK(BuildBelow(line.Under(6).tile, line.GetTrack(), block).GetErrorMessage() == STR_ERROR_NO_SUITABLE_RAILROAD_TRACK);

	{
		AutoRestoreBackup other(_current_company, fixture.MakeCompany()->index);
		CHECK(BuildBelow(plain, line.GetTrack(), block).Failed());
		CHECK(Command<Commands::RemoveUndergroundSignal>::Do(Execute, plain, line.GetTrack()).Failed());
	}
}

TEST_CASE("Underground signals go with their track and ramp, at their price", "[underground][signal]")
{
	SignalFixture fixture;
	const TestLine line = LayLine(DiagDirection::SW, 2, 1, 4);
	const Step block{SignalType::Block, SignalVariant::Electric};

	const Money plain_price = Command<Commands::RemoveUndergroundRail>::Do({}, line.Under(4).tile, line.GetTrack()).GetCost();
	const Money ramp_price = ClearRamp(line.ramp.mouth, {}).GetCost();
	REQUIRE(BuildBelow(line.Under(4).tile, line.GetTrack(), block).Succeeded());
	REQUIRE(BuildBelow(line.Under(1).tile, line.GetTrack(), block).Succeeded());
	REQUIRE(BuildBelow(line.Under(2).tile, line.GetTrack(), block).Succeeded());
	CHECK(SignalCount() == 6);

	CommandCost cost = Command<Commands::RemoveUndergroundRail>::Do(Execute, line.Under(4).tile, line.GetTrack());
	REQUIRE(cost.Succeeded());
	CHECK(cost.GetCost() == plain_price + _price[Price::ClearSignals]);
	CHECK(SignalCount() == 4);

	cost = ClearRamp(line.ramp.mouth, Execute);
	REQUIRE(cost.Succeeded());
	CHECK(cost.GetCost() == ramp_price + 2 * _price[Price::ClearSignals]);
	CHECK(SignalCount() == 0);
}

TEST_CASE("Dragging places underground signals where it would place them above", "[underground][signal]")
{
	SignalFixture fixture;
	const DiagDirection down = GENERATE(DiagDirection::SW, DiagDirection::NE, DiagDirection::SE);
	const TestLine line = LayLine(down, 12, 1, 2);
	const Track track = line.GetTrack();
	/* A surface stretch and a ramp stretch of the same length, both walked the way the ramp descends. */
	const auto above = [&](uint i) { return TileXY(30, 16) + static_cast<int>(i) * TileOffsByDiagDir(down); };
	for (uint i = 0; i < 12; i++) REQUIRE(Command<Commands::BuildRail>::Do(Execute, above(i), RAILTYPE_RAIL, track, false).Succeeded());
	const auto below = [&](uint i) { return line.Under(1 + i).tile; };
	const SignalType type = GENERATE(SignalType::Block, SignalType::Path);
	const bool minimise_gaps = GENERATE(false, true);
	const uint8_t density = GENERATE(uint8_t{1}, uint8_t{4});

	const CommandCost surface = Command<Commands::BuildSignalLong>::Do(Execute, above(0), above(11), track, type, SignalVariant::Semaphore, false, false, minimise_gaps, density);
	const CommandCost underground = Command<Commands::BuildUndergroundSignalLong>::Do(Execute, below(0), below(11), track, type, SignalVariant::Semaphore, false, false, minimise_gaps, density);
	REQUIRE(surface.Succeeded());
	REQUIRE(underground.Succeeded());
	CHECK(underground.GetCost() == surface.GetCost());
	for (uint i = 0; i < 12; i++) {
		INFO("tile " << i);
		CHECK(SignalsBelow(below(i), track) == SurfaceSignals(above(i), track));
	}

	const CommandCost removed = Command<Commands::RemoveUndergroundSignalLong>::Do(Execute, below(0), below(11), track, false);
	CHECK(removed.GetCost() == Command<Commands::RemoveSignalLong>::Do(Execute, above(0), above(11), track, false).GetCost());
	for (uint i = 0; i < 12; i++) CHECK(SignalsBelow(below(i), track) == Signals{});
}

TEST_CASE("Autofill runs signals along underground track, through a ramp and up to the mouth", "[underground][signal]")
{
	SignalFixture fixture;
	const TestLine line = LayLine(DiagDirection::SW, 2, 3, 6);
	const Track track = line.GetTrack();
	/* Track under the street in front of the mouth: beside the ramp's first tile but not joined to it. */
	REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, line.Front(1).tile, RAILTYPE_RAIL, track).Succeeded());

	const auto signalled = [&]() {
		std::string tiles;
		for (uint i = 0; i <= line.Last(); i++) tiles += PieceAt(line.Under(i).tile)->rail.signals.Any() ? '1' : '0';
		tiles += PieceAt(line.Front(1).tile)->rail.signals.Any() ? '1' : '0';
		return tiles;
	};

	/* Down the line: the first tile of the drag, then every second one to the end of the track. */
	REQUIRE(Command<Commands::BuildUndergroundSignalLong>::Do(Execute, line.Under(1).tile, line.Under(2).tile, track, SignalType::Block,
			SignalVariant::Electric, false, true, false, 2).Succeeded());
	CHECK(signalled() == "0101010100");
	REQUIRE(Command<Commands::RemoveUndergroundSignalLong>::Do(Execute, line.Under(1).tile, line.Under(2).tile, track, true).Succeeded());
	CHECK(signalled() == "0000000000");

	/* Up the line: it stops in the mouth, which takes no signal, and does not go on under the street. */
	REQUIRE(Command<Commands::BuildUndergroundSignalLong>::Do(Execute, line.Under(line.Last()).tile, line.Under(line.Last() - 1).tile, track,
			SignalType::Block, SignalVariant::Electric, false, true, false, 1).Succeeded());
	CHECK(signalled() == "0111111110");
}

TEST_CASE("Land information names the signals below", "[underground][signal]")
{
	SignalFixture fixture;
	const TestLine line = LayLine(DiagDirection::SW, 2, 1, 4);
	TileDesc td{};
	REQUIRE(BuildBelow(line.Under(4).tile, line.GetTrack(), {SignalType::Path, SignalVariant::Electric}).Succeeded());
	GetUndergroundTileDesc(line.Under(4).tile, td);
	CHECK(td.str == STR_LAI_RAIL_DESCRIPTION_TRACK_WITH_PBSSIGNALS);
	REQUIRE(BuildBelow(line.Under(1).tile, line.GetTrack(), {SignalType::Block, SignalVariant::Electric}).Succeeded());
	GetUndergroundTileDesc(line.Under(1).tile, td);
	CHECK(td.str == STR_LAI_RAIL_DESCRIPTION_TRACK_WITH_NORMAL_SIGNALS);

	const TileIndex parallel = TileXY(20, 20);
	for (Track track : {Track::Upper, Track::Lower}) REQUIRE(Command<Commands::BuildUndergroundRail>::Do(Execute, parallel, RAILTYPE_RAIL, track).Succeeded());
	REQUIRE(BuildBelow(parallel, Track::Upper, {SignalType::Block, SignalVariant::Electric}).Succeeded());
	REQUIRE(BuildBelow(parallel, Track::Lower, {SignalType::Path, SignalVariant::Electric}).Succeeded());
	GetUndergroundTileDesc(parallel, td);
	CHECK(td.str == STR_LAI_RAIL_DESCRIPTION_TRACK_WITH_NORMAL_PBSSIGNALS);
}
