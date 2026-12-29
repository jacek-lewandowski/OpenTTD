/*
 * Lab code for measurements, never part of the game: fork/tools/underground_lab.py adds it to console_cmds.cpp of
 * a scratch build. The command 'lab' does what the measurements' start scripts need and the game has no command for.
 */
#include "train.h"
#include "rail_cmd.h"
#include "rail_map.h"
#include "signal_func.h"
#include "rail.h"
#include "cargotype.h"
#include "order_base.h"
#include "order_cmd.h"
#include "rail_map.h"
#include "station_base.h"
#include "tunnelbridge_map.h"
#include "vehicle_cmd.h"
#include "underground/rail_location.h"
#include <cstdio>

/** The front of a train of the game that carries passengers, which 'lab train' copies. */
static VehicleID _lab_train = VehicleID::Invalid();

/** The first such train, of an add-on engine where there is one, whose company the console then builds as. */
static bool LabPick()
{
	const Train *best = nullptr;
	for (const Train *t : Train::Iterate()) {
		if (!t->IsFrontEngine()) continue;
		bool passengers = false;
		for (const Train *u = t; u != nullptr; u = u->Next()) {
			passengers |= u->cargo_cap > 0 && IsCargoInClass(u->cargo_type, CargoClass::Passengers);
		}
		if (!passengers) continue;
		if (best == nullptr || (best->engine_type.base() < t->engine_type.base())) best = t;
	}
	if (best == nullptr) return false;
	_lab_train = best->index;
	SetLocalCompany(best->owner);
	const RailTypeLabel label = GetRailTypeInfo(*best->railtypes.begin())->label;
	IConsolePrint(CC_DEFAULT, "lab: picked train {} of company {}, {} units long, rail type {}", best->unitnumber, best->owner,
			(best->gcache.cached_total_length + TILE_SIZE - 1) / TILE_SIZE, std::string(label.begin(), label.end()));
	return true;
}

void LabSurfaceQueries(std::FILE *out, int scale);

/** 'lab company|mouth <x> <y>', 'lab start', 'lab pick|depot|train ...', 'lab queries <file> <scale>'. @copydoc IConsoleCmdProc */
static bool ConLab(std::span<std::string_view> argv)
{
	if (argv.size() < 2) return false;
	auto number = [&](size_t i) { return static_cast<uint>(ParseInteger(argv[i]).value_or(0)); };
	if (argv[1] == "company" && argv.size() == 4) {
		/* Build as the company that owns this tile. */
		SetLocalCompany(GetTileOwner(TileXY(number(2), number(3))));
		IConsolePrint(CC_DEFAULT, "lab: company {}", _local_company);
		return true;
	}
	if (argv[1] == "mouth" && argv.size() == 4) {
		/* Free a tile of its rail, for a ramp's mouth. */
		AutoRestoreBackup<CompanyID> company(_current_company, _local_company);
		const CommandCost cost = Command<Commands::RemoveRail>::Do(DoCommandFlag::Execute, TileXY(number(2), number(3)), Track::X);
		UpdateSignalsInBuffer();
		IConsolePrint(CC_DEFAULT, "lab: mouth {}", cost.Succeeded() ? "freed" : "NOT freed");
		return true;
	}
	if (argv[1] == "pick") {
		if (!LabPick()) IConsolePrint(CC_DEFAULT, "lab: no passenger train to pick");
		return true;
	}
	if (argv[1] == "depot" && argv.size() == 6) {
		/* 'lab depot <x> <y> <ne|se|sw|nw> <label>': a depot and two tiles of track out of it, for a mouth beyond. */
		static const std::string_view ways[] = {"ne", "se", "sw", "nw"};
		const DiagDirection way = static_cast<DiagDirection>(std::ranges::find(ways, argv[4]) - std::begin(ways));
		RailTypeLabel name;
		std::ranges::copy(argv[5].substr(0, name.size()), name.begin());
		const RailType railtype = GetRailTypeByLabel(name);
		const TileIndex tile = TileXY(number(2), number(3));
		AutoRestoreBackup<CompanyID> company(_current_company, _local_company);
		CommandCost cost = Command<Commands::BuildRailDepot>::Do(DoCommandFlag::Execute, tile, railtype, way);
		for (int i = 1; i <= 2 && cost.Succeeded(); i++) {
			cost = Command<Commands::BuildRail>::Do(DoCommandFlag::Execute, tile + i * TileOffsByDiagDir(way), railtype, DiagDirToDiagTrack(way), false);
		}
		UpdateSignalsInBuffer();
		IConsolePrint(CC_DEFAULT, "lab: depot {}", cost.Succeeded() ? "built" : "NOT built");
		return true;
	}
	if (argv[1] == "train" && argv.size() == 8) {
		/* 'lab train <depot x> <y> <station x> <y> <station x> <y>': a copy of the picked train, ordered between two stations underground. */
		AutoRestoreBackup<CompanyID> company(_current_company, _local_company);
		const auto [cost, id] = Command<Commands::CloneVehicle>::Do(DoCommandFlag::Execute, TileXY(number(2), number(3)), _lab_train, false);
		if (cost.Failed()) {
			IConsolePrint(CC_DEFAULT, "lab: train NOT bought");
			return true;
		}
		const Train *train = Train::Get(id);
		while (train->GetNumOrders() > 0) Command<Commands::DeleteOrder>::Do(DoCommandFlag::Execute, id, 0);
		for (size_t i = 4; i < 8; i += 2) {
			Order order;
			order.MakeGoToStation(GetRailStationAt({MapLevel::Underground, TileXY(number(i), number(i + 1))}));
			Command<Commands::InsertOrder>::Do(DoCommandFlag::Execute, id, train->GetNumOrders(), order);
		}
		const CommandCost started = Command<Commands::StartStopVehicle>::Do(DoCommandFlag::Execute, id, false);
		IConsolePrint(CC_DEFAULT, "lab: train {} {}, {} orders", train->unitnumber, started.Succeeded() ? "started" : "NOT started", train->GetNumOrders());
		return true;
	}
	if (argv[1] == "start") {
		uint started = 0;
		for (Train *t : Train::Iterate()) {
			if (!t->IsFrontEngine() || t->track != Track::Depot || !t->vehstatus.Test(VehState::Stopped)) continue;
			t->vehstatus.Reset(VehState::Stopped);
			started++;
		}
		IConsolePrint(CC_DEFAULT, "lab: started {} trains", started);
		return true;
	}
	if (argv[1] == "queries" && argv.size() == 4) {
		std::FILE *out = std::fopen(std::string(argv[2]).c_str(), "w");
		if (out == nullptr) return false;
		LabSurfaceQueries(out, static_cast<int>(number(3)));
		std::fclose(out);
		IConsolePrint(CC_DEFAULT, "lab: queries done");
		return true;
	}
	return false;
}
