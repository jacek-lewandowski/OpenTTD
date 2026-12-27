/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file underground_console.cpp The console command that builds underground, for scripts and checks. */

#include "../stdafx.h"
#include "underground_console.h"
#include "underground_cmd.h"
#include "underground_view.h"
#include "../command_func.h"
#include "../company_base.h"
#include "../company_func.h"
#include "../console_func.h"
#include "../core/backup_type.hpp"
#include "../map_func.h"
#include "../network/network.h"
#include "../object_base.h"
#include "../openttd.h"
#include "../rail.h"
#include "../signal_type.h"
#include "../road.h"
#include "../road_func.h"
#include "../string_func.h"
#include "../strings_func.h"
#include "../window_func.h"
#include "../core/string_consumer.hpp"

#include "../safeguards.h"

/** Why a command failed, in the player's language. */
static std::string Reason(CommandCost &result)
{
	if (!result.GetEncodedMessage().empty()) return result.GetEncodedMessage().GetDecodedString();
	if (result.GetErrorMessage() == INVALID_STRING_ID) return "the command was refused";
	return GetString(result.GetErrorMessage());
}

/**
 * Run a command for the local company and say what came of it.
 * @param free Build without money, expense statistics or place of last building, so that a game with a line
 *             can be compared with the same game without it.
 */
template <Commands Tcmd, typename... Targs>
static void RunUndergroundCommand(bool free, Targs... args)
{
	/* A start script runs while no company is acting. */
	AutoRestoreBackup<CompanyID> company(_current_company, _local_company);

	if (free) {
		/* A command within a command pays nothing and is not recorded. It also gets no test run and no fresh list of
		 * cleared objects from the game, so both are done here: a command that changes several things would else stop
		 * half way, or take an object an earlier command cleared for cleared still. */
		RecursiveCommandCounter nested{};
		_cleared_object_areas.clear();
		CommandCost result = Command<Tcmd>::Do({}, args...);
		if (result.Succeeded()) {
			_cleared_object_areas.clear();
			result = Command<Tcmd>::Do(DoCommandFlag::Execute, args...);
		}
		if (result.Failed()) {
			IConsolePrint(CC_ERROR, "underground: not done: {}", Reason(result));
		} else {
			IConsolePrint(CC_DEFAULT, "underground: done, free");
		}
		return;
	}

	/* A posted command is dropped without a word while the pause forbids it. */
	if (_pause_mode.Any() && !IsCommandAllowedWhilePaused(Tcmd)) {
		IConsolePrint(CC_ERROR, "underground: not done: the game is paused");
		return;
	}
	CommandCost quote = Command<Tcmd>::Do({}, args...);
	if (quote.Failed() || !Command<Tcmd>::Post(args...)) {
		IConsolePrint(CC_ERROR, "underground: not done: {}", Reason(quote));
		return;
	}
	IConsolePrint(CC_DEFAULT, "underground: {}, cost {}", _networking ? "sent" : "done", quote.GetCost());
}

/** Parse a tile from two console arguments. */
static std::optional<TileIndex> ParseTile(std::string_view x_text, std::string_view y_text)
{
	auto x = ParseInteger(x_text, 0);
	auto y = ParseInteger(y_text, 0);
	if (!x.has_value() || !y.has_value() || *x >= Map::SizeX() || *y >= Map::SizeY()) return std::nullopt;
	return TileXY(*x, *y);
}

/** Parse the name of a track. */
static std::optional<Track> ParseTrack(std::string_view name)
{
	static const std::pair<std::string_view, Track> names[] = {
		{"x", Track::X}, {"y", Track::Y}, {"upper", Track::Upper}, {"lower", Track::Lower}, {"left", Track::Left}, {"right", Track::Right},
	};
	for (const auto &[label, track] : names) {
		if (StrEqualsIgnoreCase(name, label)) return track;
	}
	return std::nullopt;
}

/** Parse the name of a signal type. */
static std::optional<SignalType> ParseSignalType(std::string_view name)
{
	static const std::pair<std::string_view, SignalType> names[] = {
		{"block", SignalType::Block}, {"entry", SignalType::Entry}, {"exit", SignalType::Exit}, {"combo", SignalType::Combo},
		{"path", SignalType::Path}, {"oneway", SignalType::PathOneWay},
	};
	for (const auto &[label, type] : names) {
		if (StrEqualsIgnoreCase(name, label)) return type;
	}
	return std::nullopt;
}

/** The company's first rail type, which is plain rail while it has it. */
static std::optional<RailType> FirstRailType()
{
	for (RailType railtype : Company::Get(_local_company)->avail_railtypes) {
		if (HasRailTypeAvail(_local_company, railtype)) return railtype;
	}
	IConsolePrint(CC_ERROR, "underground: not done: your company has no rail type");
	return std::nullopt;
}

/** The rail type a label names, if the company may build it; without a label the company's first one. */
static std::optional<RailType> ParseRailType(std::optional<std::string_view> label)
{
	if (!label.has_value()) return FirstRailType();

	RailTypeLabel name;
	if (label->size() == name.size()) {
		std::ranges::copy(*label, name.begin());
		if (const RailType railtype = GetRailTypeByLabel(name); railtype != INVALID_RAILTYPE) {
			if (HasRailTypeAvail(_local_company, railtype)) return railtype;
			IConsolePrint(CC_ERROR, "underground: not done: your company may not build rail type '{}'", *label);
			return std::nullopt;
		}
	}
	IConsolePrint(CC_ERROR, "underground: not done: unknown rail type '{}'", *label);
	return std::nullopt;
}

/** The company's first type of road or of tramway, which is the plain one while it has it. */
static std::optional<RoadType> FirstRoadType(RoadTramType rtt)
{
	for (RoadType roadtype : Company::Get(_local_company)->avail_roadtypes) {
		if (GetRoadTramType(roadtype) == rtt && HasRoadTypeAvail(_local_company, roadtype)) return roadtype;
	}
	IConsolePrint(CC_ERROR, "underground: not done: your company has no {} type", rtt == RoadTramType::Tram ? "tram" : "road");
	return std::nullopt;
}

/** Parse "road" or "tram". */
static std::optional<RoadTramType> ParseRoadTramType(std::string_view name)
{
	if (StrEqualsIgnoreCase(name, "road")) return RoadTramType::Road;
	if (StrEqualsIgnoreCase(name, "tram")) return RoadTramType::Tram;
	return std::nullopt;
}

/** Parse the name of the way a ramp descends. */
static std::optional<DiagDirection> ParseDirection(std::string_view name)
{
	static const std::pair<std::string_view, DiagDirection> names[] = {
		{"ne", DiagDirection::NE}, {"se", DiagDirection::SE}, {"sw", DiagDirection::SW}, {"nw", DiagDirection::NW},
	};
	for (const auto &[label, direction] : names) {
		if (StrEqualsIgnoreCase(name, label)) return direction;
	}
	return std::nullopt;
}

/** Build and remove underground from the console. @copydoc IConsoleCmdProc */
bool ConUnderground(std::span<std::string_view> argv)
{
	if (argv.size() < 2) {
		IConsolePrint(CC_HELP, "Build underground as your company. Coordinates are tile x and y.");
		IConsolePrint(CC_HELP, "Usage: 'underground rail <x1> <y1> <x2> <y2> [x|y|upper|lower|left|right] [<rail type>] [free]'.");
		IConsolePrint(CC_HELP, "Usage: 'underground road|tram <x1> <y1> <x2> <y2> [x|y] [free]'.");
		IConsolePrint(CC_HELP, "Usage: 'underground signal <x> <y> <x|y|upper|lower|left|right> <block|entry|exit|combo|path|oneway> [free]': an electric one.");
		IConsolePrint(CC_HELP, "Usage: 'underground ramp <x> <y> <ne|se|sw|nw> <rail|road|tram> [free]': the mouth and the way it descends.");
		IConsolePrint(CC_HELP, "Usage: 'underground station <x> <y> <x|y> <length> [<tracks>] [adjacent] [<rail type>] [free]': platforms from their northern tile.");
		IConsolePrint(CC_HELP, "Usage: 'underground unstation <x1> <y1> <x2> <y2> [keeprail] [free]': removes platforms.");
		IConsolePrint(CC_HELP, "<rail type> is its four letter label, such as RAIL or ELRL, also before [free] of a rail ramp.");
		IConsolePrint(CC_HELP, "Usage: 'underground remove <x> <y> [free]'.");
		IConsolePrint(CC_HELP, "Usage: 'underground view <on|off>' switches the main view.");
		IConsolePrint(CC_HELP, "'free' costs nothing and leaves the finances untouched; not in a network game.");
		return true;
	}

	std::span<std::string_view> args = argv.subspan(2);
	/* Looking needs no company, and a spectator may look too. */
	if (StrEqualsIgnoreCase(argv[1], "view")) {
		if (args.size() != 1 || (!StrEqualsIgnoreCase(args[0], "on") && !StrEqualsIgnoreCase(args[0], "off"))) return false;
		if (_game_mode == GameMode::Menu) {
			IConsolePrint(CC_ERROR, "underground: not done: no running game");
			return true;
		}
		SetViewportLevel(GetMainWindow(), StrEqualsIgnoreCase(args[0], "on") ? MapLevel::Underground : MapLevel::Surface);
		return true;
	}

	const bool free = !args.empty() && StrEqualsIgnoreCase(args.back(), "free");
	if (free) args = args.first(args.size() - 1);

	if (_game_mode != GameMode::Normal || !Company::IsValidID(_local_company)) {
		IConsolePrint(CC_ERROR, "underground: not done: no running game with a company of yours");
		return true;
	}
	if (free && _networking) {
		IConsolePrint(CC_ERROR, "underground: not done: 'free' is not allowed in a network game");
		return true;
	}

	if (StrEqualsIgnoreCase(argv[1], "rail") && args.size() >= 4 && args.size() <= 6) {
		auto start = ParseTile(args[0], args[1]);
		auto end = ParseTile(args[2], args[3]);
		std::optional<Track> track;
		std::optional<std::string_view> label;
		if (args.size() > 4) track = ParseTrack(args[4]);
		if (args.size() == 6 || (args.size() == 5 && !track.has_value())) label = args.back();
		if (args.size() > 4 && args.size() == 6 && !track.has_value()) return false;
		if (!track.has_value() && start.has_value() && end.has_value()) {
			/* Straight along an axis needs no name. */
			if (TileY(*start) == TileY(*end)) {
				track = Track::X;
			} else if (TileX(*start) == TileX(*end)) {
				track = Track::Y;
			}
		}
		if (!start.has_value() || !end.has_value() || !track.has_value()) return false;

		const std::optional<RailType> railtype = ParseRailType(label);
		if (railtype.has_value()) RunUndergroundCommand<Commands::BuildUndergroundRailLong>(free, *end, *start, *railtype, *track);
		return true;
	}

	if (const std::optional<RoadTramType> rtt = ParseRoadTramType(argv[1]); rtt.has_value() && (args.size() == 4 || args.size() == 5)) {
		auto start = ParseTile(args[0], args[1]);
		auto end = ParseTile(args[2], args[3]);
		if (!start.has_value() || !end.has_value()) return false;
		/* A road runs along an axis, which needs a name only for a single tile. */
		const std::optional<Track> named = args.size() == 5 ? ParseTrack(args[4]) : (TileY(*start) == TileY(*end) ? Track::X : Track::Y);
		if (named != Track::X && named != Track::Y) return false;
		const Axis axis = named == Track::X ? Axis::X : Axis::Y;
		if (axis == Axis::X ? TileY(*start) != TileY(*end) : TileX(*start) != TileX(*end)) return false;

		const std::optional<RoadType> roadtype = FirstRoadType(*rtt);
		if (roadtype.has_value()) RunUndergroundCommand<Commands::BuildUndergroundRoadLong>(free, *end, *start, *roadtype, axis, false, true);
		return true;
	}

	if (StrEqualsIgnoreCase(argv[1], "ramp") && args.size() == 4 && ParseRoadTramType(args[3]).has_value()) {
		auto tile = ParseTile(args[0], args[1]);
		auto down = ParseDirection(args[2]);
		if (!tile.has_value() || !down.has_value()) return false;
		const std::optional<RoadType> roadtype = FirstRoadType(*ParseRoadTramType(args[3]));
		if (roadtype.has_value()) RunUndergroundCommand<Commands::BuildRamp>(free, *tile, *down, TransportType::Road, INVALID_RAILTYPE, *roadtype);
		return true;
	}

	if (StrEqualsIgnoreCase(argv[1], "ramp") && (args.size() == 4 || args.size() == 5) && StrEqualsIgnoreCase(args[3], "rail")) {
		auto tile = ParseTile(args[0], args[1]);
		auto down = ParseDirection(args[2]);
		if (!tile.has_value() || !down.has_value()) return false;
		const std::optional<RailType> railtype = ParseRailType(args.size() == 5 ? std::optional{args[4]} : std::nullopt);
		if (railtype.has_value()) RunUndergroundCommand<Commands::BuildRamp>(free, *tile, *down, TransportType::Rail, *railtype, INVALID_ROADTYPE);
		return true;
	}

	if (StrEqualsIgnoreCase(argv[1], "station") && args.size() >= 4) {
		auto tile = ParseTile(args[0], args[1]);
		auto axis = ParseTrack(args[2]);
		auto length = ParseInteger<uint8_t>(args[3]);
		if (!tile.has_value() || (axis != Track::X && axis != Track::Y) || !length.has_value()) return false;

		std::span<std::string_view> rest = args.subspan(4);
		uint8_t tracks = 1;
		if (!rest.empty()) {
			if (auto number = ParseInteger<uint8_t>(rest.front()); number.has_value()) {
				tracks = *number;
				rest = rest.subspan(1);
			}
		}
		const bool adjacent = !rest.empty() && StrEqualsIgnoreCase(rest.front(), "adjacent");
		if (adjacent) rest = rest.subspan(1);
		if (rest.size() > 1) return false;

		const std::optional<RailType> railtype = ParseRailType(rest.empty() ? std::nullopt : std::optional{rest.front()});
		if (railtype.has_value()) {
			RunUndergroundCommand<Commands::BuildUndergroundRailStation>(free, *tile, *railtype, axis == Track::X ? Axis::X : Axis::Y,
					tracks, *length, StationID::Invalid(), adjacent);
		}
		return true;
	}

	if (StrEqualsIgnoreCase(argv[1], "unstation") && (args.size() == 4 || (args.size() == 5 && StrEqualsIgnoreCase(args[4], "keeprail")))) {
		auto start = ParseTile(args[0], args[1]);
		auto end = ParseTile(args[2], args[3]);
		if (!start.has_value() || !end.has_value()) return false;
		RunUndergroundCommand<Commands::RemoveFromUndergroundRailStation>(free, *start, *end, args.size() == 5);
		return true;
	}

	if (StrEqualsIgnoreCase(argv[1], "signal") && args.size() == 4) {
		auto tile = ParseTile(args[0], args[1]);
		auto track = ParseTrack(args[2]);
		auto type = ParseSignalType(args[3]);
		if (!tile.has_value() || !track.has_value() || !type.has_value()) return false;
		RunUndergroundCommand<Commands::BuildUndergroundSignal>(free, *tile, *track, *type, SignalVariant::Electric,
				false, false, false, SignalType::Block, SignalType::Block, uint8_t{0}, uint8_t{0});
		return true;
	}

	if (StrEqualsIgnoreCase(argv[1], "remove") && args.size() == 2) {
		auto tile = ParseTile(args[0], args[1]);
		if (!tile.has_value()) return false;
		RunUndergroundCommand<Commands::ClearUndergroundArea>(free, *tile, *tile, false);
		return true;
	}

	return false;
}
