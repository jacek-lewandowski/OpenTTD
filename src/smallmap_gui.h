/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file smallmap_gui.h Smallmap GUI functions. */

#ifndef SMALLMAP_GUI_H
#define SMALLMAP_GUI_H

#include "core/geometry_type.hpp"
#include "station_type.h"
#include "tile_type.h"
#include "town_type.h"
#include "window_type.h"
#include <chrono>

/* set up the cargos to be displayed in the smallmap's route legend */
void BuildLinkStatsLegend();

void BuildIndustriesLegend();
void ShowSmallMap();
void BuildLandLegend();
void BuildOwnerLegend();

/** Enum for how to include the heightmap pixels/colours in small map related functions */
enum class IncludeHeightmap : uint8_t {
	Never,      ///< Never include the heightmap
	IfEnabled,  ///< Only include the heightmap if its enabled in the gui by the player
	Always      ///< Always include the heightmap
};

/** The zoom step of the small map at which one redraw reads a quarter of the tiles; all other steps read every tile. */
static constexpr int SMALLMAP_SPARSE_ZOOM = 16;

/**
 * Which tiles the small map reads at #SMALLMAP_SPARSE_ZOOM: in row \a y every fourth tile, from the returned column.
 * @param y Row of the map.
 * @return The column modulo 4 of the tiles read in this row.
 */
constexpr uint GetSmallMapReadColumn(uint y)
{
	constexpr uint8_t columns[] = {1, 3, 0, 2}; // one in each column, so that no straight line slips through
	return columns[y % 4];
}

/** Smallest zoom step of the small map at which colours are kept between redraws; below it a redraw is short. */
static constexpr int SMALLMAP_CACHE_ZOOM = 4;

/**
 * How long one frame may read the map for the small map. The reading holds the game, so it gets a share of the time
 * since the frame before. On a map larger than 4096 by 4096 the game's ticks leave little of their interval over, and
 * a larger share makes the game run slow; the map is then refreshed less often.
 * @param delta_ms Time since the frame before.
 * @param map_tiles Number of tiles of the map.
 * @return The time in microseconds.
 */
constexpr uint GetSmallMapReadTime(uint delta_ms, uint map_tiles)
{
	const uint per_mille = map_tiles > 4096 * 4096 ? 50 : 300;
	return std::clamp(delta_ms * per_mille, 1000U, 8000U);
}

/**
 * Colours of the areas of the small map, kept between redraws, so that a map open in a running game is read a few
 * columns a frame instead of all at once, which holds the game. An area is named by its first tile; the map holds one
 * area of each square of #step tiles. A colour can be found during the pass it was read in and during the next one.
 */
class SmallMapColourCache {
public:
	void Resize(uint map_size_x, uint map_size_y, uint step);
	std::optional<uint32_t> Find(uint x, uint y) const;
	void Store(uint x, uint y, uint32_t colours);
	bool IsFromThisPass(uint x, uint y) const;

	/** Start reading the map anew; what the last pass read stays to be shown until it is read again. */
	void StartPass() { this->pass++; }

	/** Forget all colours, as what the map shows has changed. */
	void Clear() { this->pass += 2; }

private:
	struct Entry {
		uint32_t colours = 0; ///< The colours of the area.
		uint32_t stamp = 0;   ///< The pass the area was read in, above the 8 bits of where in its square it starts.
	};

	size_t GetIndex(uint x, uint y) const { return static_cast<size_t>(y / this->step) * this->columns + x / this->step; }
	uint32_t GetSquareStart(uint x, uint y) const { return (x % this->step) | (y % this->step) << 4; }

	std::vector<Entry> entries{};
	uint columns = 0;   ///< Number of squares across the map.
	uint map_size_x = 0;
	uint map_size_y = 0;
	uint step = 0;      ///< Side of a square, in tiles; at most 16.
	uint32_t pass = 2;  ///< Number of the current pass; as an entry that was never read has pass 0, it starts above 1.
};

/**
 * Longest redraw of the whole map that is repeated on the refresh timer while a pass reads the map. A longer one, such
 * as with all town names far out, makes a large map's game run slow when done twice as often.
 */
static constexpr std::chrono::milliseconds SMALLMAP_SHORT_REDRAW{50};

/** How long a redraw of the whole map takes, judged from what was drawn in the frames so far. */
class SmallMapRedrawCost {
public:
	/**
	 * Note a part of the map drawn in the current frame.
	 * @param time How long it took.
	 * @param pixels Its size.
	 */
	void Add(std::chrono::microseconds time, uint pixels)
	{
		this->frame_time += time;
		this->frame_pixels += pixels;
	}

	/**
	 * Close a frame. A frame that drew less than half of the map says too little and changes nothing.
	 * @param map_pixels Size of the whole map display.
	 */
	void EndFrame(uint map_pixels)
	{
		if (this->frame_pixels != 0 && this->frame_pixels >= map_pixels / 2) {
			this->is_short = this->frame_time * map_pixels / this->frame_pixels <= SMALLMAP_SHORT_REDRAW;
		}
		this->frame_time = {};
		this->frame_pixels = 0;
	}

	/** @return Whether a redraw of the whole map is known to take at most #SMALLMAP_SHORT_REDRAW. */
	bool IsShort() const { return this->is_short; }

private:
	std::chrono::microseconds frame_time{}; ///< Time the current frame has spent drawing the map.
	uint frame_pixels = 0;                  ///< How much of the map the current frame has drawn.
	bool is_short = false;                  ///< Whether the last whole redraw judged was short.
};

std::optional<uint8_t> GetSmallMapIndustryMark(bool shown, bool highlighted, bool highlight_state, uint8_t map_colour);

void GetSmallMapIndustryAreas(const struct Industry &industry, Point origin, int step, std::vector<Point> &areas);

/**
 * The industry marks of the small map at its sparse step, kept between redraws: a redraw of a part of the map then
 * costs as much as the part, not as much as the industries of the map. An area is named as by
 * #GetSmallMapIndustryAreas, so the marks stand for one origin of the areas only.
 */
class SmallMapIndustryMarks {
public:
	void Reset(Point origin, uint map_size_x, uint map_size_y, int step);
	void Set(Point area, uint8_t colour);

	/** Forget the marks, as what they show may have changed. */
	void Forget() { this->marks.clear(); }

	/**
	 * Whether the marks can be drawn.
	 * @param origin The origin of the areas.
	 * @return True when they have been found for this origin and not forgotten.
	 */
	bool IsFor(Point origin) const { return !this->marks.empty() && this->origin.x == origin.x && this->origin.y == origin.y; }

	/**
	 * Walk the pixels the marks have in a part of the map display.
	 * @param left Left side of the part.
	 * @param top Top of the part.
	 * @param width Width of the part.
	 * @param height Height of the part.
	 * @param subscroll How many pixels the display is scrolled beyond its origin.
	 * @param func Called with the position in the part and the colour of each pixel.
	 */
	template <typename Tfunc>
	void ForEachPixel(int left, int top, int width, int height, int subscroll, Tfunc func) const
	{
		/* The 4 pixels of area (c, r) lie in row r + c, from 2 * (r - c) - subscroll - 4 across. */
		const int first_d = ((left + subscroll) >> 1) + 1;
		const int last_d = (left + subscroll + width + 3) >> 1;
		for (int y = top; y < top + height; y++) {
			/* r - c and r + c are both even or both odd. */
			for (int d = first_d + ((first_d ^ y) & 1); d <= last_d; d += 2) {
				const int column = (y - d) / 2 - this->first.x;
				const int row = (y + d) / 2 - this->first.y;
				if (column < 0 || column >= this->columns || row < 0 || row >= this->rows) continue;
				const std::optional<uint8_t> colour = this->marks[static_cast<size_t>(row) * this->columns + column];
				if (!colour.has_value()) continue;

				const int x = 2 * d - subscroll - 4 - left;
				for (int pos = std::max(x, 0); pos < std::min(x + 4, width); pos++) func(pos, y - top, *colour);
			}
		}
	}

private:
	std::vector<std::optional<uint8_t>> marks{}; ///< The mark of each area, row by row.
	Point origin{};           ///< The tile an area starts at.
	Point first{};            ///< Column and row of the area with the lowest numbers that holds a tile of the map.
	int columns = 0;          ///< Number of areas across.
	int rows = 0;             ///< Number of areas down.
};

/** A town name that may be drawn on the small map. */
struct SmallMapTownName {
	uint32_t population; ///< Population of the town; larger towns are chosen first.
	TownID town;         ///< The town; of equal populations the lower number is chosen first.
	Rect box;            ///< Room the name takes, with the space to keep free to its right and below.
};

std::vector<TownID> ChooseSmallMapTownNames(std::vector<SmallMapTownName> &&names);

uint32_t GetSmallMapRoutesPixels(TileIndex tile, TileType t);
uint32_t GetSmallMapOwnerPixels(TileIndex tile, TileType t, IncludeHeightmap include_heightmap);

Point GetSmallMapStationMiddle(const Window *w, const Station *st);

#endif /* SMALLMAP_GUI_H */
