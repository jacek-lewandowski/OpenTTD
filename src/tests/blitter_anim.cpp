/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file blitter_anim.cpp The animating blitters put on the screen what a loop over single pixels would put there. */

#include "../stdafx.h"

#include "../3rdparty/catch2/catch.hpp"

#include "../blitter/32bpp_anim.hpp"
#include "../blitter/40bpp_anim.hpp"
#include "../palette_func.h"
#include "../spritecache.h"
#include "../video/video_driver.hpp"

#include <random>

#include "../safeguards.h"

namespace {

/* The screen is narrower than its pitch, and the anim buffer of 32bpp-anim has a pitch of its own. */
constexpr int SCREEN_WIDTH = 90;
constexpr int SCREEN_HEIGHT = 48;
constexpr int SCREEN_PITCH = 100;

constexpr int SPRITE_WIDTH = 67;
constexpr int SPRITE_HEIGHT = 40;

/** A video driver that only offers the anim buffer the 40bpp blitter draws into. */
class VideoDriver_BlitterTest : public VideoDriver {
public:
	VideoDriver_BlitterTest() : VideoDriver(false, true)
	{
		this->buffer.resize(SCREEN_PITCH * SCREEN_HEIGHT);
		this->anim_buffer = this->buffer.data();
		this->anim_pitch = SCREEN_PITCH;
	}

	std::optional<std::string_view> Start(const StringList &) override { return std::nullopt; }
	void Stop() override {}
	void MakeDirty(int, int, int, int) override {}
	void MainLoop() override {}
	bool ChangeResolution(int, int) override { return false; }
	bool ToggleFullscreen(bool) override { return false; }
	std::string_view GetName() const override { return "blitter_test"; }

private:
	std::vector<uint8_t> buffer;
};

class FVideoDriver_BlitterTest : public DriverFactoryBase {
public:
	/* Priority 0: never picked by probing, only by its name. */
	FVideoDriver_BlitterTest() : DriverFactoryBase(Driver::Type::Video, 0, "blitter_test", "Video driver of the blitter test") {}
	std::unique_ptr<Driver> CreateInstance() const override { return std::make_unique<VideoDriver_BlitterTest>(); }
};

static FVideoDriver_BlitterTest _video_driver_factory;

/* The colour arithmetic of the blitters, which they keep to their subclasses. */
struct Arithmetic : Blitter_32bppBase {
	using Blitter_32bppBase::ComposeColourRGBA;
	using Blitter_32bppBase::ComposeColourRGBANoCheck;
	using Blitter_32bppBase::ComposeColourPANoCheck;
	using Blitter_32bppBase::MakeDark;
};

/** Points the screen at a buffer of our own and gives it back afterwards, with the palette. */
struct TestScreen {
	std::vector<uint32_t> pixels = std::vector<uint32_t>(SCREEN_PITCH * SCREEN_HEIGHT);
	DrawPixelInfo old_screen = _screen;
	Palette old_palette = _cur_palette;
	bool old_disable_anim = _screen_disable_anim;

	TestScreen()
	{
		_screen.dst_ptr = this->pixels.data();
		_screen.width = SCREEN_WIDTH;
		_screen.height = SCREEN_HEIGHT;
		_screen.pitch = SCREEN_PITCH;
		_screen_disable_anim = false;
	}

	~TestScreen()
	{
		_screen = this->old_screen;
		_cur_palette = this->old_palette;
		_screen_disable_anim = this->old_disable_anim;
	}
};

static Palette MakePalette(uint32_t seed)
{
	std::mt19937 random(seed);
	Palette palette{};
	for (Colour &colour : palette.palette) colour = Colour(random() % 256, random() % 256, random() % 256);
	palette.first_dirty = PALETTE_ANIM_START;
	palette.count_dirty = 256 - PALETTE_ANIM_START;
	return palette;
}

/* A third of the static indexes is remapped to nothing, the rest to static and animated colours. */
static std::array<uint8_t, 256> MakeRemap()
{
	std::mt19937 random(17);
	std::array<uint8_t, 256> remap{};
	for (uint i = 1; i < 256; i++) {
		switch (random() % 6) {
			case 0: case 1: remap[i] = 0; break;
			case 2: remap[i] = PALETTE_ANIM_START + random() % (256 - PALETTE_ANIM_START); break;
			default: remap[i] = 1 + random() % (PALETTE_ANIM_START - 1); break;
		}
	}
	return remap;
}

/**
 * A picture made of runs of 1 to 9 pixels of one alpha class, some longer. Within a run the remap channel and the
 * brightness are of one kind, with now and then a pixel of another one, so that every position of a group of four
 * meets a pixel that does not fit the others.
 */
static std::vector<SpriteLoader::CommonPixel> MakePixels(const std::array<uint8_t, 256> &remap, uint32_t seed)
{
	std::mt19937 random(seed);
	auto pick = [&](auto &&fits) {
		uint8_t m;
		do {
			m = random() % 256;
		} while (!fits(m));
		return m;
	};
	auto channel = [&](uint kind) -> uint8_t {
		switch (kind) {
			case 0: return 0;
			case 1: return pick([&](uint8_t m) { return m != 0 && m < PALETTE_ANIM_START && remap[m] != 0; });
			case 2: return pick([&](uint8_t m) { return m != 0 && remap[m] == 0; });
			case 3: return pick([](uint8_t m) { return m >= PALETTE_ANIM_START; });
			default: return random() % 256;
		}
	};

	std::vector<SpriteLoader::CommonPixel> pixels(SPRITE_WIDTH * SPRITE_HEIGHT);
	for (int y = 0; y < SPRITE_HEIGHT; y++) {
		for (int x = 0; x < SPRITE_WIDTH;) {
			int length = random() % 8 == 0 ? 10 + random() % 20 : 1 + random() % 9;
			uint alpha_class = random() % 8; // 0: transparent, 1: partly, others: opaque
			uint kind = random() % 5;
			bool usual_brightness = random() % 3 != 0;
			for (; length > 0 && x < SPRITE_WIDTH; length--, x++) {
				SpriteLoader::CommonPixel &p = pixels[y * SPRITE_WIDTH + x];
				p.a = alpha_class == 0 ? 0 : alpha_class == 1 ? 1 + random() % 254 : 255;
				p.m = channel(random() % 8 == 0 ? random() % 5 : kind);
				/* The brightness is the largest of the three; black stands for the usual one. */
				uint brightness = usual_brightness && random() % 8 != 0 ? DEFAULT_BRIGHTNESS : random() % 256;
				p.r = brightness;
				p.g = random() % (brightness + 1);
				p.b = random() % (brightness + 1);
				if (random() % 2 == 0) std::swap(p.r, p.g);
			}
		}
	}
	return pixels;
}

struct Clip {
	int skip_left, width, skip_top, height, left, top;
};

static constexpr Clip CLIPS[] = {
	{ 0, SPRITE_WIDTH, 0, SPRITE_HEIGHT,  0, 0},
	{ 1, SPRITE_WIDTH - 1, 0, SPRITE_HEIGHT,  1, 1},
	{ 2, 61, 3, 30,  5, 2},
	{ 3, 50, 1, 39, 11, 3},
	{ 5, 33, 7, 20,  2, 8},
	{ 7, 9, 0, 40, 23, 0},
	{13, 4, 2, 38,  3, 1},
	{ 0, 1, 0, 40, 89, 0},
	{29, 38, 0, 40, 50, 5},
};

static constexpr BlitterMode MODES[] = {BlitterMode::Normal, BlitterMode::ColourRemap, BlitterMode::CrashRemap};

/** The colour of an opaque or partly opaque pixel as 32bpp-anim stores it when it encodes a sprite. */
static Colour EncodedColour32(const SpriteLoader::CommonPixel &p)
{
	if (p.m == 0) return Colour(p.r, p.g, p.b, p.a);
	Colour c = AdjustBrightness(_cur_palette.palette[p.m], GetColourBrightness(Colour(p.r, p.g, p.b)));
	return Colour(c.r, c.g, c.b, p.a);
}

/** What 32bpp-anim has to do with one pixel. */
static void Expect32(BlitterMode mode, const SpriteLoader::CommonPixel &p, Colour encoded, const std::array<uint8_t, 256> &remap,
		const Palette &palette, Colour &dst, uint16_t &anim)
{
	const uint8_t brightness = p.m == 0 ? 0 : GetColourBrightness(Colour(p.r, p.g, p.b));
	const uint16_t value = p.m | brightness << 8;
	const bool opaque = p.a == 255;

	if (mode == BlitterMode::Normal) {
		const bool animated = p.m >= PALETTE_ANIM_START;
		const Colour c = animated ? AdjustBrightness(palette.palette[p.m], brightness) : encoded;
		anim = opaque ? value : 0;
		dst = opaque ? c : (animated ? Arithmetic::ComposeColourPANoCheck(c, p.a, dst) : Arithmetic::ComposeColourRGBANoCheck(c.r, c.g, c.b, p.a, dst));
		return;
	}

	if (p.m == 0) {
		anim = 0;
		if (mode == BlitterMode::CrashRemap) {
			const uint8_t g = Arithmetic::MakeDark(encoded.r, encoded.g, encoded.b);
			dst = Arithmetic::ComposeColourRGBA(g, g, g, p.a, dst);
		} else {
			dst = opaque ? encoded : Arithmetic::ComposeColourRGBANoCheck(encoded.r, encoded.g, encoded.b, p.a, dst);
		}
		return;
	}

	const uint8_t r = remap[p.m];
	anim = opaque ? r | brightness << 8 : 0;
	if (r == 0) return;
	const Colour c = AdjustBrightness(palette.palette[r], brightness);
	dst = opaque ? c : Arithmetic::ComposeColourPANoCheck(c, p.a, dst);
}

/** What 40bpp-anim has to do with one pixel. */
static void Expect40(BlitterMode mode, const SpriteLoader::CommonPixel &p, const std::array<uint8_t, 256> &remap, Colour &dst, uint8_t &anim)
{
	const Colour raw(p.r, p.g, p.b, p.a);
	const bool crash = mode == BlitterMode::CrashRemap;
	const Colour plain = crash && p.m == 0 ? Arithmetic::MakeDark(raw) : raw;
	/* What is on the screen: the RGB buffer holds only the brightness where the anim buffer has a colour. */
	const Colour shown = anim != 0 ? AdjustBrightness(_cur_palette.palette[anim], GetColourBrightness(dst)) : dst;

	if (p.a == 255) {
		if (mode == BlitterMode::Normal) {
			dst = raw;
			anim = p.m;
		} else if (p.m == 0) {
			dst = plain;
			anim = 0;
		} else if (remap[p.m] != 0) {
			dst = raw;
			anim = remap[p.m];
		}
		return;
	}

	if (p.m == 0) {
		dst = Arithmetic::ComposeColourRGBANoCheck(plain.r, plain.g, plain.b, p.a, shown);
		anim = 0;
		return;
	}

	const uint8_t index = mode == BlitterMode::Normal ? p.m : remap[p.m];
	if (index == 0) return;
	dst = Arithmetic::ComposeColourPANoCheck(_cur_palette.palette[index], p.a, shown);
	anim = mode == BlitterMode::Normal ? p.m : 0;
}

/**
 * Draw the picture with every clipping and mode over random contents and compare screen and anim buffer with the
 * loop over single pixels.
 * @tparam Tanim Type of an element of the anim buffer.
 */
template <typename Tanim, typename Texpect>
static void CheckDrawing(Blitter &blitter, const void *sprite, const std::vector<SpriteLoader::CommonPixel> &pixels,
		const std::array<uint8_t, 256> &remap, std::vector<uint32_t> &screen, Tanim *anim, int anim_pitch, Texpect expect)
{
	std::mt19937 random(29);
	for (BlitterMode mode : MODES) {
		for (const Clip &clip : CLIPS) {
			for (uint32_t &pixel : screen) pixel = 0xFF000000 | random();
			for (int i = 0; i < anim_pitch * SCREEN_HEIGHT; i++) anim[i] = random() % 2 == 0 ? 0 : random();
			std::vector<uint32_t> expected_screen = screen;
			std::vector<Tanim> expected_anim(anim, anim + anim_pitch * SCREEN_HEIGHT);

			for (int y = 0; y < clip.height; y++) {
				for (int x = 0; x < clip.width; x++) {
					const SpriteLoader::CommonPixel &p = pixels[(clip.skip_top + y) * SPRITE_WIDTH + clip.skip_left + x];
					if (p.a == 0) continue;
					uint32_t &d = expected_screen[(clip.top + y) * SCREEN_PITCH + clip.left + x];
					Colour colour(d);
					expect(mode, p, colour, expected_anim[(clip.top + y) * anim_pitch + clip.left + x]);
					d = colour.data;
				}
			}

			Blitter::BlitterParams bp{};
			bp.sprite = sprite;
			bp.remap = remap.data();
			bp.skip_left = clip.skip_left;
			bp.skip_top = clip.skip_top;
			bp.width = clip.width;
			bp.height = clip.height;
			bp.sprite_width = SPRITE_WIDTH;
			bp.sprite_height = SPRITE_HEIGHT;
			bp.left = clip.left;
			bp.top = clip.top;
			bp.dst = screen.data();
			bp.pitch = SCREEN_PITCH;
			blitter.Draw(&bp, mode, ZoomLevel::Min);

			INFO("mode " << static_cast<int>(mode) << ", skip_left " << clip.skip_left << ", width " << clip.width);
			const size_t screen_index = std::ranges::mismatch(screen, expected_screen).in1 - screen.begin();
			INFO("first screen pixel that differs: " << screen_index % SCREEN_PITCH << "," << screen_index / SCREEN_PITCH);
			CHECK(screen == expected_screen);
			const std::vector<Tanim> drawn_anim(anim, anim + expected_anim.size());
			const size_t anim_index = std::ranges::mismatch(drawn_anim, expected_anim).in1 - drawn_anim.begin();
			INFO("first anim value that differs: " << anim_index % anim_pitch << "," << anim_index / anim_pitch);
			CHECK(drawn_anim == expected_anim);
		}
	}
}

/* A sprite of one zoom level only, which is how the blitters encode a font's. */
static UniquePtrSpriteAllocator Encode(Blitter &blitter, std::vector<SpriteLoader::CommonPixel> &pixels)
{
	SpriteLoader::SpriteCollection sprite{};
	sprite[ZoomLevel::Min].width = SPRITE_WIDTH;
	sprite[ZoomLevel::Min].height = SPRITE_HEIGHT;
	sprite[ZoomLevel::Min].data = pixels.data();
	UniquePtrSpriteAllocator allocator;
	blitter.Encode(SpriteType::Font, sprite, allocator);
	return allocator;
}

static const void *SpriteData(const UniquePtrSpriteAllocator &allocator)
{
	return reinterpret_cast<const Sprite *>(allocator.data.get())->data;
}

} // namespace

TEST_CASE("32bpp-anim draws what a loop over single pixels draws")
{
	TestScreen screen;
	_cur_palette = MakePalette(1);
	DriverFactoryBase::SelectDriver("blitter_test", Driver::Type::Video);
	Blitter_32bppAnim blitter;
	blitter.PostResize();

	const std::array<uint8_t, 256> remap = MakeRemap();
	/* The palette of the game while sprites are encoded stays; the blitter's own one is animated. */
	const Palette animated = MakePalette(2);
	for (const Palette &palette : {_cur_palette, animated}) {
		blitter.PaletteAnimate(palette);
		for (uint32_t seed = 100; seed < 104; seed++) {
			std::vector<SpriteLoader::CommonPixel> pixels = MakePixels(remap, seed);
			const UniquePtrSpriteAllocator sprite = Encode(blitter, pixels);
			uint16_t *anim = blitter.ScreenToAnimationBuffer(screen.pixels.data());
			const int anim_pitch = static_cast<int>(blitter.ScreenToAnimationBuffer(screen.pixels.data() + SCREEN_PITCH) - anim);
			CheckDrawing(blitter, SpriteData(sprite), pixels, remap, screen.pixels, anim, anim_pitch,
					[&](BlitterMode mode, const SpriteLoader::CommonPixel &p, Colour &dst, uint16_t &value) {
						Expect32(mode, p, EncodedColour32(p), remap, palette, dst, value);
					});
		}
	}
}

TEST_CASE("40bpp-anim draws what a loop over single pixels draws")
{
	TestScreen screen;
	_cur_palette = MakePalette(1);
	DriverFactoryBase::SelectDriver("blitter_test", Driver::Type::Video);
	Blitter_40bppAnim blitter;

	const std::array<uint8_t, 256> remap = MakeRemap();
	/* The video driver animates the palette, so the blitter only meets the new one when it blends. */
	for (uint32_t palette_seed = 1; palette_seed <= 2; palette_seed++) {
		_cur_palette = MakePalette(palette_seed);
		for (uint32_t seed = 100; seed < 104; seed++) {
			std::vector<SpriteLoader::CommonPixel> pixels = MakePixels(remap, seed);
			const UniquePtrSpriteAllocator sprite = Encode(blitter, pixels);
			CheckDrawing(blitter, SpriteData(sprite), pixels, remap, screen.pixels, VideoDriver::GetInstance()->GetAnimBuffer(), SCREEN_PITCH,
					[&](BlitterMode mode, const SpriteLoader::CommonPixel &p, Colour &dst, uint8_t &value) {
						Expect40(mode, p, remap, dst, value);
					});
		}
	}
}
