/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file lzma_save_filter.cpp Tests for the multithreaded LZMA savegame compression. */

#include "../stdafx.h"

#include "../3rdparty/catch2/catch.hpp"

#if defined(WITH_LIBLZMA)

#include <lzma.h>

#include <random>

#include "../saveload/saveload_filter.h"

#include "../safeguards.h"

/** Level with the smallest compressor blocks (1 MiB), so that little data spans several of them. */
static constexpr uint8_t LEVEL = 0;

/** Keeps what the compressor writes. */
struct VectorSaveFilter : SaveFilter {
	std::vector<uint8_t> data;

	VectorSaveFilter() : SaveFilter(nullptr) {}

	void Write(const uint8_t *buf, size_t len) override
	{
		this->data.insert(this->data.end(), buf, buf + len);
	}
};

/** Data that compresses to about half, so the output needs many buffers of the filter. */
static std::vector<uint8_t> TestData(size_t size)
{
	std::vector<uint8_t> data(size);
	std::mt19937 random(1); // It must not repeat within a dictionary of the compressor.
	for (uint8_t &byte : data) byte = random() & 0x0F;
	return data;
}

/** Write as the dumper does: in pieces. */
static void WriteInPieces(SaveFilter &filter, const std::vector<uint8_t> &data)
{
	for (size_t pos = 0; pos < data.size(); pos += 128 * 1024) {
		filter.Write(data.data() + pos, std::min<size_t>(data.size() - pos, 128 * 1024));
	}
}

static std::vector<uint8_t> Compress(const std::vector<uint8_t> &data, uint threads)
{
	auto sink = std::make_shared<VectorSaveFilter>();
	auto filter = CreateLZMASaveFilter(sink, LEVEL, threads);
	WriteInPieces(*filter, data);
	filter->Finish();
	return sink->data;
}

/** Decode with the decoder of the game, one output buffer at a time; a cut stream never ends. */
static std::vector<uint8_t> Decompress(const std::vector<uint8_t> &packed)
{
	lzma_stream stream = LZMA_STREAM_INIT;
	REQUIRE(lzma_auto_decoder(&stream, 1 << 28, 0) == LZMA_OK);
	stream.next_in = packed.data();
	stream.avail_in = packed.size();

	std::vector<uint8_t> data;
	std::array<uint8_t, 65536> buffer;
	lzma_ret result;
	do {
		stream.next_out = buffer.data();
		stream.avail_out = buffer.size();
		result = lzma_code(&stream, LZMA_FINISH);
		data.insert(data.end(), buffer.data(), buffer.data() + (buffer.size() - stream.avail_out));
	} while (result == LZMA_OK);
	lzma_end(&stream);
	CHECK(result == LZMA_STREAM_END);
	return data;
}

/** Number of compressor blocks, from the index at the end of the stream. */
static lzma_vli BlockCount(const std::vector<uint8_t> &packed)
{
	REQUIRE(packed.size() > 2 * LZMA_STREAM_HEADER_SIZE);
	const uint8_t *footer = packed.data() + packed.size() - LZMA_STREAM_HEADER_SIZE;
	lzma_stream_flags flags;
	REQUIRE(lzma_stream_footer_decode(&flags, footer) == LZMA_OK);

	lzma_index *index = nullptr;
	uint64_t memlimit = UINT64_MAX;
	size_t pos = 0;
	REQUIRE(lzma_index_buffer_decode(&index, &memlimit, nullptr, footer - flags.backward_size, &pos, flags.backward_size) == LZMA_OK);
	lzma_vli count = lzma_index_block_count(index);
	lzma_index_end(index, nullptr);
	return count;
}

TEST_CASE("LZMA compression leaves one processor free and uses at most four threads", "[lzma]")
{
	CHECK(LZMAEncoderThreads(0) == 1); // The number of processors is unknown.
	CHECK(LZMAEncoderThreads(1) == 1);
	CHECK(LZMAEncoderThreads(2) == 1);
	CHECK(LZMAEncoderThreads(4) == 3);
	CHECK(LZMAEncoderThreads(8) == 4);
	CHECK(LZMAEncoderThreads(64) == 4);
}

TEST_CASE("LZMA save filter writes a complete stream with any number of threads", "[lzma]")
{
	const std::vector<uint8_t> data = TestData(8 * 1024 * 1024);
	for (uint threads : {1, 4}) {
		CAPTURE(threads);
		const std::vector<uint8_t> packed = Compress(data, threads);
		CHECK((Decompress(packed) == data)); // Parentheses: do not print megabytes on failure.
		if (threads == 1) {
			CHECK(BlockCount(packed) == 1);
		} else {
			CHECK(BlockCount(packed) > 1);
		}
	}
}

TEST_CASE("LZMA save filter keeps writing at a level above the default", "[lzma]")
{
	/* A joining client gives up when nothing arrives for a while. Several threads write a
	 * block only when it is done, and at this level a block is 24 MiB. */
	const std::vector<uint8_t> data = TestData(8 * 1024 * 1024);
	auto sink = std::make_shared<VectorSaveFilter>();
	auto filter = CreateLZMASaveFilter(sink, 6, 4);
	WriteInPieces(*filter, data);
	CHECK(sink->data.size() > 1024 * 1024);
}

#endif /* WITH_LIBLZMA */
