/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file underground_station_mixed.cpp Several changes together while trains serve stations below and above the ground.
 *
 * A test cannot finish loading a savegame, which needs the graphics. So each game is played twice from the same seed,
 * the second time as one that has just been loaded: before every step what a load derives from the saved state is
 * thrown away and built again. The two games must save the same bytes.
 *
 * OTTD_MIXED_SEEDS and OTTD_MIXED_STEPS make a longer run.
 */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "underground_station_util.h"
#include "underground_net_util.h"
#include "underground_save_util.h"

#include "../company_cmd.h"
#include "../company_func.h"
#include "../core/string_consumer.hpp"
#include "../economy_func.h"
#include "../order_base.h"
#include "../order_cmd.h"
#include "../pathfinder/yapf/yapf_cache.h"
#include "../underground/underground_cmd.h"
#include "../underground/underground_map.h"
#include "../underground/underground_ramp.h"

#include <random>

#include "../safeguards.h"

extern void AfterLoadCompanyStats();

namespace {

constexpr DoCommandFlags EXECUTE_AUTO{DoCommandFlag::Execute, DoCommandFlag::Auto};

/** The rows of the three lines: underground of the first company, surface of the first, underground of the second. */
constexpr std::array<uint, 3> ROWS{16, 28, 40};
constexpr uint WEST = 20; ///< The first tile of the western platforms.
constexpr uint EAST = 40; ///< The first tile of the eastern platforms.

enum class Action : uint8_t {
	PlatformBelow, RemoveBelow, PlatformAbove, RemoveAbove, BusStop, Rename, TrackBelow, TrackAbove, RemoveTrackBelow,
	RemoveTrackAbove, SignalBelow, SignalAbove, RemoveSignalBelow, RemoveSignalAbove, Ramp, RemoveRamp, Dynamite,
	ConvertBelow, ConvertAbove, Sell, Buy, Reverse, Skip, StartStop, Proceed, Depot, Order,
	End,
};

/** What the games did, over all seeds. */
struct Tally {
	std::array<uint, static_cast<size_t>(Action::End)> done{};
	uint calls_below = 0;
	uint calls_above = 0;
	uint both_levels = 0; ///< Stations seen after a step with parts on both levels.
};

/** The tiles of a station's catchment. */
std::vector<TileIndex> CatchmentOf(const Station *st)
{
	std::vector<TileIndex> tiles;
	for (TileIndex tile : Map::Iterate()) {
		if (st->TileIsInCatchment(tile)) tiles.push_back(tile);
	}
	return tiles;
}

/** What does not hold of the records, the stations and the counts, or an empty string. */
std::string Fault()
{
	for (const auto &[location, piece] : GetUndergroundPieces()) {
		if (!IsUndergroundRecordSound(location, piece)) return fmt::format("record at {},{}", TileX(location.tile), TileY(location.tile));
	}
	if (!IsUndergroundSupported()) return "a record this build refuses";
	if (!AreRampsWhole()) return "a ramp in pieces";
	if (!AreUndergroundStationsSound()) return "a platform without its station";
	if (!AreVehiclesOnTheirLevel()) return "a vehicle off its level";

	for (Station *st : Station::Iterate()) {
		TileArea platforms;
		for (const auto &[location, piece] : GetUndergroundPieces()) {
			if (piece.kind == UndergroundKind::Platform && piece.station == st->index) platforms.Add(location.tile);
		}
		if (platforms.tile != st->underground_platforms.tile || platforms.w != st->underground_platforms.w || platforms.h != st->underground_platforms.h) {
			return fmt::format("area of the platforms below of station {}", st->index.base());
		}
		if (st->facilities.Test(StationFacility::Train) != st->HasRailPart()) return fmt::format("rail facility of station {}", st->index.base());

		const std::vector<TileIndex> catchment = CatchmentOf(st);
		st->RecomputeCatchment();
		if (CatchmentOf(st) != catchment) return fmt::format("catchment of station {}", st->index.base());
	}

	std::vector<CompanyInfrastructure> counts;
	for (const Company *c : Company::Iterate()) counts.push_back(c->infrastructure);
	AfterLoadCompanyStats();
	uint i = 0;
	for (Company *c : Company::Iterate()) {
		if (c->infrastructure != counts[i]) return fmt::format("counts of company {}", c->index.base());
		i++;
	}
	return {};
}

/** Throw away what loading a game derives from what is saved, and derive it again as loading does. */
void DeriveAsAfterLoad()
{
	for (BaseStation *st : BaseStation::Iterate()) st->spread.Clear();
	for (Station *st : Station::Iterate()) st->underground_platforms.Clear();
	RebuildUndergroundStationAreas();
	for (TileIndex tile : Map::Iterate()) {
		if (IsTileType(tile, TileType::Station)) BaseStation::GetByTile(tile)->spread.Add(tile);
	}
	Station::RecomputeCatchmentForAll();
	AfterLoadCompanyStats();
	YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);
	ResetVehicleHash();
	for (Vehicle *v : Vehicle::Iterate()) v->UpdatePosition();
}

/** One game: its lines, its trains and the changes a player of either company makes to them. */
struct MixedGame {
	/* The game draws from its own generator while it is set up, so that one is seeded before. */
	struct Seed { explicit Seed(uint seed) { _random.SetSeed(seed); } } seeded;
	StationGame game;
	std::mt19937 random;
	CompanyID first;
	CompanyID second;
	std::vector<VehicleID> trains;
	bool joined = false; ///< Whether one company has bought the other.

	explicit MixedGame(uint seed) : seeded(seed), random(seed)
	{
		_settings_game.order.selectgoods = false;
		_settings_game.station.station_spread = 32;
		_settings_game.construction.autoslope = true;
		this->game.Flatten(0);
		this->first = this->game.company->index;
		REQUIRE(Company::CanAllocateItem());
		Company *other = Company::Create();
		other->money = 100000000;
		other->clear_limit = other->terraform_limit = other->tree_limit = UINT32_MAX;
		other->avail_railtypes = this->game.company->avail_railtypes;
		other->avail_roadtypes = this->game.company->avail_roadtypes;
		this->second = other->index;
		for (Engine *e : Engine::IterateType(VehicleType::Train)) e->company_avail.Set(this->second);
		for (uint line = 0; line < ROWS.size(); line++) this->Lay(line);
		UpdateSignalsInBuffer();
	}

	static TileIndex At(uint x, uint y) { return TileXY(x, y); }

	void Lay(uint line)
	{
		_current_company = line == 2 ? this->second : this->first;
		const uint y = ROWS[line];
		const bool below = line != 1;
		const MapLevel level = below ? MapLevel::Underground : MapLevel::Surface;
		LayDepot(At(8, y), DiagDirection::SW);
		LayPath(MapLevel::Surface, {At(8, y), At(14, y)});
		if (below) {
			LayMouth(At(14, y), DiagDirection::SW);
		} else {
			BuildNetTrack(MapLevel::Surface, At(14, y), Track::X);
		}
		LayPath(level, {At(14, y), At(52, y)});
		/* One train of the line's at a time in the block past the depot. */
		LayNetSignal(MapLevel::Surface, At(12, y), DiagDirToDiagTrackdir(DiagDirection::SW), SignalType::Path);

		std::array<StationID, 2> stations;
		for (uint i = 0; i < stations.size(); i++) {
			const uint x = i == 0 ? WEST : EAST;
			if (below) {
				stations[i] = Platforms(At(x, y), At(x + 3, y));
			} else {
				REQUIRE(Command<Commands::BuildRailStation>::Do(STATION_EXECUTE, At(x, y), RAILTYPE_RAIL, Axis::X, 1, 4, STAT_CLASS_DFLT, 0, StationID::Invalid(), true).Succeeded());
				stations[i] = GetStationIndex(At(x, y));
			}
			Station::Get(stations[i])->goods[GetCargoTypeByLabel(CT_PASSENGERS)].status.Set(GoodsEntry::State::Acceptance);
		}
		UpdateSignalsInBuffer();
		this->Buy(line, stations[0], stations[1]);
	}

	/** Buy a train in the depot of a line, give it the two stations and start it. */
	void Buy(uint line, StationID to, StationID back)
	{
		const TileIndex depot = At(8, ROWS[line]);
		if (!IsRailDepotTile(depot) || !IsTileOwner(depot, _current_company) || !Vehicle::CanAllocateItem(4)) return;
		Train *train = this->game.BuildTrain(depot, STEAM_ENGINE, this->random() % 3 + 1);
		for (StationID station : {to, back}) {
			if (!Station::IsValidID(station)) continue;
			Order order;
			order.MakeGoToStation(station);
			order.SetStopLocation(static_cast<OrderStopLocation>(this->random() % 3));
			(void)Command<Commands::InsertOrder>::Do(NET_FLAGS, train->index, train->GetNumOrders(), order);
		}
		UpdateSignalsInBuffer();
		(void)Command<Commands::StartStopVehicle>::Do(NET_FLAGS, train->index, false);
		this->trains.push_back(train->index);
	}

	/** A station of the current company, or none. */
	StationID AnyStation()
	{
		std::vector<StationID> own;
		for (const Station *st : Station::Iterate()) {
			if (st->owner == _current_company) own.push_back(st->index);
		}
		return own.empty() ? StationID::Invalid() : own[this->random() % own.size()];
	}

	/**
	 * Try a command as a player does: asked first, then done. What is done costs what was asked, and what is refused
	 * changes nothing.
	 */
	template <class Tcommand>
	bool Try(Tcommand command)
	{
		const CommandCost asked = command(DoCommandFlags{DoCommandFlag::Auto});
		UpdateSignalsInBuffer();
		if (asked.Failed()) return false;
		const CommandCost done = command(EXECUTE_AUTO);
		UpdateSignalsInBuffer();
		REQUIRE(done.Succeeded());
		REQUIRE(done.GetCost() == asked.GetCost());
		return true;
	}

	bool Act(Action action)
	{
		const uint line = this->random() % ROWS.size();
		_current_company = this->joined || line != 2 ? this->first : this->second;
		/* Mostly on a line or right beside it, and often at its platforms. */
		const uint y = ROWS[line] + (this->random() % 4 == 0 ? this->random() % 3 - 1 : 0);
		const uint x = this->random() % 2 == 0 ? (this->random() % 2 == 0 ? WEST : EAST) + this->random() % 8 - 2 : 14 + this->random() % 40;
		const uint length = this->random() % 3 + 1;
		const TileIndex tile = At(x, y);
		const TileIndex end = At(x + length - 1, y);
		const RailType to = this->random() % 2 == 0 ? RAILTYPE_ELECTRIC : RAILTYPE_RAIL;
		const bool coin = this->random() % 2 == 0;
		const Track track = this->random() % 2 == 0 ? Track::X : static_cast<Track>(this->random() % 6);
		const StationID join = this->random() % 2 == 0 ? this->AnyStation() : StationID::Invalid();

		Train *train = nullptr;
		if (!this->trains.empty()) train = Train::GetIfValid(this->trains[this->random() % this->trains.size()]);
		if (train != nullptr && (!train->IsFrontEngine() || train->owner != _current_company)) train = nullptr;

		switch (action) {
			case Action::PlatformBelow:
				return this->Try([&](DoCommandFlags f) { return Command<Commands::BuildUndergroundRailStation>::Do(f, tile, RAILTYPE_RAIL, Axis::X, 1, length, join, coin); });
			case Action::RemoveBelow:
				return this->Try([&](DoCommandFlags f) { return Command<Commands::RemoveFromUndergroundRailStation>::Do(f, tile, end, coin); });
			case Action::PlatformAbove:
				return this->Try([&](DoCommandFlags f) { return Command<Commands::BuildRailStation>::Do(f, tile, RAILTYPE_RAIL, Axis::X, 1, length, STAT_CLASS_DFLT, 0, join, coin); });
			case Action::RemoveAbove:
				return this->Try([&](DoCommandFlags f) { return Command<Commands::RemoveFromRailStation>::Do(f, tile, end, coin); });
			case Action::BusStop:
				return this->Try([&](DoCommandFlags f) { return BuildBusStop(x, y + 1, join, f, coin); });
			case Action::Rename: {
				const StationID station = this->AnyStation();
				if (station == StationID::Invalid()) return false;
				const std::string name = fmt::format("Stop {}", this->random() % 1000);
				return this->Try([&](DoCommandFlags f) { return Command<Commands::RenameStation>::Do(f, station, name); });
			}
			case Action::TrackBelow:
				return this->Try([&](DoCommandFlags f) { return Command<Commands::BuildUndergroundRail>::Do(f, tile, to, track); });
			case Action::TrackAbove:
				return this->Try([&](DoCommandFlags f) { return Command<Commands::BuildRail>::Do(f, tile, to, track, false); });
			case Action::RemoveTrackBelow:
				/* A line that lost its track seldom gets it back, so this is tried less often than it is drawn. */
				if (this->random() % 3 != 0) return false;
				return this->Try([&](DoCommandFlags f) { return Command<Commands::RemoveUndergroundRail>::Do(f, tile, track); });
			case Action::RemoveTrackAbove:
				if (this->random() % 3 != 0) return false;
				return this->Try([&](DoCommandFlags f) { return Command<Commands::RemoveRail>::Do(f, tile, track); });
			case Action::SignalBelow:
				return this->Try([&](DoCommandFlags f) { return Command<Commands::BuildUndergroundSignal>::Do(f, tile, Track::X, SignalType::Path, SignalVariant::Electric, false, false, false, SignalType::Block, SignalType::Block, 0, 0); });
			case Action::SignalAbove:
				return this->Try([&](DoCommandFlags f) { return Command<Commands::BuildSignal>::Do(f, tile, Track::X, SignalType::Path, SignalVariant::Electric, false, false, false, SignalType::Block, SignalType::Block, 0, 0); });
			case Action::RemoveSignalBelow: {
				/* One that is there: a tile picked at random seldom has one. */
				std::vector<TileIndex> signals;
				for (const auto &[location, piece] : GetUndergroundPieces()) {
					if (piece.rail.signals.Any()) signals.push_back(location.tile);
				}
				if (signals.empty()) return false;
				const TileIndex at = signals[this->random() % signals.size()];
				return this->Try([&](DoCommandFlags f) { return Command<Commands::RemoveUndergroundSignal>::Do(f, at, Track::X); });
			}
			case Action::RemoveSignalAbove:
				return this->Try([&](DoCommandFlags f) { return Command<Commands::RemoveSignal>::Do(f, tile, Track::X); });
			case Action::Ramp: {
				const DiagDirection down = static_cast<DiagDirection>(this->random() % 4);
				return this->Try([&](DoCommandFlags f) { return Command<Commands::BuildRamp>::Do(f, tile, down, TransportType::Rail, RAILTYPE_RAIL, INVALID_ROADTYPE); });
			}
			case Action::RemoveRamp: {
				std::vector<TileIndex> mouths;
				for (TileIndex t : Map::Iterate()) {
					/* The mouths of the lines stay, or no train would go below again. */
					if (IsRampMouthTile(t) && !(TileX(t) == 14 && (TileY(t) == ROWS[0] || TileY(t) == ROWS[2]))) mouths.push_back(t);
				}
				if (mouths.empty()) return false;
				const TileIndex mouth = mouths[this->random() % mouths.size()];
				return this->Try([&](DoCommandFlags f) { return Command<Commands::LandscapeClear>::Do(f.Reset(DoCommandFlag::Auto), mouth); });
			}
			case Action::Dynamite:
				return this->Try([&](DoCommandFlags f) { return Command<Commands::ClearUndergroundArea>::Do(f, tile, end, false); });
			case Action::ConvertBelow:
				return this->Try([&](DoCommandFlags f) { return Command<Commands::ConvertUndergroundRail>::Do(f, tile, end, to, false); });
			case Action::ConvertAbove:
				return this->Try([&](DoCommandFlags f) { return Command<Commands::ConvertRail>::Do(f, tile, end, to, false); });
			case Action::Sell:
				for (const VehicleID &id : this->trains) {
					const Train *t = Train::GetIfValid(id);
					if (t == nullptr || t->owner != _current_company || !t->IsFrontEngine() || !t->IsStoppedInDepot()) continue;
					return this->Try([&](DoCommandFlags f) { return Command<Commands::SellVehicle>::Do(f, id, true, false, ClientID{}); });
				}
				return false;
			case Action::Buy: {
				const size_t before = this->trains.size();
				this->Buy(line, this->AnyStation(), this->AnyStation());
				return this->trains.size() != before;
			}
			case Action::Reverse:
				if (train == nullptr) return false;
				return this->Try([&](DoCommandFlags f) { return Command<Commands::ReverseTrainDirection>::Do(f, train->index, false); });
			case Action::Skip: {
				if (train == nullptr || train->GetNumOrders() == 0) return false;
				const VehicleOrderID next = (train->cur_real_order_index + 1) % train->GetNumOrders();
				return this->Try([&](DoCommandFlags f) { return Command<Commands::SkipToOrder>::Do(f, train->index, next); });
			}
			case Action::StartStop:
				/* Stopped trains are started twice as readily as running ones are stopped. */
				if (train == nullptr || (!train->vehstatus.Test(VehState::Stopped) && coin)) return false;
				return this->Try([&](DoCommandFlags f) { return Command<Commands::StartStopVehicle>::Do(f, train->index, false); });
			case Action::Proceed:
				if (train == nullptr) return false;
				return this->Try([&](DoCommandFlags f) { return Command<Commands::ForceTrainProceed>::Do(f, train->index); });
			case Action::Depot:
				if (train == nullptr) return false;
				return this->Try([&](DoCommandFlags f) { return Command<Commands::SendVehicleToDepot>::Do(f, train->index, coin ? DepotCommandFlags{DepotCommandFlag::Service} : DepotCommandFlags{}, VehicleListIdentifier{}); });
			case Action::Order: {
				const StationID station = this->AnyStation();
				if (train == nullptr || station == StationID::Invalid() || train->GetNumOrders() > 3) return false;
				Order order;
				order.MakeGoToStation(station);
				if (coin) order.SetNonStopType(this->random() % 2 == 0 ? OrderNonStopFlags{OrderNonStopFlag::NonStop} : OrderNonStopFlags{OrderNonStopFlag::GoVia});
				return this->Try([&](DoCommandFlags f) { return Command<Commands::InsertOrder>::Do(f, train->index, 0, order); });
			}
			default: NOT_REACHED();
		}
	}

	/** Let the game run, with passengers coming to every station. */
	void Run(uint ticks, Tally &tally)
	{
		const CargoType passengers = GetCargoTypeByLabel(CT_PASSENGERS);
		for (Station *st : Station::Iterate()) {
			if (st->facilities.Any()) MoveGoodsToStation(passengers, 5, Source{st->town->index, SourceType::Town}, {st});
		}
		std::vector<bool> loading;
		for (VehicleID id : this->trains) {
			const Train *train = Train::GetIfValid(id);
			loading.push_back(train != nullptr && train->current_order.IsType(OT_LOADING));
		}
		for (uint tick = 0; tick < ticks; tick++) {
			CallVehicleTicks();
			UpdateSignalsInBuffer();
			for (uint i = 0; i < loading.size(); i++) {
				const Train *train = Train::GetIfValid(this->trains[i]);
				if (train == nullptr) continue;
				const bool now = train->current_order.IsType(OT_LOADING);
				if (now && !loading[i]) {
					(train->GetMovingFront()->level == MapLevel::Surface ? tally.calls_above : tally.calls_below)++;
				}
				loading[i] = now;
			}
		}
	}
};

/** Play one game and return the savegame after each step. */
std::vector<std::string> Play(uint seed, uint steps, bool as_loaded, Tally &tally)
{
	MixedGame mixed{seed};
	std::vector<std::string> saves;
	for (uint step = 0; step < steps; step++) {
		CAPTURE(seed, step, as_loaded);
		if (as_loaded) DeriveAsAfterLoad();
		const Action action = static_cast<Action>(mixed.random() % static_cast<uint>(Action::End));
		CAPTURE(to_underlying(action));
		if (mixed.Act(action)) tally.done[static_cast<size_t>(action)]++;

		/* Half way the first company buys the other, near the end it goes bankrupt. */
		if (step == steps / 2) {
			ChangeOwnershipOfCompanyItems(mixed.second, mixed.first);
			mixed.joined = true;
		}
		if (step == steps - steps / 8) {
			AutoRestoreBackup local{_local_company, COMPANY_SPECTATOR};
			ChangeOwnershipOfCompanyItems(mixed.first, INVALID_OWNER);
			REQUIRE(Train::Iterate().begin() == Train::Iterate().end());
			REQUIRE(GetUndergroundPieces().empty());
		}
		UpdateSignalsInBuffer();
		REQUIRE(Fault() == "");

		mixed.Run(40, tally);
		REQUIRE(Fault() == "");
		for (const Station *st : Station::Iterate()) {
			if (st->GetPartLevels() == MapLevels{MapLevel::Surface, MapLevel::Underground}) tally.both_levels++;
		}
		saves.push_back(Save());
	}
	return saves;
}

uint Setting(const char *name, uint otherwise)
{
	const char *value = std::getenv(name);
	return value == nullptr ? otherwise : ParseInteger<uint>(value).value_or(otherwise);
}

} // namespace

TEST_CASE("Changes of every kind leave records, stations and counts sound and a loaded game equal", "[underground][station-mixed]")
{
	const uint seeds = Setting("OTTD_MIXED_SEEDS", 6);
	const uint steps = Setting("OTTD_MIXED_STEPS", 200);
	Tally tally;
	Tally again;
	for (uint seed = 1; seed <= seeds; seed++) {
		CAPTURE(seed);
		const std::vector<std::string> played = Play(seed, steps, false, tally);
		const std::vector<std::string> loaded = Play(seed, steps, true, again);
		for (uint step = 0; step < steps; step++) {
			CAPTURE(step);
			REQUIRE((played[step] == loaded[step]));
		}
	}

	/* The games did what the case is about. */
	for (uint action = 0; action < tally.done.size(); action++) {
		CAPTURE(action, tally.done[action]);
		CHECK(tally.done[action] > 0);
	}
	CAPTURE(tally.calls_below, tally.calls_above);
	CHECK(tally.calls_below >= 30);
	CHECK(tally.calls_above >= 15);
	CHECK(tally.both_levels >= 50);
}

TEST_CASE("A count put wrong among the changes is reported", "[underground][station-mixed]")
{
	MixedGame mixed{1};
	CHECK(Fault() == "");
	SECTION("a company's station tiles") {
		mixed.game.company->infrastructure.station++;
		CHECK(Fault() == fmt::format("counts of company {}", mixed.first.base()));
	}
	SECTION("a station's platforms below") {
		for (Station *st : Station::Iterate()) {
			if (st->underground_platforms.IsEmpty()) continue;
			st->underground_platforms.Add(st->underground_platforms.tile + TileDiffXY(0, 1));
			CHECK(Fault() == fmt::format("area of the platforms below of station {}", st->index.base()));
			break;
		}
	}
}
