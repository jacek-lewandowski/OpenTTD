/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file station_func.h Functions related to stations. */

#ifndef STATION_FUNC_H
#define STATION_FUNC_H

#include "sprite.h"
#include "rail_type.h"
#include "road_type.h"
#include "vehicle_type.h"
#include "economy_func.h"
#include "rail.h"
#include "linkgraph/linkgraph_type.h"
#include "strings_type.h"
#include "underground/underground_type.h"

void ModifyStationRatingAround(TileIndex tile, Owner owner, int amount, uint radius);

void ShowStationViewWindow(StationID station);
void UpdateAllStationVirtCoords();
StringID GetStationSignString(const Station *st, MapLevel level, bool zoomed_out);
void ClearAllStationCachedNames();

CommandCost CheckStationSpread(TileArea area, const TileArea &new_area);

CargoArray GetProductionAroundTiles(TileIndex tile, int w, int h, int rad);
std::pair<CargoArray, CargoTypes> GetAcceptanceAroundTiles(TileIndex tile, int w, int h, int rad);

void UpdateStationAcceptance(Station *st, bool show_msg);
CargoTypes GetAcceptanceMask(const Station *st);
CargoTypes GetCargoWaitingMask(const Station *st);

void SetRailStationTileFlags(TileIndex tile, const StationSpec *statspec);
const DrawTileSprites *GetStationTileLayout(StationType st, uint8_t gfx);
void StationPickerDrawSprite(int x, int y, StationType st, RailType railtype, RoadType roadtype, int image);

bool HasStationInUse(StationID station, bool include_company, CompanyID company);

void DeleteOilRig(TileIndex t);
void UpdateStationDockingTiles(Station *st);
void UpdateStationAfterRailRemoval(Station *st);
CommandCost FindOrCreateRailStation(Station **st, DoCommandFlags flags, StationID existing_station, StationID station_to_join, bool adjacent, TileArea area);

/**
 * When Price::BuildStationRailLength is charged, as the tiles of a rail station's area are walked row by row: for the
 * first one that is charged for, and again after each run of \c numtracks + 1 tiles.
 */
class RailStationLengthPrice {
	uint8_t numtracks;
	uint8_t tracknum = 0;
	bool ready = true;

public:
	explicit RailStationLengthPrice(uint8_t numtracks) : numtracks(numtracks) {}

	/** Go on to the next tile of the area. */
	void NextTile()
	{
		if (this->tracknum == this->numtracks) {
			this->ready = true;
			this->tracknum = 0;
		} else {
			this->tracknum++;
		}
	}

	/** Whether the price is charged for this tile, which is one the station is charged for. */
	bool Take() { const bool due = this->ready;
		this->ready = false;
		return due; }
};
void RemoveDockingTile(TileIndex t);
void ClearDockingTilesCheckingNeighbours(TileIndex tile);

void UpdateAirportsNoise();

bool SplitGroundSpriteForOverlay(const TileInfo *ti, SpriteID *ground, RailTrackOffset *overlay_offset);

void IncreaseStats(Station *st, const Vehicle *v, StationID next_station_id, uint32_t time);
void IncreaseStats(Station *st, CargoType cargo, StationID next_station_id, uint capacity, uint usage, uint32_t time, EdgeUpdateModes modes);
void RerouteCargo(Station *st, CargoType cargo, StationID avoid, StationID avoid2);

/**
 * Calculates the maintenance cost of a number of station tiles.
 * @param num Number of station tiles.
 * @return Total cost.
 */
inline Money StationMaintenanceCost(uint32_t num)
{
	return (_price[Price::InfrastructureStation] * num * (1 + IntSqrt(num))) >> 7; // 7 bits scaling.
}

Money AirportMaintenanceCost(Owner owner);

#endif /* STATION_FUNC_H */
