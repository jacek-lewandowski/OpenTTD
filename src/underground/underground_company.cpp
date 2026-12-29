/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_company.cpp What companies own underground: the counts they pay for, buy-out and bankruptcy. */

#include "../stdafx.h"
#include "underground_company.h"
#include "underground_ramp.h"
#include "underground_station.h"
#include "../company_base.h"
#include "../company_func.h"
#include "../signal_func.h"
#include "../station_base.h"
#include "../company_gui.h"
#include "../core/backup_type.hpp"
#include "../economy_type.h"
#include "../road_func.h"
#include "../track_func.h"
#include "../viewport_func.h"

#include "../safeguards.h"

/**
 * Add what a piece holds to the infrastructure of its owners, or take it away. Each tile counts as a tile of a tunnel:
 * TUNNELBRIDGE_TRACKBIT_FACTOR times the same track or road in the open, a tile of a ramp too.
 * @param piece The piece.
 * @param sign 1 to add, -1 to take away.
 */
void CountUndergroundPiece(const UndergroundPiece &piece, int sign)
{
	if (piece.rail.tracks.Any()) {
		Company *c = Company::GetIfValid(piece.rail.owner);
		if (c != nullptr) {
			const uint tracks = piece.rail.tracks.Count();
			const uint pieces = TracksOverlap(piece.rail.tracks) ? tracks * tracks : tracks;
			c->infrastructure.rail[piece.rail.type] += sign * static_cast<int>(pieces * TUNNELBRIDGE_TRACKBIT_FACTOR);
			/* A signal counts as on the surface, one for each way it faces. */
			c->infrastructure.signal += sign * static_cast<int>(piece.rail.signals.Count());
			/* A tile of a platform is a station tile too. */
			if (piece.kind == UndergroundKind::Platform) c->infrastructure.station += sign;
			DirtyCompanyInfrastructureWindows(c->index);
		}
	}
	for (const UndergroundRoad &road : piece.road) {
		if (road.bits.Any()) UpdateCompanyRoadInfrastructure(road.type, road.owner, sign * static_cast<int>(road.bits.Count() * TUNNELBRIDGE_TRACKBIT_FACTOR));
	}
}

/** Add everything underground to counts that have just been reset, as after loading. */
void CountUndergroundInfrastructure()
{
	for (const auto &[loc, piece] : GetUndergroundPieces()) CountUndergroundPiece(piece, 1);
}

/** Remove the ramps of a company's rail, each as a whole with its mouth. */
static void RemoveRailRamps(Owner owner)
{
	std::set<TileIndex> mouths;
	for (const auto &[loc, piece] : GetUndergroundPieces()) {
		if (piece.kind == UndergroundKind::Ramp && piece.rail.tracks.Any() && piece.rail.owner == owner) mouths.insert(FindRampMouth(loc.tile));
	}
	AutoRestoreBackup company(_current_company, owner);
	for (TileIndex mouth : mouths) ClearRamp(mouth, DoCommandFlags{DoCommandFlag::Execute, DoCommandFlag::Bankrupt});
}

/**
 * Hand what a company has underground to its buyer. Without one its rail goes, ramps and mouths with it, and its roads
 * and tramways stay without an owner, as on the surface.
 * @param old_owner The company that goes.
 * @param new_owner The buyer, or INVALID_OWNER.
 */
void ChangeUndergroundOwner(Owner old_owner, Owner new_owner)
{
	const bool removed = new_owner == INVALID_OWNER;
	if (removed) RemoveRailRamps(old_owner);

	std::vector<MapLocation> owned; // collected first, as a piece may go away
	for (const auto &[loc, piece] : GetUndergroundPieces()) {
		const bool rail = piece.rail.tracks.Any() && piece.rail.owner == old_owner;
		if (rail || std::ranges::any_of(piece.road, [&](const UndergroundRoad &road) { return road.bits.Any() && road.owner == old_owner; })) owned.push_back(loc);
	}

	std::set<StationID> stations; // those that lose platforms
	for (MapLocation loc : owned) {
		ChangeUndergroundPiece(loc, [&](UndergroundPiece &piece) {
			if (piece.rail.tracks.Any() && piece.rail.owner == old_owner) {
				if (removed) {
					/* A platform goes with its rail: there is no platform without track. */
					if (piece.kind == UndergroundKind::Platform) {
						stations.insert(piece.station);
						piece.kind = UndergroundKind::Plain;
						piece.station = StationID::Invalid();
					}
					piece.rail = {};
				} else {
					piece.rail.owner = new_owner;
				}
			}
			for (UndergroundRoad &road : piece.road) {
				if (road.bits.Any() && road.owner == old_owner) road.owner = removed ? OWNER_NONE : new_owner;
			}
		});
		MarkTileDirtyByTile(loc.tile);
	}

	for (StationID station : stations) UpdateUndergroundStation(Station::Get(station), false);

	/* What the route search keeps of a mouth depends on the owner of the street in front of it as well, and that may
	 * change with no piece below changing. The caller hands over the surface next, before any train searches. */
	if (!GetUndergroundPieces().empty()) YapfNotifyTrackLayoutChange(INVALID_TILE, Track::Invalid);
}

/**
 * Have every signal a company has underground brought up to date, after it bought track that may join its blocks.
 * @param owner The company.
 */
void AddUndergroundSignalsToBuffer(Owner owner)
{
	for (const auto &[loc, piece] : GetUndergroundPieces()) {
		if (piece.rail.owner != owner) continue;
		for (Track track : piece.rail.tracks) {
			if (piece.rail.signals.Any(TrackToTrackdirBits(track))) AddTrackToSignalBuffer(loc, track, owner);
		}
	}
}
