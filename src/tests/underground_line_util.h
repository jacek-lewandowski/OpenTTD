/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_line_util.h A straight line of track that goes underground through a ramp. */

#ifndef UNDERGROUND_LINE_UTIL_H
#define UNDERGROUND_LINE_UTIL_H

#include "../rail_cmd.h"
#include "../track_func.h"
#include "underground_ramp_util.h"

/**
 * Rail on the surface in front of a mouth, its ramp, and rail on the plane beyond, all on one straight line.
 * The ground is flat at the height of the ramp but for the slope of its mouth.
 */
struct TestLine {
	TestRamp ramp;
	uint street; ///< Surface tiles in front of the mouth.
	uint plane;  ///< Tiles on the plane beyond the ramp.

	/** The surface tile \c i tiles in front of the mouth, from 1. */
	MapLocation Front(uint i) const { return OnSurface(this->ramp.mouth - static_cast<int>(i) * TileOffsByDiagDir(this->ramp.down)); }
	/** The location \c i tiles into the line underground: 0 is the mouth, 1 to the height the ramp, then the plane. */
	MapLocation Under(uint i) const { return {MapLevel::Underground, this->ramp.Tile(i)}; }
	/** The last location of the line underground. */
	uint Last() const { return this->ramp.height + this->plane; }
	Track GetTrack() const { return DiagDirToDiagTrack(this->ramp.down); }
	/** The way along the line that goes down. */
	Trackdir Down() const { return DiagDirToDiagTrackdir(this->ramp.down); }
	Trackdir Up() const { return ReverseTrackdir(this->Down()); }
};

/** Build a line with the game's own commands, for the current company, on a map of 64 by 64. */
inline TestLine LayLine(DiagDirection down, uint height, uint street, uint plane, RailType railtype = RAILTYPE_RAIL)
{
	const TestLine line{MakeTestRamp(down, height), street, plane};
	ShapeHill(line.ramp);
	REQUIRE(BuildTestRamp(line.ramp, DoCommandFlag::Execute, railtype).Succeeded());
	for (uint i = 1; i <= street; i++) {
		REQUIRE(Command<Commands::BuildRail>::Do(DoCommandFlag::Execute, line.Front(i).tile, railtype, line.GetTrack(), false).Succeeded());
	}
	for (uint i = height + 1; i <= line.Last(); i++) {
		REQUIRE(Command<Commands::BuildUndergroundRail>::Do(DoCommandFlag::Execute, line.Under(i).tile, railtype, line.GetTrack()).Succeeded());
	}
	return line;
}

/** Put a signal on an underground piece directly, in the state given and without what the command refuses. */
inline void LaySignal(MapLocation location, Trackdir trackdir, SignalType type, SignalState state)
{
	UndergroundRail &rail = MakeUndergroundPiece(location).rail;
	const Track track = TrackdirToTrack(trackdir);
	rail.signals.Set(trackdir);
	rail.green.Set(trackdir, state == SignalState::Green);
	SB(rail.signal_types, to_underlying(track) * 3, 3, to_underlying(type));
}

/** Reserve track of an underground piece, without the path that would lead there. */
inline void LayReservation(MapLocation location, TrackBits tracks)
{
	MakeUndergroundPiece(location).rail.reservation = tracks;
}

#endif /* UNDERGROUND_LINE_UTIL_H */
