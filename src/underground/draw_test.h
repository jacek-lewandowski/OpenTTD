/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file draw_test.h The drawing test: how long the main view takes to draw. */

#ifndef DRAW_TEST_H
#define DRAW_TEST_H


bool ConDrawTest(std::span<std::string_view> argv);

/* Called around the drawing of every frame; they do nothing while no test runs. */
void DrawTestBeforeDrawing();
void DrawTestAfterDrawing();

/** The line the test ends with, from the time each redraw took in microseconds; there must be at least one. */
std::string DrawTestSummary(std::vector<uint64_t> durations);

#endif /* DRAW_TEST_H */
