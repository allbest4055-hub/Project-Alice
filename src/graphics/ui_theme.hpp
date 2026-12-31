#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Dark olive / steel look for the whole interface.
//
// The pictures of the interface belong to the player's own copy of the base game (and to mods). None of them is shipped with
// the engine: their pixels are recoloured in memory while they are loaded. Which picture gets which treatment is decided by
// assets/look_rules.txt and, for pictures that no rule names, by looking at their colours.
//
// This file and ui_theme.cpp do not depend on the rest of the engine, so that the recolouring can be tried out in a small
// stand-alone program.

namespace ui_theme {

enum class treatment : uint8_t {
	automatic, // look at the colours, then panel or keep
	keep, // unchanged
	panel, // window backgrounds, list rows, headers
	button, // like panel, with more contrast between the parts and the frames
	glyph, // like button, dark symbols on it become light
	symbol, // a coloured symbol on a plain field: the field becomes a plate, the symbol stays
	bar, // filled bars with text on them: colours stay but are dark enough for light text
	engrave, // drawings with dark ink on paper: light ink on a dark plate
	invert, // small dark symbols without a background: light symbols
	mute, // golden ornaments that stay: darker and less yellow
	frame, // only the golden parts are changed, the rest is unchanged
	desaturate, // less colourful and darker
	hide // fully transparent
};

struct region { // in parts of the width and height, 0.0 to 1.0
	float x = 0.0f;
	float y = 0.0f;
	float w = 0.0f;
	float h = 0.0f;
};

struct rule {
	std::string pattern;
	treatment action = treatment::automatic;
	std::vector<region> kept; // stays as it was (pictures inside of a background)
	std::vector<region> cleared; // becomes transparent (scrollwork at the edge)
	std::vector<region> flattened; // filled from its left and right side (scrollwork inside of a background)
	float brightness = 1.0f;
};

struct rgb {
	float r = 0.0f;
	float g = 0.0f;
	float b = 0.0f;
};

// true when the dark look is on; false until load_rules was called
bool active();
// reads the text of assets/look_rules.txt; an empty text turns the look off
void load_rules(std::string_view text);
bool rules_loaded();

// path as it is written in the .gfx file, any slashes and any case
rule const* find_rule(std::string_view path);
// false: this file is never touched (map, flags, portraits, event pictures, pictures of the engine that are not named in the rules)
bool applies_to(std::string_view path);

// pixels are rgba, 4 bytes, not premultiplied. Returns false when nothing was changed
bool restyle(uint8_t* pixels, int32_t width, int32_t height, std::string_view path);
bool restyle(uint8_t* pixels, int32_t width, int32_t height, rule const& how);
treatment guess_treatment(uint8_t const* pixels, int32_t width, int32_t height);

// backgrounds drawn from the vector files in assets/svg (cream paper with brown ink)
void restyle_vector_background(uint8_t* pixels, int32_t width, int32_t height);

// colours of text: black and dark colours become readable on dark plates, everything else is returned unchanged
rgb text_on_dark(rgb original);
// while one of these exists text_on_dark changes nothing (selected text is dark on light on purpose)
struct exact_text_colours {
	exact_text_colours();
	~exact_text_colours();
	exact_text_colours(exact_text_colours const&) = delete;
	exact_text_colours& operator=(exact_text_colours const&) = delete;
};
rgb ink();
rgb plate();
rgb rim();

} // namespace ui_theme
