/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file underground_train_util.h Trains that the game itself moves, tick by tick, over a line that goes underground.
 *
 * A test keeps a TrainGame, builds a TrainLine with the game's own commands, builds and starts a train and ticks the
 * game with TrainGame::RunUntil, looking at the train after every tick.
 */

#ifndef UNDERGROUND_TRAIN_UTIL_H
#define UNDERGROUND_TRAIN_UTIL_H

#include "underground_game_util.h"
#include "underground_ramp_util.h"
#include "../rail_cmd.h"
#include "../pbs.h"
#include "../signal_func.h"
#include "../track_func.h"
#include "../train.h"
#include "../train_cmd.h"
#include "../vehicle_func.h"
#include "../vehicle_cmd.h"
#include "../window_func.h"
#include "../window_gui.h"
#include "../depot_map.h"
#include "../underground/rail_location.h"

/* Standard vehicles of the temperate climate. */
static constexpr EngineID STEAM_ENGINE{0};     ///< Kirby Paul Tank, plain rail.
static constexpr EngineID ELECTRIC_ENGINE{23}; ///< SH '30', electric.
static constexpr EngineID COACH{27};           ///< Passenger wagon, plain rail.

static constexpr std::initializer_list<NWidgetPart> _nested_train_test_widgets = {
	NWidget(WWT_PANEL, Colours::Grey, 0), SetMinimalSize(1, 1), EndContainer(),
};

/** The game asks the main window whether it follows a vehicle it is about to delete. */
struct TrainTestMainWindow : Window {
	static inline WindowDesc desc{WindowPosition::Manual, {}, 0, 0, WindowClass::MainWindow, WindowClass::None, {}, _nested_train_test_widgets};

	TrainTestMainWindow() : Window(desc)
	{
		this->InitNested(0);
		this->viewport = std::make_unique<ViewportData>();
		/* Every tile marked for redrawing is placed in it. */
		this->viewport->zoom = ZoomLevel::Normal;
		this->viewport->width = this->viewport->virtual_width = 640;
		this->viewport->height = this->viewport->virtual_height = 480;
		this->viewport->follow_vehicle = VehicleID::Invalid();
	}
};

/** A running game on an empty flat map of 256 by 256. Everything global is put back when it goes. */
struct TrainGame {
	static constexpr uint SIZE = 256;

	AutoRestoreBackup<GameSettings> settings{_settings_game};
	/* A new game sets every price, and the tests that follow ask for the few they set, the rest nothing. */
	AutoRestoreBackup<Prices> prices{_price};
	AutoRestoreBackup<CompanyID> current{_current_company};
	AutoRestoreBackup<CompanyID> local{_local_company};
	/* A new game sets the date, which decides what may be built in the tests that follow. */
	TimerGameCalendar::Date calendar_date = TimerGameCalendar::date;
	TimerGameCalendar::DateFract calendar_fract = TimerGameCalendar::date_fract;
	TimerGameEconomy::Date economy_date = TimerGameEconomy::date;
	TimerGameEconomy::DateFract economy_fract = TimerGameEconomy::date_fract;
	Company *company;

	/** A game on a map of \c size tiles a side; SIZE unless a test needs room. */
	explicit TrainGame(uint size = SIZE) : company(NewTestGame(size))
	{
		_settings_game.difficulty.vehicle_breakdowns = VehicleBreakdowns::None;
		/* The newest engine here dates from before the game's start, but none is offered to a company made later. */
		for (Engine *e : Engine::IterateType(VehicleType::Train)) e->company_avail.Set(this->company->index);
		new TrainTestMainWindow();
	}

	~TrainGame()
	{
		FlushSignalUpdates();
		UnInitWindowSystem();
		ResetUnderground();
		PoolBase::Clean(PoolType::Normal);
		ResetVehicleHash();
		TimerGameCalendar::SetDate(this->calendar_date, this->calendar_fract);
		TimerGameEconomy::SetDate(this->economy_date, this->economy_fract);
	}

	/** Flat ground everywhere. */
	void Flatten(uint height)
	{
		for (TileIndex tile : Map::Iterate()) SetTileHeight(tile, height);
	}

	/** A train of one engine and some coaches, stopped in a depot. */
	Train *BuildTrain(TileIndex depot, EngineID engine = STEAM_ENGINE, uint coaches = 3)
	{
		auto build = [&](EngineID id) {
			auto [cost, vehicle, capacity, mail, cargo] = Command<Commands::BuildVehicle>::Do(DoCommandFlag::Execute, depot, id, false, INVALID_CARGO, ClientID{});
			INFO(cost.GetErrorMessage().base());
			REQUIRE(cost.Succeeded());
			return Train::Get(vehicle);
		};
		Train *front = build(engine);
		for (uint i = 0; i < coaches; i++) {
			Train *coach = build(COACH);
			if (coach->First() == front) continue;
			REQUIRE(Command<Commands::MoveRailVehicle>::Do(DoCommandFlag::Execute, coach->index, front->Last()->index, false).Succeeded());
		}
		return front;
	}

	/** Press the start button of a train. */
	void Start(const Train *train)
	{
		/* Commands done outside the command queue leave their signal updates waiting. */
		UpdateSignalsInBuffer();
		REQUIRE(Command<Commands::StartStopVehicle>::Do(DoCommandFlag::Execute, train->index, false).Succeeded());
	}

	/** Start a train and send it out of its depot even into a block that is taken. */
	void ForceStart(const Train *train)
	{
		this->Start(train);
		REQUIRE(Command<Commands::ForceTrainProceed>::Do(DoCommandFlag::Execute, train->index).Succeeded());
	}

	/**
	 * Tick the game's vehicles until something holds.
	 * @param done Asked after each tick.
	 * @param look Called after each tick, before \a done.
	 * @param limit Ticks after which the test fails.
	 * @return The ticks it took.
	 */
	template <class Tdone, class Tlook>
	uint RunUntil(Tdone done, Tlook look, uint limit = 30000)
	{
		for (uint ticks = 1; ticks <= limit; ticks++) {
			CallVehicleTicks();
			look();
			if (done()) return ticks;
		}
		FAIL("still not after " << limit << " ticks");
		return limit;
	}

	template <class Tdone>
	uint RunUntil(Tdone done, uint limit = 30000) { return this->RunUntil(done, [] {}, limit); }
};

/** What lies at the far end of a line. */
enum class LineEnd : uint8_t {
	Depot,       ///< The line comes up again and ends in a second depot.
	OpenEnd,     ///< The line comes up again and ends in the open.
	Underground, ///< The line ends below, after the plane.
};

/**
 * A straight line: a depot, rail on the surface, a ramp down, track on the plane, a ramp up, rail and a second depot.
 * Tiles are counted from the first depot, which is tile 0. The ground is flat at the height of the ramps.
 */
struct TrainLine {
	DiagDirection down;      ///< The way from the first depot.
	uint height;             ///< Height of the ground.
	RailType railtype = RAILTYPE_RAIL;
	LineEnd end = LineEnd::Depot;
	uint street = 8;         ///< Tiles of rail between a depot and a mouth.
	uint plane = 10;         ///< Tiles on the plane between the ramps.
	TileIndex start{};       ///< The first depot; set by Build().

	TileIndex Tile(uint i) const { return this->start + static_cast<int>(i) * TileOffsByDiagDir(this->down); }
	uint MouthDown() const { return this->street + 1; }
	/** The mouth of the second ramp; with a line that ends below, its last tile underground. */
	uint MouthUp() const { return this->end == LineEnd::Underground ? this->street + this->height + 1 + this->plane : this->street + 2 * (this->height + 1) + this->plane; }
	/** The last tile of the line. */
	uint Last() const { return this->end == LineEnd::Underground ? this->MouthUp() : this->MouthUp() + this->street + (this->end == LineEnd::Depot ? 1 : 0); }
	/** Whether the line is underground at a tile; a mouth counts, for a vehicle on it is below. */
	bool Below(uint i) const { return i >= this->MouthDown() && i <= this->MouthUp(); }
	MapLocation At(uint i) const { return {this->Below(i) ? MapLevel::Underground : MapLevel::Surface, this->Tile(i)}; }
	Track GetTrack() const { return DiagDirToDiagTrack(this->down); }

	/** The number of a tile of the line. */
	uint IndexOf(TileIndex tile) const
	{
		for (uint i = 0; i <= this->Last(); i++) {
			if (this->Tile(i) == tile) return i;
		}
		FAIL("tile off the line: " << TileX(tile) << ", " << TileY(tile));
		return 0;
	}

	/** Shape the ground and build the line, centred on the map, with the game's commands. */
	void Build(TrainGame &game)
	{
		const uint length = this->Last() + 1;
		REQUIRE(length + 16 < TrainGame::SIZE);
		const uint near = (TrainGame::SIZE - length) / 2;
		const uint from = this->down == DiagDirection::SW || this->down == DiagDirection::SE ? near : TrainGame::SIZE - 1 - near;
		this->start = DiagDirToAxis(this->down) == Axis::X ? TileXY(from, TrainGame::SIZE / 2) : TileXY(TrainGame::SIZE / 2, from);

		const DiagDirection up = ReverseDiagDir(this->down);
		game.Flatten(this->height);
		RaiseEdge(this->Tile(this->MouthDown()), this->down, this->height + 1);
		if (this->end != LineEnd::Underground) RaiseEdge(this->Tile(this->MouthUp()), up, this->height + 1);

		constexpr DoCommandFlags flags{DoCommandFlag::Execute};
		auto rail = [&](uint i) {
			REQUIRE(Command<Commands::BuildRail>::Do(flags, this->Tile(i), this->railtype, this->GetTrack(), false).Succeeded());
		};
		auto depot = [&](uint i, DiagDirection exit) {
			REQUIRE(Command<Commands::BuildRailDepot>::Do(flags, this->Tile(i), this->railtype, exit).Succeeded());
		};

		depot(0, this->down);
		for (uint i = 1; i < this->MouthDown(); i++) rail(i);
		REQUIRE(BuildTestRamp({this->Tile(this->MouthDown()), this->down, this->height}, flags, this->railtype).Succeeded());
		if (this->end != LineEnd::Underground) REQUIRE(BuildTestRamp({this->Tile(this->MouthUp()), up, this->height}, flags, this->railtype).Succeeded());

		const uint plane_from = this->MouthDown() + this->height + 1;
		for (uint i = plane_from; i < plane_from + this->plane; i++) {
			REQUIRE(Command<Commands::BuildUndergroundRail>::Do(flags, this->Tile(i), this->railtype, this->GetTrack()).Succeeded());
		}

		if (this->end == LineEnd::Underground) return;
		for (uint i = this->MouthUp() + 1; i < this->MouthUp() + this->street + 1; i++) rail(i);
		if (this->end == LineEnd::Depot) depot(this->Last(), up);
	}

	/** Whether every part of a train stands hidden in the depot at a tile of the line. */
	bool Inside(const Train *train, uint i) const
	{
		for (const Train *u = train; u != nullptr; u = u->Next()) {
			if (u->track != Track::Depot || u->tile != this->Tile(i)) return false;
		}
		return true;
	}

	/** What holds for every part of a train that moves on the line: where it is, on which level, height and track. */
	void Check(const Train *train) const
	{
		for (const Train *u = train->GetMovingFront(); u != nullptr; u = u->GetMovingNext()) {
			REQUIRE_FALSE(u->vehstatus.Test(VehState::Crashed));
			const uint i = this->IndexOf(u->tile);
			CAPTURE(i, u->x_pos, u->y_pos, u->z_pos, u->index.base());
			if (u->track == Track::Depot) {
				REQUIRE(u->level == MapLevel::Surface);
				continue;
			}
			REQUIRE(u->tile == TileVirtXY(u->x_pos, u->y_pos));
			REQUIRE(u->level == this->At(i).level);
			REQUIRE(u->z_pos == GetRailZ(u->GetLocation(), u->x_pos, u->y_pos));
			REQUIRE(GetRailTypeAt(u->GetLocation()) == this->railtype);
			REQUIRE(GetRailTrackStatus(u->GetLocation()).trackdirs.Test(u->GetVehicleTrackdir()));
			const Train *next = u->GetMovingNext();
			if (next != nullptr && next->track != Track::Depot) {
				const int distance = std::max(std::abs(u->x_pos - next->x_pos), std::abs(u->y_pos - next->y_pos));
				REQUIRE(distance > 0);
				REQUIRE(distance <= u->CalcNextVehicleOffset() + 1);
			}
		}
	}
};

/** Whether a part of a train, out of any depot, stands at a location. */
inline bool Occupied(std::initializer_list<const Train *> trains, MapLocation location)
{
	for (const Train *train : trains) {
		for (const Train *u = train; u != nullptr; u = u->Next()) {
			if (u->track != Track::Depot && u->GetLocation() == location) return true;
		}
	}
	return false;
}

/** With no signals a train keeps reserved just the track it stands on; the depots at the ends have their own rule. */
inline void CheckReservedUnder(const TrainLine &line, std::initializer_list<const Train *> trains)
{
	for (uint i = 1; i < line.Last(); i++) {
		const MapLocation location = line.At(i);
		const MapLocation other{line.Below(i) ? MapLevel::Surface : MapLevel::Underground, location.tile};
		CAPTURE(i);
		REQUIRE(GetReservedTrackbits(location) == (Occupied(trains, location) ? TrackBits{line.GetTrack()} : TrackBits{}));
		REQUIRE(GetReservedTrackbits(other).None());
	}
}

/** Run a train until it holds, then stand it where it is. */
template <class Tdone>
inline void StopTrainWhen(TrainGame &game, Train *train, Tdone done)
{
	game.RunUntil(done);
	train->vehstatus.Set(VehState::Stopped);
	train->cur_speed = 0;
}

#endif /* UNDERGROUND_TRAIN_UTIL_H */
