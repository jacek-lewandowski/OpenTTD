/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file draw_test.cpp Redraws the main view in full, one redraw a frame, and says how long that took. */

#include "../stdafx.h"
#include "draw_test.h"
#include "../console_func.h"
#include "../core/string_consumer.hpp"
#include "../framerate_type.h"
#include "../openttd.h"
#include "../window_func.h"
#include "../window_gui.h"

#include "../safeguards.h"

/** The most redraws one test may ask for. */
static constexpr uint MAX_DRAW_TEST_FRAMES = 10000;

static uint _frames_wanted = 0; ///< Redraws still to be measured plus those measured; 0 while no test runs.
static bool _warmed_up = false; ///< Whether the first redraw, which loads pictures and is not counted, is behind.
static std::vector<uint64_t> _durations;

std::string DrawTestSummary(std::vector<uint64_t> durations)
{
	std::ranges::sort(durations);
	const size_t count = durations.size();
	const double median = (durations[(count - 1) / 2] + durations[count / 2]) / 2.0;
	return fmt::format("drawtest: {} frames, viewport drawing ms: median {:.3f}, shortest {:.3f}, longest {:.3f}",
			count, median / 1000, durations.front() / 1000.0, durations.back() / 1000.0);
}

void DrawTestBeforeDrawing()
{
	if (_frames_wanted == 0) return;

	if (_game_mode != GameMode::Normal && _game_mode != GameMode::Editor) {
		_frames_wanted = 0;
		return;
	}

	/* Nothing may lie over the view. The console closes itself, or it would still think it is open. */
	IConsoleClose();
	CloseAllNonVitalWindows();
	GetMainWindow()->SetDirty();
}

void DrawTestAfterDrawing()
{
	if (_frames_wanted == 0) return;

	if (!_warmed_up) {
		_warmed_up = true;
		return;
	}

	_durations.push_back(GetAccumulatedDuration(PerformanceElement::ViewportDrawing));
	if (_durations.size() < _frames_wanted) return;

	IConsolePrint(CC_DEFAULT, DrawTestSummary(std::move(_durations)));
	_durations.clear();
	_frames_wanted = 0;
}

/** Measure how long the main view takes to draw. @copydoc IConsoleCmdProc */
bool ConDrawTest(std::span<std::string_view> argv)
{
	std::optional<uint32_t> frames;
	if (argv.size() == 2) frames = ParseInteger(argv[1]);
	if (!frames.has_value() || *frames == 0 || *frames > MAX_DRAW_TEST_FRAMES) {
		IConsolePrint(CC_HELP, "Redraw the main view in full, one redraw a frame, with no window over it, and say how long it took.");
		IConsolePrint(CC_HELP, "Usage: 'drawtest <frames>', 1 to {}.", MAX_DRAW_TEST_FRAMES);
		return true;
	}

	_frames_wanted = *frames;
	_warmed_up = false;
	_durations.clear();
	return true;
}
