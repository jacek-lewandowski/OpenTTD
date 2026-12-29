/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file network_join.cpp Tests for the server's bookkeeping of a joining client. */

#include "../stdafx.h"

#include "../3rdparty/catch2/catch.hpp"

#include <optional>

#include "../network/network_join.h"

#include "../safeguards.h"

using namespace std::chrono_literals;

/** A moment to begin a transfer at. */
static MapTransferProgress::TimePoint Start() { return MapTransferProgress::TimePoint{} + 1h; }

TEST_CASE("MapTransferProgress accepts reports up to the bytes queued", "[network_join]")
{
	MapTransferProgress progress;
	progress.AddQueued(600);
	progress.AddQueued(400);
	CHECK(progress.Queued() == 1000);

	CHECK(progress.Confirm(0, Start()));
	CHECK(progress.Confirm(600, Start()));
	CHECK(progress.Confirmed() == 600);
	CHECK(progress.Confirm(1000, Start()));
	CHECK(progress.Confirmed() == 1000);
}

TEST_CASE("MapTransferProgress rejects a report above the bytes queued", "[network_join]")
{
	MapTransferProgress progress;
	CHECK_FALSE(progress.Confirm(1, Start()));

	progress.AddQueued(1000);
	CHECK(progress.Confirm(500, Start()));
	CHECK_FALSE(progress.Confirm(1001, Start()));
	CHECK(progress.Confirmed() == 500);
}

TEST_CASE("MapTransferProgress holds back map data beyond the window until it is confirmed", "[network_join]")
{
	MapTransferProgress progress{Start()};
	CHECK(progress.Window() == MapTransferProgress::MIN_WINDOW);
	CHECK(progress.MayQueue(MapTransferProgress::MIN_WINDOW));

	progress.AddQueued(MapTransferProgress::MIN_WINDOW);
	CHECK_FALSE(progress.MayQueue(1));

	CHECK(progress.Confirm(1000, Start() + 200ms));
	CHECK(progress.MayQueue(1000));
	CHECK_FALSE(progress.MayQueue(1001));
}

TEST_CASE("MapTransferProgress lets as much be unconfirmed as the client takes in four seconds", "[network_join]")
{
	MapTransferProgress progress{Start()};
	progress.AddQueued(100'000'000);

	/* 100 kB every 200 ms, which is 500 kB/s. */
	for (int i = 1; i <= 20; i++) CHECK(progress.Confirm(i * 100'000, Start() + i * 200ms));
	CHECK(progress.Window() == 2'000'000);

	/* The link slows to 10 kB every 200 ms; after a second only the new rate counts. */
	for (int i = 21; i <= 30; i++) CHECK(progress.Confirm(2'000'000 + (i - 20) * 10'000, Start() + i * 200ms));
	CHECK(progress.Window() == 200'000);
}

TEST_CASE("MapTransferProgress keeps the smallest window on a very slow link", "[network_join]")
{
	MapTransferProgress progress{Start()};
	progress.AddQueued(100'000'000);

	/* 2.5 kB every 200 ms, which is 0.1 Mbit/s: four seconds of it are less than the smallest window. */
	for (int i = 1; i <= 20; i++) CHECK(progress.Confirm(i * 2'500, Start() + i * 200ms));
	CHECK(progress.Window() == MapTransferProgress::MIN_WINDOW);
}

TEST_CASE("MapTransferProgress opens the window at once to a fast client", "[network_join]")
{
	MapTransferProgress progress{Start()};
	progress.AddQueued(100'000'000);

	/* The first window confirmed by the first report: the next one is four times it. */
	CHECK(progress.Confirm(MapTransferProgress::MIN_WINDOW, Start() + 200ms));
	CHECK(progress.Window() == 4 * MapTransferProgress::MIN_WINDOW);
}

TEST_CASE("MapTransferProgress measures the rate over the whole gap between reports", "[network_join]")
{
	MapTransferProgress progress{Start()};
	progress.AddQueued(100'000'000);

	/* 800 kB confirmed by a report that took 8 s: 100 kB/s, not 800. */
	CHECK(progress.Confirm(800'000, Start() + 8s));
	CHECK(progress.Window() == 400'000);
}

TEST_CASE("MapTransferProgress rejects a report below the previous one", "[network_join]")
{
	MapTransferProgress progress;
	progress.AddQueued(1000);
	CHECK(progress.Confirm(600, Start()));
	CHECK(progress.Confirm(600, Start()));
	CHECK_FALSE(progress.Confirm(599, Start()));
	CHECK(progress.Confirmed() == 600);
}

static constexpr size_t MIN_RATE = 64 * 1024; ///< The default minimum, in bytes per second.
static constexpr size_t PLENTY = 16 * 1024 * 1024; ///< Far more waiting map than the client owes in a second.

/**
 * Run a download whose client confirms a steady number of bytes each second.
 * @param watch The rule under test.
 * @param[in,out] frame The frame reached.
 * @param[in,out] confirmed The count the client reached.
 * @param seconds How long to run.
 * @param per_second Bytes the client confirms each second.
 * @param waiting Map data waiting for it all that time.
 * @param min_rate The minimum rate.
 * @return The seconds after which the client was dropped, or nothing.
 */
static std::optional<uint32_t> Download(DownloadWatch &watch, uint32_t &frame, uint32_t &confirmed, uint32_t seconds, uint32_t per_second, size_t waiting = PLENTY, size_t min_rate = MIN_RATE)
{
	for (uint32_t i = 0; i < seconds * DownloadWatch::SECOND; i++) {
		frame++;
		if (i % DownloadWatch::SECOND == DownloadWatch::SECOND / 2) confirmed += per_second;
		if (watch.TooSlow(frame, waiting, confirmed, min_rate)) return i / DownloadWatch::SECOND + 1;
	}
	return std::nullopt;
}

TEST_CASE("DownloadWatch drops a client that confirms under the minimum for 30 s", "[network_join]")
{
	DownloadWatch watch;
	uint32_t frame = 1000, confirmed = 0;
	auto dropped = Download(watch, frame, confirmed, 60, MIN_RATE - 1);
	REQUIRE(dropped.has_value());
	CHECK(*dropped >= 30);
	CHECK(*dropped <= 32);
}

TEST_CASE("DownloadWatch keeps a client that confirms the minimum or more", "[network_join]")
{
	DownloadWatch watch;
	uint32_t frame = 0, confirmed = 0;
	CHECK_FALSE(Download(watch, frame, confirmed, 600, MIN_RATE).has_value());
}

TEST_CASE("DownloadWatch judges the average, so a short stall is no drop", "[network_join]")
{
	DownloadWatch watch;
	uint32_t frame = 0, confirmed = 0;
	CHECK_FALSE(Download(watch, frame, confirmed, 40, 4 * MIN_RATE).has_value());
	CHECK_FALSE(Download(watch, frame, confirmed, 20, 0).has_value());
	CHECK_FALSE(Download(watch, frame, confirmed, 40, 4 * MIN_RATE).has_value());
}

TEST_CASE("DownloadWatch drops a silent client 30 s after it fell silent", "[network_join]")
{
	for (uint32_t before : {0, 5, 100}) {
		for (uint32_t rate : {uint32_t(MIN_RATE), uint32_t(100 * MIN_RATE)}) {
			DownloadWatch watch;
			uint32_t frame = 0, confirmed = 0;
			REQUIRE_FALSE(Download(watch, frame, confirmed, before, rate).has_value());
			auto dropped = Download(watch, frame, confirmed, 60, 0);
			REQUIRE(dropped.has_value());
			CHECK(*dropped >= 30);
			CHECK(*dropped <= 31);
		}
	}
}

TEST_CASE("DownloadWatch never drops a client with nothing waiting for it", "[network_join]")
{
	DownloadWatch watch;
	uint32_t frame = 0, confirmed = 0;
	CHECK_FALSE(Download(watch, frame, confirmed, 600, 0, 0).has_value());
}

TEST_CASE("DownloadWatch asks no more than what was waiting", "[network_join]")
{
	/* A server that compresses slower than the minimum rate. */
	DownloadWatch watch;
	uint32_t frame = 0, confirmed = 0;
	CHECK_FALSE(Download(watch, frame, confirmed, 600, 1000, 1000).has_value());
}

TEST_CASE("DownloadWatch counts no time while nothing waits", "[network_join]")
{
	DownloadWatch watch;
	uint32_t frame = 0, confirmed = 0;
	CHECK_FALSE(Download(watch, frame, confirmed, 20, 0).has_value());
	CHECK_FALSE(Download(watch, frame, confirmed, 100, 0, 0).has_value());
	auto dropped = Download(watch, frame, confirmed, 60, 0);
	REQUIRE(dropped.has_value());
	CHECK(*dropped >= 9);
	CHECK(*dropped <= 12);
}

TEST_CASE("DownloadWatch drops only a silent client when there is no minimum rate", "[network_join]")
{
	DownloadWatch watch;
	uint32_t frame = 0, confirmed = 0;
	CHECK_FALSE(Download(watch, frame, confirmed, 600, 1, PLENTY, 0).has_value());
	auto dropped = Download(watch, frame, confirmed, 60, 0, PLENTY, 0);
	REQUIRE(dropped.has_value());
	CHECK(*dropped >= 30);
	CHECK(*dropped <= 31);
}

TEST_CASE("LoadingAllowance grows with the map", "[network_join]")
{
	CHECK(LoadingAllowance(64 * 64) == NetworkFramesIn(std::chrono::milliseconds(60015)));
	CHECK(LoadingAllowance(1024 * 1024) == NetworkFramesIn(std::chrono::seconds(64)));
	CHECK(LoadingAllowance(4096 * 4096) == NetworkFramesIn(std::chrono::seconds(124)));
	CHECK(LoadingAllowance(8192 * 8192) == NetworkFramesIn(std::chrono::seconds(316)));
}

/**
 * Run a catch-up whose client reports a changing distance once a second.
 * @param watch The rule under test.
 * @param[in,out] frame The frame reached.
 * @param seconds How long to run.
 * @param paused Whether the game is paused for joining.
 * @param distance The distance at the start.
 * @param gain How much closer the client gets each second.
 * @return The seconds after which the client was dropped, or nothing.
 */
static std::optional<uint32_t> CatchUp(CatchUpWatch &watch, uint32_t &frame, uint32_t seconds, bool paused, uint32_t &distance, int gain)
{
	for (uint32_t i = 0; i < seconds * DownloadWatch::SECOND; i++) {
		frame++;
		if (i % DownloadWatch::SECOND == 0) {
			watch.Report(frame, distance);
			distance -= gain;
		}
		if (watch.TooSlow(frame, paused)) return i / DownloadWatch::SECOND + 1;
	}
	return std::nullopt;
}

TEST_CASE("CatchUpWatch gives a paused game 60 s in total", "[network_join]")
{
	CatchUpWatch watch(500);
	uint32_t frame = 500, distance = 100000;
	auto dropped = CatchUp(watch, frame, 120, true, distance, 100);
	REQUIRE(dropped.has_value());
	CHECK(*dropped >= 60);
	CHECK(*dropped <= 61);
}

TEST_CASE("CatchUpWatch keeps a client that slowly comes closer to a running game", "[network_join]")
{
	CatchUpWatch watch(500);
	uint32_t frame = 500, distance = 100000;
	CHECK_FALSE(CatchUp(watch, frame, 600, false, distance, 1).has_value());
}

TEST_CASE("CatchUpWatch drops a client that stops coming closer to a running game", "[network_join]")
{
	/* Standing still and falling behind. */
	for (int gain : {0, -10}) {
		CatchUpWatch watch(500);
		uint32_t frame = 500, distance = 1000;
		REQUIRE_FALSE(CatchUp(watch, frame, 100, false, distance, 1).has_value());
		auto dropped = CatchUp(watch, frame, 60, false, distance, gain);
		REQUIRE(dropped.has_value());
		CHECK(*dropped >= 29);
		CHECK(*dropped <= 31);
	}
}

TEST_CASE("CatchUpWatch does not count coming back to an earlier distance as a gain", "[network_join]")
{
	CatchUpWatch watch(500);
	uint32_t frame = 500, distance = 1000;
	REQUIRE_FALSE(CatchUp(watch, frame, 100, false, distance, 1).has_value());
	/* It falls back 400 frames in 10 s and then comes closer every second, but not to a new minimum. */
	REQUIRE_FALSE(CatchUp(watch, frame, 10, false, distance, -40).has_value());
	auto dropped = CatchUp(watch, frame, 60, false, distance, 5);
	REQUIRE(dropped.has_value());
	CHECK(*dropped >= 19);
	CHECK(*dropped <= 21);
}

TEST_CASE("CatchUpWatch drops a client that reports nothing", "[network_join]")
{
	CatchUpWatch watch(500);
	CHECK_FALSE(watch.TooSlow(500 + CatchUpWatch::NO_GAIN_LIMIT - 1, false));
	CHECK(watch.TooSlow(500 + CatchUpWatch::NO_GAIN_LIMIT, false));
}

TEST_CASE("CatchUpWatch starts its 30 s again when the pause ends", "[network_join]")
{
	CatchUpWatch watch(500);
	uint32_t frame = 500, distance = 1000;
	REQUIRE_FALSE(CatchUp(watch, frame, 50, true, distance, 0).has_value());
	CHECK_FALSE(CatchUp(watch, frame, 28, false, distance, 0).has_value());
}

TEST_CASE("DownloadWatch drops a client that confirms in bursts at half the minimum rate", "[network_join]")
{
	/* 30 s worth at once, a single byte 28 s later, and the next burst 28 s after that: it is never
	 * silent for 30 s, and at each confirmation the last 30 s hold a burst. */
	DownloadWatch watch;
	uint32_t frame = 0, confirmed = 0;
	std::optional<uint32_t> dropped;
	for (uint32_t second = 0; second < 600 && !dropped.has_value(); second++) {
		uint32_t got = second % 56 == 0 ? DownloadWatch::WINDOW * MIN_RATE : second % 56 == 28 ? 1 : 0;
		if (Download(watch, frame, confirmed, 1, got).has_value()) dropped = second + 1;
	}
	REQUIRE(dropped.has_value());
	CHECK(*dropped <= 65);
}

TEST_CASE("CatchUpWatch counts the 60 s of a pause from its start", "[network_join]")
{
	CatchUpWatch watch(500);
	uint32_t frame = 500, distance = 100000;
	REQUIRE_FALSE(CatchUp(watch, frame, 100, false, distance, 1).has_value());
	auto dropped = CatchUp(watch, frame, 120, true, distance, 0);
	REQUIRE(dropped.has_value());
	CHECK(*dropped >= 60);
	CHECK(*dropped <= 61);
}

TEST_CASE("HasCaughtUp is true from one day behind the server", "[network_join]")
{
	static constexpr uint32_t DAY = Ticks::DAY_TICKS;
	CHECK(HasCaughtUp(1000, 1000));
	CHECK(HasCaughtUp(1001, 1000));
	CHECK(HasCaughtUp(1000, 1000 + DAY));
	/* Behind the last frame the client heard of, so behind every frame the server can be at by then. */
	for (uint32_t later : {0, 1, 100, 100000}) CHECK_FALSE(HasCaughtUp(1000, 1000 + DAY + 1 + later));
}

TEST_CASE("CatchUpSliceOver breaks off the catch-up of a client that has not joined only", "[network_join]")
{
	CHECK_FALSE(CatchUpSliceOver(false, CATCH_UP_SLICE - 1ms));
	CHECK(CatchUpSliceOver(false, CATCH_UP_SLICE));
	/* A picture is drawn after each slice, so slices would cap the frames a slow computer runs per picture. */
	for (auto spent : {CATCH_UP_SLICE, std::chrono::milliseconds(60s)}) CHECK_FALSE(CatchUpSliceOver(true, spent));
}
