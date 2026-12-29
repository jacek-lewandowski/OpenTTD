/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file underground_sl.cpp Code handling saving and loading of what lies underground: the pieces, and which vehicles are
 * down there. No chunk of the unmodified game changes, so a game with nothing underground is saved as that game saves it.
 */

#include "../stdafx.h"

#include "saveload.h"
#include "saveload_error.hpp"

#include "../underground/underground_map.h"
#include "../underground/underground_ramp.h"
#include "../underground/ramp_mouth_map.h"
#include "../underground/rail_location.h"
#include "../rail_map.h"
#include "../tile_map.h"
#include "../train.h"
#include "../water_map.h"

#include "table/strings.h"

#include "../safeguards.h"

namespace {

/** One record of the chunk. */
struct UndergroundRecord {
	MapLocation location{};
	UndergroundPiece piece{};
};

constexpr size_t ROAD = to_underlying(RoadTramType::Road);
constexpr size_t TRAM = to_underlying(RoadTramType::Tram);

/*
 * READ OUTSIDE: the UGPC chunk is read by the releases on the other players' computers, older and newer. Fields are
 * found by name: none is renamed, retyped or given another meaning. A later release may add one, which it writes only
 * while some piece uses it, because an older one refuses a game with a field it does not know.
 */
const SaveLoad _underground_piece_desc[] = {
	SaveLoad::Variable<VarFileType::U8>("level", SLE_OBJECT_ADDRESS(UndergroundRecord, location.level)),
	SaveLoad::Variable<VarFileType::U32>("tile", SLE_OBJECT_ADDRESS(UndergroundRecord, location.tile)),
	SaveLoad::Variable<VarFileType::U8>("kind", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.kind)),
	SaveLoad::Variable<VarFileType::U8>("rail_tracks", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.rail.tracks)),
	SaveLoad::Variable<VarFileType::U8>("rail_type", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.rail.type)),
	SaveLoad::Variable<VarFileType::U8>("rail_owner", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.rail.owner)),
	SaveLoad::Variable<VarFileType::U8>("rail_reservation", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.rail.reservation)),
	SaveLoad::Variable<VarFileType::U16>("signals", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.rail.signals)),
	SaveLoad::Variable<VarFileType::U16>("green", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.rail.green)),
	SaveLoad::Variable<VarFileType::U32>("signal_types", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.rail.signal_types)),
	SaveLoad::Variable<VarFileType::U8>("semaphores", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.rail.semaphores)),
	SaveLoad::Variable<VarFileType::U8>("road_bits", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.road[ROAD].bits)),
	SaveLoad::Variable<VarFileType::U8>("road_type", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.road[ROAD].type)),
	SaveLoad::Variable<VarFileType::U8>("road_owner", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.road[ROAD].owner)),
	SaveLoad::Variable<VarFileType::U8>("tram_bits", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.road[TRAM].bits)),
	SaveLoad::Variable<VarFileType::U8>("tram_type", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.road[TRAM].type)),
	SaveLoad::Variable<VarFileType::U8>("tram_owner", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.road[TRAM].owner)),
	SaveLoad::Variable<VarFileType::U16>("station", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.station)),
	SaveLoad::Variable<VarFileType::U8>("stop_type", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.stop_type)),
	SaveLoad::Variable<VarFileType::U8>("ramp_down", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.ramp_down)),
	SaveLoad::Variable<VarFileType::U8>("ramp_top", SLE_OBJECT_ADDRESS(UndergroundRecord, piece.ramp_top)),
};

/**
 * Read the header of a chunk of the underground, for a load and for the preview of the load dialog alike.
 * A field of a later release is refused, as skipping it would drop it for good at the next save.
 */
std::vector<SaveLoad> ReadUndergroundHeader(const SaveLoadTable &desc)
{
	std::vector<SaveLoad> slt = SlTableHeader(desc);
	if (std::ranges::any_of(slt, [](const SaveLoad &field) { return field.conv.mem == VarMemType::Null; })) {
		SlError(STR_GAME_SAVELOAD_ERROR_TOO_NEW_SAVEGAME);
	}
	return slt;
}

/** The pieces. Left out while nothing is underground, so that such a game stays one the unmodified game opens. */
struct UGPCChunkHandler : ChunkHandler {
	UGPCChunkHandler() : ChunkHandler("UGPC", ChunkType::Table) {}

	bool ShouldSave() const override
	{
		return !GetUndergroundPieces().empty();
	}

	void Save() const override
	{
		SlTableHeader(_underground_piece_desc);

		uint index = 0;
		for (const auto &[location, piece] : GetUndergroundPieces()) {
			UndergroundRecord record{location, piece};
			SlSetArrayIndex(index++);
			SlObject(&record, _underground_piece_desc);
		}
	}

	void Load() const override
	{
		const std::vector<SaveLoad> slt = ReadUndergroundHeader(_underground_piece_desc);

		while (SlIterateArray() != -1) {
			UndergroundRecord record;
			SlObject(&record, slt);

			/* Before anything converts or uses it; what a sound record holds is judged after loading. */
			if (!IsUndergroundRecordSound(record.location, record.piece)) SlErrorCorrupt("Invalid underground record");
			MakeUndergroundPiece(record.location) = record.piece;
		}
	}

	/*
	 * A refused load ends the running game, so the load dialog asks about each record what loading asks. It has no
	 * map, stations or add-ons, so whether a tile is on the map, a ramp whole, the station of a platform a rail station
	 * of its owner and a road type no tram is left to the load.
	 */
	void LoadCheck(size_t) const override
	{
		const std::vector<SaveLoad> slt = ReadUndergroundHeader(_underground_piece_desc);

		bool supported = true;
		while (SlIterateArray() != -1) {
			UndergroundRecord record;
			SlObject(&record, slt);

			if (!IsUndergroundPieceSound(record.location.level, record.piece)) SlErrorCorrupt("Invalid underground record");
			supported &= IsUndergroundPieceSupported(record.location.level, record.piece);
		}
		/* After all records, as loading judges this only once every record was found sound. */
		if (!supported) SlError(STR_GAME_SAVELOAD_ERROR_TOO_NEW_SAVEGAME);
	}
};

/** One record of the chunk of vehicles. */
struct UndergroundVehicleRecord {
	VehicleID vehicle{};
	MapLevel level{};
};

/*
 * READ OUTSIDE: the UGVH chunk is read by the releases on the other players' computers, older and newer, under the rules
 * of UGPC. A vehicle without a record is on the surface.
 */
const SaveLoad _underground_vehicle_desc[] = {
	SaveLoad::Variable<VarFileType::U32>("vehicle", SLE_OBJECT_ADDRESS(UndergroundVehicleRecord, vehicle)),
	SaveLoad::Variable<VarFileType::U8>("level", SLE_OBJECT_ADDRESS(UndergroundVehicleRecord, level)),
};

/**
 * Judge a record as far as it can be without the vehicle it names.
 * @param record The record.
 * @param[in,out] seen The vehicles of the records read so far.
 */
void CheckVehicleRecord(const UndergroundVehicleRecord &record, std::set<VehicleID> &seen)
{
	/* The surface has no records, and the format has no level past its bits. */
	if (record.level == MapLevel::Surface || to_underlying(record.level) >= (1U << MAP_LEVEL_BITS)) SlErrorCorrupt("Invalid underground vehicle record");
	if (!seen.insert(record.vehicle).second) SlErrorCorrupt("Invalid underground vehicle record");
}

/** The levels of the vehicles that are not on the surface. Left out while there are none, as UGPC is. */
struct UGVHChunkHandler : ChunkHandler {
	UGVHChunkHandler() : ChunkHandler("UGVH", ChunkType::Table) {}

	bool ShouldSave() const override
	{
		for (const Vehicle *v : Vehicle::Iterate()) {
			if (v->level != MapLevel::Surface) return true;
		}
		return false;
	}

	void Save() const override
	{
		SlTableHeader(_underground_vehicle_desc);

		uint index = 0;
		for (const Vehicle *v : Vehicle::Iterate()) {
			if (v->level == MapLevel::Surface) continue;
			UndergroundVehicleRecord record{v->index, v->level};
			SlSetArrayIndex(index++);
			SlObject(&record, _underground_vehicle_desc);
		}
	}

	/*
	 * The vehicles are loaded already, as their chunk comes first. So each has its level before anything of the game
	 * asks what lies under it; AreVehiclesOnTheirLevel then judges the places.
	 */
	void Load() const override
	{
		const std::vector<SaveLoad> slt = ReadUndergroundHeader(_underground_vehicle_desc);

		std::set<VehicleID> seen;
		bool supported = true;
		while (SlIterateArray() != -1) {
			UndergroundVehicleRecord record;
			SlObject(&record, slt);
			CheckVehicleRecord(record, seen);

			Vehicle *v = Vehicle::GetIfValid(record.vehicle);
			if (v == nullptr) SlErrorCorrupt("Invalid underground vehicle record");
			/* Only trains go down in this release, and only one level. */
			if (record.level != MapLevel::Underground || v->type != VehicleType::Train) {
				supported = false;
				continue;
			}
			v->level = record.level;
		}
		if (!supported) SlError(STR_GAME_SAVELOAD_ERROR_TOO_NEW_SAVEGAME);
	}

	/* The preview loads no vehicles, so what a record says about its vehicle is left to the load. */
	void LoadCheck(size_t) const override
	{
		const std::vector<SaveLoad> slt = ReadUndergroundHeader(_underground_vehicle_desc);

		std::set<VehicleID> seen;
		bool supported = true;
		while (SlIterateArray() != -1) {
			UndergroundVehicleRecord record;
			SlObject(&record, slt);
			CheckVehicleRecord(record, seen);
			supported &= record.level == MapLevel::Underground;
		}
		if (!supported) SlError(STR_GAME_SAVELOAD_ERROR_TOO_NEW_SAVEGAME);
	}
};

const UGPCChunkHandler UGPC;
const UGVHChunkHandler UGVH;
const ChunkHandlerRef underground_chunk_handlers[] = {
	UGPC,
	UGVH,
};

} // namespace

extern const ChunkHandlerTable _underground_chunk_handlers(underground_chunk_handlers);

/**
 * Whether a train below stands where the pieces carry it: on track of a piece, at the place and height that its
 * position names. Depots, tunnels and bridges are of the surface only.
 */
static bool IsTrainBelowInPlace(const Train *t)
{
	if (t->tile.base() >= Map::Size() || t->tile != TileVirtXY(t->x_pos, t->y_pos)) return false;
	const UndergroundPiece *piece = GetUndergroundPiece(t->GetLocation());
	if (piece == nullptr || t->track.Count() != 1 || !piece->rail.tracks.All(t->track)) return false;
	return t->z_pos == GetRailZ(t->GetLocation(), t->x_pos, t->y_pos);
}

/**
 * Whether a train that claims to be on the surface can be: a train whose record of being below is lost stands on a
 * mouth, or over the track it is really on, where the surface has none or lies at another height. Elsewhere the surface
 * is not judged here.
 */
static bool IsTrainAboveInPlace(const Train *t)
{
	if (t->tile.base() >= Map::Size()) return false;
	if (IsRampMouthTile(t->tile)) return false;
	if (t->track == Track::Depot || t->track == Track::Wormhole) return true;

	const UndergroundPiece *piece = GetUndergroundPiece({MapLevel::Underground, t->tile});
	if (piece == nullptr || piece->rail.tracks.None()) return true;
	/* With track on both levels the height tells them apart; CheckGroundVehiclesAtCorrectZ would stop the game over it. */
	if (TrackdirBitsToTrackBits(GetRailTrackStatus(OnSurface(t->tile)).trackdirs).Any(t->track)) {
		return t->z_pos == GetRailZ(OnSurface(t->tile), t->x_pos, t->y_pos);
	}
	/* A precaution for a wreck lying on water: the sea takes no track from under a train, so none is known to. */
	return t->vehstatus.Test(VehState::Crashed) && IsTileType(t->tile, TileType::Water);
}

/**
 * Whether every train of a loaded game stands on the level the savegame gives it. A train off its track stops the game
 * in any code that asks what it stands on, so a game with one is refused.
 * @return \c false if the savegame is damaged.
 */
bool AreVehiclesOnTheirLevel()
{
	for (const Train *t : Train::Iterate()) {
		if (t->level == MapLevel::Surface) {
			/* A game without anything underground is not judged: an old one may still have to be converted. */
			if (!GetUndergroundPieces().empty() && !IsTrainAboveInPlace(t)) return false;
		} else if (!IsTrainBelowInPlace(t)) {
			return false;
		}
	}
	return true;
}
