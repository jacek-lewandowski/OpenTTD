/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_map.cpp Storage of the underground pieces. */

#include "../stdafx.h"
#include "underground_map.h"
#include "../map_func.h"
#include "../newgrf_commons.h"
#include "../road_type.h"
#include "../road_func.h"
#include "../signal_func.h"
#include "../track_func.h"

#include "../safeguards.h"

/** Ordered, so every computer of a network game walks the pieces alike. */
static std::map<MapLocation, UndergroundPiece> _underground_pieces;

extern std::vector<LabelObject<RoadTypeLabel>> _roadtype_list;

/**
 * Get what is built at a location.
 * @param loc Location below the surface.
 * @return The piece, or \c nullptr if nothing is built there.
 */
const UndergroundPiece *GetUndergroundPiece(MapLocation loc)
{
	auto it = _underground_pieces.find(loc);
	return it == _underground_pieces.end() ? nullptr : &it->second;
}

/**
 * Get the piece at a location to change it, adding an empty one if there is none. Commands change pieces through
 * ChangeUndergroundPiece, so that their owners' counts follow.
 * @param loc Location below the surface; the surface lives in the map arrays.
 * @return The piece.
 */
UndergroundPiece &MakeUndergroundPiece(MapLocation loc)
{
	assert(loc.level != MapLevel::Surface);
	return _underground_pieces[loc];
}

/**
 * Forget what is built at a location.
 * @param loc The location.
 */
void RemoveUndergroundPiece(MapLocation loc)
{
	_underground_pieces.erase(loc);
}

/**
 * Get all pieces.
 * @return The pieces in the order of their locations.
 */
const std::map<MapLocation, UndergroundPiece> &GetUndergroundPieces()
{
	return _underground_pieces;
}

/**
 * The bits of a track that surface rail keeps for the signals facing some ways, or for those that show green.
 * @param track The track.
 * @param trackdirs The ways, of this and maybe of other tracks.
 * @return Of the bits of SignalOnTrack, those of the given ways.
 */
uint8_t GetSignalBits(Track track, TrackdirBits trackdirs)
{
	uint8_t bits = 0;
	for (Trackdir trackdir : TrackToTrackdirBits(track)) {
		if (trackdirs.Test(trackdir)) bits |= SignalAlongTrackdir(trackdir);
	}
	return bits;
}

/**
 * Whether signals stand only where the commands put them: on tracks that do not cross, green, of a type and
 * semaphores only where they stand. The type of a signal and its track are used as indexes.
 * @param rail A rail part with tracks.
 */
static bool AreUndergroundSignalsSound(const UndergroundRail &rail)
{
	if ((rail.signals.base() & ~TrackBitsToTrackdirBits(rail.tracks).base()) != 0) return false;
	if (rail.signals.Any() && TracksOverlap(rail.tracks)) return false;
	if ((rail.green.base() & ~rail.signals.base()) != 0) return false;

	uint32_t types = rail.signal_types;
	TrackBits semaphores = rail.semaphores;
	for (Track track : rail.tracks) {
		if (rail.signals.Any(TrackToTrackdirBits(track))) {
			if (GB(rail.signal_types, to_underlying(track) * 3, 3) >= to_underlying(SignalType::End)) return false;
			SB(types, to_underlying(track) * 3, 3, 0);
			semaphores.Reset(track);
		}
	}
	return types == 0 && semaphores.base() == 0;
}

/**
 * Whether a record of a savegame can be kept and used at all: its level exists, and each part it has can be looked
 * up by its type, owner and pieces. What a sound record holds is judged by IsUndergroundPieceSupported.
 * The load dialog asks this without a map; IsUndergroundRecordSound asks about the tile too.
 * @param level Level of the record.
 * @param piece What the record holds there.
 * @return \c false if the record is damaged.
 */
bool IsUndergroundPieceSound(MapLevel level, const UndergroundPiece &piece)
{
	if (level == MapLevel::Surface || to_underlying(level) >= (1U << MAP_LEVEL_BITS)) return false;

	/* The direction of a ramp is used as an index. */
	if (piece.kind == UndergroundKind::Ramp && !IsValidDiagDirection(piece.ramp_down)) return false;

	/* IsValid would not do: neither set of pieces names an end, so it takes any byte. */
	if ((piece.rail.tracks.base() & ~TRACK_BIT_ALL.base()) != 0) return false;
	/* Only a company owns rail; CheckOwnership stops the game for a town or a number that is no owner. */
	if (piece.rail.tracks.Any() && (piece.rail.type >= RAILTYPE_END || piece.rail.owner.base() >= MAX_COMPANIES)) return false;
	if (piece.rail.tracks.Any() && !AreUndergroundSignalsSound(piece.rail)) return false;
	/* Only track is reserved, and never two tracks that cross. */
	if ((piece.rail.reservation.base() & ~piece.rail.tracks.base()) != 0 || TracksOverlap(piece.rail.reservation)) return false;

	return std::ranges::all_of(piece.road, [](const UndergroundRoad &road) {
		if ((road.bits.base() & ~ROAD_ALL.base()) != 0) return false;
		if (road.bits.None()) return true;
		return road.type < ROADTYPE_END && (road.owner.base() < MAX_COMPANIES || road.owner == OWNER_TOWN || road.owner == OWNER_NONE);
	});
}

/**
 * Whether a record can be kept and used on the loaded map.
 * @param loc Location of the record.
 * @param piece What the record holds there.
 * @return \c false if the record is damaged.
 */
bool IsUndergroundRecordSound(MapLocation loc, const UndergroundPiece &piece)
{
	return loc.tile.base() < Map::Size() && IsUndergroundPieceSound(loc.level, piece);
}

/**
 * Whether this build has the commands for everything underground; a game with more must be refused.
 * A release that adds a command for one of these things takes it out here, and has IsUndergroundPieceSound check
 * the values that it then looks things up by.
 * @param level Level of the piece.
 * @param piece The piece.
 * @return \c false if it is another kind than plain, ramp or platform, a ramp that carries nothing, rail with road or tram,
 * a road of a town, a platform without a station, with signals or with another track than one along an axis, holds a
 * station without being a platform, or lies on another level.
 */
bool IsUndergroundPieceSupported(MapLevel level, const UndergroundPiece &piece)
{
	if (level != MapLevel::Underground) return false;
	if (piece.kind != UndergroundKind::Plain && piece.kind != UndergroundKind::Ramp && piece.kind != UndergroundKind::Platform) return false;
	const bool has_road = std::ranges::any_of(piece.road, [](const UndergroundRoad &road) { return road.bits.Any(); });
	/* A mouth takes what it shows from the piece below it. */
	if (piece.kind == UndergroundKind::Ramp && piece.rail.tracks.None() && !has_road) return false;
	if (piece.rail.tracks.Any() && has_road) return false;
	/* No command of this build gives a town anything underground. */
	if (std::ranges::any_of(piece.road, [](const UndergroundRoad &road) { return road.bits.Any() && road.owner == OWNER_TOWN; })) return false;
	/* A platform is one straight track of a station, without signals. Which station is asked once stations are loaded. */
	if (piece.kind == UndergroundKind::Platform) {
		return piece.station != StationID::Invalid() && piece.rail.signals.None() &&
				(piece.rail.tracks == TrackBits{Track::X} || piece.rail.tracks == TrackBits{Track::Y});
	}
	return piece.station == StationID::Invalid();
}

/**
 * Whether everything underground is something this build supports.
 * @return \c false if the game must be refused.
 */
bool IsUndergroundSupported()
{
	return std::ranges::all_of(_underground_pieces, [](const auto &entry) {
		return IsUndergroundPieceSupported(entry.first.level, entry.second);
	});
}

/**
 * Whether each underground road holds a road type and each tramway a tram type. Which numbers are trams is told by the
 * list of types that the savegame keeps, so this asks before the types of the loaded add-ons take their numbers, which
 * keeps a road a road.
 * @return \c false if the savegame is damaged.
 */
bool AreUndergroundRoadTypesInPlace()
{
	return std::ranges::all_of(_underground_pieces, [](const auto &entry) {
		for (RoadTramType rtt : ROADTRAMTYPES_ALL) {
			const UndergroundRoad &road = entry.second.road[to_underlying(rtt)];
			if (road.bits.Any() && (road.type >= _roadtype_list.size() || RoadTramType{_roadtype_list[road.type].subtype} != rtt)) return false;
		}
		return true;
	});
}

/**
 * Give the underground track the rail type numbers of the loaded add-ons.
 * @param conversion_map New number by old number.
 */
void ConvertUndergroundRailTypes(std::span<const RailType> conversion_map)
{
	for (auto &[loc, piece] : _underground_pieces) {
		if (piece.rail.tracks.Any()) piece.rail.type = conversion_map[piece.rail.type];
	}
}

/**
 * Give the underground roads and tramways the road type numbers of the loaded add-ons.
 * @param conversion_map New number by old number.
 */
void ConvertUndergroundRoadTypes(std::span<const RoadType> conversion_map)
{
	for (auto &[loc, piece] : _underground_pieces) {
		for (UndergroundRoad &road : piece.road) {
			if (road.bits.Any()) road.type = conversion_map[road.type];
		}
	}
}

/** Forget everything underground, for a new or loaded map. */
void ResetUnderground()
{
	_underground_pieces.clear();
}
