#include "ui_theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <thread>
#include <utility>

namespace ui_theme {

namespace {

struct theme_state {
	std::vector<rule> rules;
	bool loaded = false;
	bool dark = false;
	int32_t exact_text = 0;
};
theme_state current_theme;

float ramp(float from, float to, float v) {
	return std::clamp((v - from) / (to - from), 0.0f, 1.0f);
}
float mix(float a, float b, float t) {
	return a + (b - a) * t;
}
uint8_t to_byte(float v) {
	return uint8_t(std::clamp(v, 0.0f, 255.0f) + 0.5f);
}
char lower_path_char(char c) {
	if(c == '\\')
		return '/';
	if(c >= 'A' && c <= 'Z')
		return char(c - 'A' + 'a');
	return c;
}
std::string normal_path(std::string_view path) {
	std::string result;
	result.reserve(path.size());
	for(char c : path) {
		char n = lower_path_char(c);
		if(n == '/' && !result.empty() && result.back() == '/')
			continue;
		result.push_back(n);
	}
	return result;
}
// mods replace .tga by .dds and the other way round, so the ending does not count
std::string_view without_extension(std::string_view path) {
	auto dot = path.find_last_of('.');
	auto slash = path.find_last_of('/');
	if(dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash))
		return path;
	return path.substr(0, dot);
}
bool glob_match(std::string_view pattern, std::string_view text) {
	size_t p = 0;
	size_t t = 0;
	size_t star = std::string_view::npos;
	size_t retry = 0;
	while(t < text.size()) {
		if(p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t]) && pattern[p] != '*') {
			++p;
			++t;
		} else if(p < pattern.size() && pattern[p] == '*') {
			star = p++;
			retry = t;
		} else if(star != std::string_view::npos) {
			p = star + 1;
			t = ++retry;
		} else {
			return false;
		}
	}
	while(p < pattern.size() && pattern[p] == '*')
		++p;
	return p == pattern.size();
}

std::string_view trimmed(std::string_view s) {
	while(!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r'))
		s.remove_prefix(1);
	while(!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
		s.remove_suffix(1);
	return s;
}
bool parse_treatment(std::string_view name, treatment& out) {
	static constexpr std::pair<std::string_view, treatment> names[] = {
		{ "auto", treatment::automatic }, { "keep", treatment::keep }, { "panel", treatment::panel }, { "button", treatment::button },
		{ "glyph", treatment::glyph }, { "symbol", treatment::symbol }, { "bar", treatment::bar }, { "engrave", treatment::engrave }, { "invert", treatment::invert }, { "mute", treatment::mute },
		{ "frame", treatment::frame }, { "desaturate", treatment::desaturate }, { "hide", treatment::hide }
	};
	for(auto& n : names) {
		if(n.first == name) {
			out = n.second;
			return true;
		}
	}
	return false;
}
// numbers are written with a point; std::from_chars for float is missing in some standard libraries, so by hand
bool parse_number(std::string_view& s, float& out) {
	while(!s.empty() && (s.front() == ' ' || s.front() == ','))
		s.remove_prefix(1);
	float value = 0.0f;
	float place = 0.0f;
	size_t used = 0;
	for(; used < s.size(); ++used) {
		char c = s[used];
		if(c >= '0' && c <= '9') {
			if(place == 0.0f) {
				value = value * 10.0f + float(c - '0');
			} else {
				value += float(c - '0') * place;
				place *= 0.1f;
			}
		} else if(c == '.' && place == 0.0f) {
			place = 0.1f;
		} else {
			break;
		}
	}
	s.remove_prefix(used);
	out = value;
	return used > 0;
}
bool parse_region(std::string_view s, region& out) {
	return parse_number(s, out.x) && parse_number(s, out.y) && parse_number(s, out.w) && parse_number(s, out.h);
}
void parse_line(std::string_view line) {
	if(auto hash = line.find('#'); hash != std::string_view::npos)
		line = line.substr(0, hash);
	auto equals = line.find('=');
	if(equals == std::string_view::npos)
		return;
	auto left = trimmed(line.substr(0, equals));
	auto right = trimmed(line.substr(equals + 1));
	if(left.empty() || right.empty())
		return;
	if(left == "theme") {
		current_theme.dark = right == "dark";
		return;
	}

	rule r;
	r.pattern = normal_path(left);
	auto end = right.find(' ');
	if(!parse_treatment(right.substr(0, end), r.action))
		return;
	while(end != std::string_view::npos) {
		right = trimmed(right.substr(end));
		auto close = right.find(')');
		if(close == std::string_view::npos)
			break;
		auto open = right.find('(');
		if(open == std::string_view::npos || open > close)
			break;
		auto name = trimmed(right.substr(0, open));
		auto inside = right.substr(open + 1, close - open - 1);
		region box;
		if(name == "keep" && parse_region(inside, box)) {
			r.kept.push_back(box);
		} else if(name == "clear" && parse_region(inside, box)) {
			r.cleared.push_back(box);
		} else if(name == "flat" && parse_region(inside, box)) {
			r.flattened.push_back(box);
		} else if(name == "bright") {
			parse_number(inside, r.brightness);
		}
		end = close + 1;
		if(end >= right.size())
			break;
	}
	current_theme.rules.push_back(std::move(r));
}

// what a pixel is made of; the parts are weights from 0 to 1
struct pixel_kind {
	float lum = 0.0f; // 0 to 255
	float gold = 0.0f; // gold, bronze, brown wood
	float marble = 0.0f; // green
	float tan = 0.0f; // sand colour, marks the selected row of many lists
	float vivid = 0.0f; // colours that carry a meaning: red, blue, violet, light green
};

pixel_kind classify(float r, float g, float b) {
	pixel_kind k;
	k.lum = 0.299f * r + 0.587f * g + 0.114f * b;
	float high = std::max({ r, g, b });
	float low = std::min({ r, g, b });
	float chroma = high - low;
	if(high < 8.0f || chroma < 4.0f)
		return k;
	float saturation = chroma / high;
	// very dark pixels have a random hue
	float certain = ramp(8.0f, 40.0f, high);

	float hue = 0.0f; // degrees
	if(high == r)
		hue = 60.0f * (g - b) / chroma;
	else if(high == g)
		hue = 120.0f + 60.0f * (b - r) / chroma;
	else
		hue = 240.0f + 60.0f * (r - g) / chroma;
	if(hue < 0.0f)
		hue += 360.0f;

	float warm = ramp(12.0f, 24.0f, hue) * (1.0f - ramp(62.0f, 72.0f, hue));
	k.gold = warm * ramp(0.34f, 0.46f, saturation) * certain;
	// parchment is redder (hue about 40) and plain stone paler than the rows that mark a selection
	float marked = ramp(43.0f, 46.0f, hue) * (1.0f - ramp(52.5f, 55.0f, hue)) * ramp(0.19f, 0.27f, saturation);
	k.tan = warm * certain * std::max(marked, ramp(30.0f, 40.0f, hue) * ramp(0.29f, 0.40f, saturation));
	float green = ramp(72.0f, 88.0f, hue) * (1.0f - ramp(168.0f, 184.0f, hue));
	k.marble = green * ramp(0.10f, 0.26f, saturation) * certain;
	// a green that is far brighter than marble is a lamp or a bar
	float lamp = green * ramp(0.62f, 0.75f, saturation) * ramp(135.0f, 175.0f, high);
	k.marble *= 1.0f - lamp;
	float other = (1.0f - warm) * (1.0f - green);
	k.vivid = std::max(lamp, other * ramp(0.42f, 0.62f, saturation) * ramp(50.0f, 110.0f, high));
	return k;
}

// runs body(first row, row after the last one); window backgrounds are large enough to be worth a few threads
template<typename F>
void for_rows(int32_t width, int32_t height, F const& body) {
	int32_t const parts = width * height > 150000 ? std::clamp(int32_t(std::thread::hardware_concurrency()), 1, 4) : 1;
	std::vector<std::thread> helpers;
	for(int32_t i = 1; i < parts; ++i)
		helpers.emplace_back([&body, height, parts, i]() { body(height * i / parts, height * (i + 1) / parts); });
	body(0, height / parts);
	for(auto& h : helpers)
		h.join();
}

// the mean of a (2 * radius + 1) square around every pixel; outside of the picture counts as zero
void box_mean(std::vector<float>& values, int32_t width, int32_t height, int32_t radius) {
	auto const row_length = size_t(width);
	float const scale = 1.0f / float((2 * radius + 1) * (2 * radius + 1));
	std::vector<float> source(values.size());
	for(int32_t y = 0; y < height; ++y) {
		float const* in = values.data() + size_t(y) * row_length;
		float* out = source.data() + size_t(y) * row_length;
		float sum = 0.0f;
		for(int32_t x = 0; x < std::min(radius, width); ++x)
			sum += in[x];
		for(int32_t x = 0; x < width; ++x) {
			if(x + radius < width)
				sum += in[x + radius];
			if(x - radius - 1 >= 0)
				sum -= in[x - radius - 1];
			out[x] = sum;
		}
	}
	// whole rows at once, that is much faster than going down column by column
	std::vector<float> sums(row_length);
	auto add_row = [&](int32_t y, float sign) {
		if(y < 0 || y >= height)
			return;
		float const* in = source.data() + size_t(y) * row_length;
		for(size_t x = 0; x < row_length; ++x)
			sums[x] += in[x] * sign;
	};
	for(int32_t y = 0; y < radius; ++y)
		add_row(y, 1.0f);
	for(int32_t y = 0; y < height; ++y) {
		add_row(y + radius, 1.0f);
		add_row(y - radius - 1, -1.0f);
		float* out = values.data() + size_t(y) * row_length;
		for(size_t x = 0; x < row_length; ++x)
			out[x] = sums[x] * scale;
	}
}

struct plate_values {
	float base = 10.0f; // brightness of black
	float paper = 60.0f; // brightness that white gets on top of it
	float header = 21.0f; // the same for the darkest marble
	float marble = 0.09f;
	float slope = 0.10f; // gradient from top to bottom
	float hue = 0.22f; // how much of a faint colour stays
};

rgb plate_colour(float r, float g, float b, pixel_kind const& k, plate_values const& v) {
	// light areas come closer together, dark dividing lines stay dark
	float light = k.lum / 255.0f;
	float level = mix(v.base + v.paper * light * std::sqrt(light), v.header + k.lum * v.marble, k.marble);
	// olive for paper and marble, steel for grey-blue stone
	float cool = ramp(4.0f, 26.0f, b - r) * (1.0f - k.marble);
	rgb out{ level * mix(0.90f, 0.88f, cool), level * mix(1.09f, 1.03f, cool), level * mix(0.82f, 1.10f, cool) };
	// pink, green and blue columns of tables stay different from each other
	float colourful = v.hue * (1.0f - k.marble) * (1.0f - k.gold);
	float faint_r = r - k.lum;
	float faint_b = b - k.lum;
	// paper is warm by itself, that is not a colour with a meaning
	if(faint_r > 0.0f && faint_b < 0.0f) {
		faint_r = std::max(0.0f, faint_r - 14.0f);
		faint_b = std::min(0.0f, faint_b + 30.0f);
	}
	out.r += faint_r * colourful;
	out.g += (g - k.lum) * colourful * 0.5f;
	out.b += faint_b * colourful * 0.7f;

	float warm_level = v.base + k.lum * 0.36f;
	out.r = mix(out.r, warm_level * 1.12f, k.tan);
	out.g = mix(out.g, warm_level * 1.00f, k.tan);
	out.b = mix(out.b, warm_level * 0.56f, k.tan);
	return out;
}

bool inside(region const& box, float x, float y) {
	return x >= box.x && x < box.x + box.w && y >= box.y && y < box.y + box.h;
}

void restyle_plates(uint8_t* pixels, int32_t width, int32_t height, rule const& how) {
	auto const count = size_t(width) * size_t(height);
	plate_values v;
	if(how.action != treatment::panel) {
		v.base = 11.0f;
		v.paper = 66.0f;
		v.header = 15.0f;
		v.marble = 0.36f;
		v.slope = 0.20f;
	}

	// the most common colour of the picture is the field behind the symbol
	float field_r = 0.0f;
	float field_g = 0.0f;
	float field_b = 0.0f;
	if(how.action == treatment::symbol) {
		std::vector<uint32_t> histogram(4096);
		for(size_t i = 0; i < count; ++i) {
			auto* p = pixels + i * 4;
			if(p[3] > 200)
				++histogram[size_t((p[0] >> 4) << 8 | (p[1] >> 4) << 4 | (p[2] >> 4))];
		}
		auto most = size_t(std::max_element(histogram.begin(), histogram.end()) - histogram.begin());
		field_r = float((most >> 8) << 4) + 8.0f;
		field_g = float(((most >> 4) & 15) << 4) + 8.0f;
		field_b = float((most & 15) << 4) + 8.0f;
	}

	// 1 where the field is. It starts in plain areas and grows from there, so that light parts inside of a symbol stay
	std::vector<uint8_t> is_field;
	if(how.action == treatment::symbol) {
		auto away = [&](size_t i) {
			auto* p = pixels + i * 4;
			return std::abs(p[0] - field_r) + std::abs(p[1] - field_g) + std::abs(p[2] - field_b);
		};
		is_field.resize(count);
		std::vector<float> plain(count);
		for(size_t i = 0; i < count; ++i)
			plain[i] = away(i) < 60.0f ? 1.0f : 0.0f;
		auto close_by = plain;
		box_mean(close_by, width, height, 1);
		std::vector<size_t> open;
		for(size_t i = 0; i < count; ++i) {
			if(close_by[i] > 0.95f) {
				is_field[i] = 1;
				open.push_back(i);
			}
		}
		while(!open.empty()) {
			auto const i = open.back();
			open.pop_back();
			auto const x = i % size_t(width);
			auto visit = [&](size_t n) {
				if(is_field[n] == 0 && away(n) < 75.0f) {
					is_field[n] = 1;
					open.push_back(n);
				}
			};
			if(x > 0)
				visit(i - 1);
			if(x + 1 < size_t(width))
				visit(i + 1);
			if(i >= size_t(width))
				visit(i - size_t(width));
			if(i + size_t(width) < count)
				visit(i + size_t(width));
		}
	}

	std::vector<pixel_kind> kinds(count);
	std::vector<float> gold(count);
	std::vector<float> gold_lum(count);
	std::vector<float> near_lum(count);
	std::vector<float> tan(count);
	for_rows(width, height, [&](int32_t first, int32_t end) {
		for(size_t i = size_t(first) * size_t(width); i < size_t(end) * size_t(width); ++i) {
			auto* p = pixels + i * 4;
			if(p[3] == 0)
				continue;
			kinds[i] = classify(p[0], p[1], p[2]);
			gold[i] = p[3] > 40 ? kinds[i].gold : 0.0f;
			gold_lum[i] = gold[i] * kinds[i].lum;
			near_lum[i] = kinds[i].lum;
			tan[i] = kinds[i].tan;
		}
	});
	auto const above_zero = [](float weight) { return weight > 0.0f; };
	bool const any_gold = std::any_of(gold.begin(), gold.end(), above_zero);
	bool const any_tan = std::any_of(tan.begin(), tan.end(), above_zero);
	if(any_gold) {
		box_mean(gold, width, height, 2);
		box_mean(gold_lum, width, height, 2);
	}
	box_mean(near_lum, width, height, 3);
	if(any_tan) {
		// grainy paper is often just at the limit: decide for areas, not for single pixels
		box_mean(tan, width, height, 3);
		for(size_t i = 0; i < count; ++i)
			kinds[i].tan = ramp(0.35f, 0.70f, tan[i]);
	}

	// the visible part, without see-through margins: its outline is not a symbol
	int32_t left = width;
	int32_t right = 0;
	int32_t top = height;
	int32_t bottom = 0;
	if(how.action == treatment::glyph) {
		for(int32_t y = 0; y < height; ++y) {
			for(int32_t x = 0; x < width; ++x) {
				if(pixels[(size_t(y) * size_t(width) + size_t(x)) * 4 + 3] > 200) {
					left = std::min(left, x);
					right = std::max(right, x);
					top = std::min(top, y);
					bottom = std::max(bottom, y);
				}
			}
		}
	}

	float const ink_light = 236.0f;
	for_rows(width, height, [&](int32_t first, int32_t end) {
		for(int32_t y = first; y < end; ++y) {
			float along = height > 1 ? float(y) / float(height - 1) : 0.5f;
			float shade = how.brightness * (1.0f + v.slope * (0.5f - along) * 2.0f);
			for(int32_t x = 0; x < width; ++x) {
				auto const i = size_t(y) * size_t(width) + size_t(x);
				auto* p = pixels + i * 4;
				if(p[3] == 0)
					continue;
				float r = p[0];
				float g = p[1];
				float b = p[2];
				auto const& k = kinds[i];

				rgb out = plate_colour(r, g, b, k, v);
				out.r *= shade;
				out.g *= shade;
				out.b *= shade;

				// thin yellowish lines around dark fields are pale gold
				float line = ramp(18.0f, 40.0f, k.lum - near_lum[i]) * (1.0f - ramp(70.0f, 100.0f, near_lum[i])) * ramp(8.0f, 24.0f, std::min(r, g) - b);
				if(line > 0.0f) {
					out.r = mix(out.r, 142.0f, line);
					out.g = mix(out.g, 116.0f, line);
					out.b = mix(out.b, 64.0f, line);
				}
				if(k.gold > 0.0f) {
					// a broad band or a field of gold becomes a warm plate, only its edges and thin lines stay gold
					float filled = std::max(ramp(0.72f, 0.92f, gold[i]), 1.0f - ramp(8.0f, 22.0f, std::abs(k.lum - near_lum[i])));
					float around = gold[i] > 0.01f ? gold_lum[i] / gold[i] : k.lum;
					float level = (v.base + around * 0.32f) * shade;
					// inside of a chain or a carved frame the pattern is smoothed away
					float shine = std::clamp(mix(k.lum, around * 0.9f, ramp(0.36f, 0.56f, gold[i])) / 135.0f, 0.22f, 1.05f);
					rgb gilded{
						mix(150.0f * shine, level * 1.12f, filled),
						mix(122.0f * shine, level * 1.00f, filled),
						mix(66.0f * shine, level * 0.56f, filled)
					};
					out.r = mix(out.r, gilded.r, k.gold);
					out.g = mix(out.g, gilded.g, k.gold);
					out.b = mix(out.b, gilded.b, k.gold);
				}
				if(k.vivid > 0.0f) {
					out.r = mix(out.r, r * 0.9f, k.vivid);
					out.g = mix(out.g, g * 0.9f, k.vivid);
					out.b = mix(out.b, b * 0.9f, k.vivid);
				}
				if(how.action == treatment::symbol && x > 1 && y > 1 && x < width - 2 && y < height - 2) {
					if(is_field[i] == 0) {
						out.r = r;
						out.g = g;
						out.b = b;
					}
				}
				if(how.action == treatment::glyph && k.lum < 100.0f && x > left + 2 && y > top + 2 && x < right - 2 && y < bottom - 2) {
					float symbol = (1.0f - ramp(40.0f, 100.0f, k.lum)) * (1.0f - k.vivid);
					out.r = mix(out.r, ink_light, symbol);
					out.g = mix(out.g, ink_light * 0.95f, symbol);
					out.b = mix(out.b, ink_light * 0.82f, symbol);
				}

				if(!how.kept.empty()) {
					float fx = (float(x) + 0.5f) / float(width);
					float fy = (float(y) + 0.5f) / float(height);
					bool untouched = false;
					for(auto& box : how.kept)
						untouched = untouched || inside(box, fx, fy);
					if(untouched)
						continue;
				}
				p[0] = to_byte(out.r);
				p[1] = to_byte(out.g);
				p[2] = to_byte(out.b);
			}
		}
	});
}

void restyle_drawing(uint8_t* pixels, int32_t width, int32_t height, rule const& how) {
	// the paper is the brightest common value
	uint32_t histogram[256] = { 0 };
	uint32_t total = 0;
	auto const count = size_t(width) * size_t(height);
	for(size_t i = 0; i < count; ++i) {
		auto* p = pixels + i * 4;
		if(p[3] > 128) {
			++histogram[size_t(0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2])];
			++total;
		}
	}
	float paper = 220.0f;
	uint32_t seen = 0;
	for(int32_t i = 255; i > 40; --i) {
		seen += histogram[i];
		if(seen * 5 > total * 2) {
			paper = float(i);
			break;
		}
	}
	for(int32_t y = 0; y < height; ++y) {
		float shade = how.brightness * (1.06f - 0.12f * float(y) / float(height));
		for(int32_t x = 0; x < width; ++x) {
			auto* p = pixels + (size_t(y) * size_t(width) + size_t(x)) * 4;
			if(p[3] == 0)
				continue;
			float lum = 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
			// a soft shadow around the paper is not ink
			float solid = ramp(150.0f, 250.0f, float(p[3]));
			float line = (1.0f - ramp(paper * 0.35f, paper * 0.90f, lum)) * solid;
			float level = mix(10.0f, 44.0f + std::max(0.0f, lum - paper) * 0.15f, solid) * shade;
			p[0] = to_byte(mix(level * 0.92f, 172.0f, line * 0.92f));
			p[1] = to_byte(mix(level * 1.08f, 147.0f, line * 0.92f));
			p[2] = to_byte(mix(level * 0.82f, 94.0f, line * 0.92f));
		}
	}
}

void restyle_simple(uint8_t* pixels, int32_t width, int32_t height, rule const& how) {
	auto const count = size_t(width) * size_t(height);
	for(size_t i = 0; i < count; ++i) {
		auto* p = pixels + i * 4;
		float r = p[0];
		float g = p[1];
		float b = p[2];
		float lum = 0.299f * r + 0.587f * g + 0.114f * b;
		switch(how.action) {
			case treatment::invert: {
				// only the dark, colourless part: coloured symbols are readable as they are
				float chroma = float(std::max({ p[0], p[1], p[2] }) - std::min({ p[0], p[1], p[2] }));
				float dark = (1.0f - ramp(70.0f, 130.0f, lum)) * (1.0f - ramp(60.0f, 110.0f, chroma));
				float level = 235.0f - lum * 0.8f;
				r = mix(r, level, dark);
				g = mix(g, level * 0.93f, dark);
				b = mix(b, level * 0.77f, dark);
				break;
			}
			case treatment::bar: {
				float high = std::max({ r, g, b });
				float low = std::min({ r, g, b });
				float colourful = high > 0.0f ? ramp(0.06f, 0.18f, (high - low) / high) : 0.0f;
				// what the eye sees: green counts more than in the usual formula
				float seen = 0.25f * r + 0.68f * g + 0.07f * b;
				float down = seen > 78.0f ? (78.0f + (seen - 78.0f) * 0.10f) / seen : 1.0f;
				float level = 12.0f + lum * 0.14f;
				r = mix(level * 0.90f, r * down, colourful);
				g = mix(level * 1.09f, g * down, colourful);
				b = mix(level * 0.82f, b * down, colourful);
				break;
			}
			case treatment::mute: {
				r = mix(r, lum, 0.12f) * 0.84f;
				g = mix(g, lum, 0.12f) * 0.82f;
				b = mix(b, lum, 0.12f) * 0.78f;
				break;
			}
			case treatment::frame: {
				auto k = classify(r, g, b);
				float shine = std::clamp(k.lum / 135.0f, 0.22f, 1.05f);
				r = mix(r, 150.0f * shine, k.gold);
				g = mix(g, 122.0f * shine, k.gold);
				b = mix(b, 66.0f * shine, k.gold);
				break;
			}
			case treatment::desaturate: {
				r = mix(r, lum, 0.55f) * 0.62f;
				g = mix(g, lum, 0.55f) * 0.64f;
				b = mix(b, lum, 0.55f) * 0.58f;
				break;
			}
			case treatment::hide:
				p[3] = 0;
				break;
			default:
				break;
		}
		p[0] = to_byte(r * how.brightness);
		p[1] = to_byte(g * how.brightness);
		p[2] = to_byte(b * how.brightness);
	}
}

struct pixel_box {
	int32_t left = 0;
	int32_t right = 0;
	int32_t top = 0;
	int32_t bottom = 0;
};
pixel_box to_pixels(region const& box, int32_t width, int32_t height) {
	return pixel_box{
		std::clamp(int32_t(box.x * float(width) + 0.5f), 0, width),
		std::clamp(int32_t((box.x + box.w) * float(width) + 0.5f), 0, width),
		std::clamp(int32_t(box.y * float(height) + 0.5f), 0, height),
		std::clamp(int32_t((box.y + box.h) * float(height) + 0.5f), 0, height)
	};
}

void clear_regions(uint8_t* pixels, int32_t width, int32_t height, rule const& how) {
	for(auto& part : how.cleared) {
		auto box = to_pixels(part, width, height);
		for(int32_t y = box.top; y < box.bottom; ++y) {
			for(int32_t x = box.left; x < box.right; ++x)
				pixels[(size_t(y) * size_t(width) + size_t(x)) * 4 + 3] = 0;
		}
	}
}

void flatten_regions(uint8_t* pixels, int32_t width, int32_t height, rule const& how) {
	for(auto& part : how.flattened) {
		auto box = to_pixels(part, width, height);
		if(box.left < 1 || box.right >= width)
			continue;
		for(int32_t y = box.top; y < box.bottom; ++y) {
			auto* row = pixels + size_t(y) * size_t(width) * 4;
			auto* from = row + size_t(box.left - 1) * 4;
			auto* to = row + size_t(box.right) * 4;
			for(int32_t x = box.left; x < box.right; ++x) {
				float along = float(x - box.left + 1) / float(box.right - box.left + 1);
				for(size_t c = 0; c < 4; ++c)
					row[size_t(x) * 4 + c] = to_byte(mix(float(from[c]), float(to[c]), along));
			}
		}
	}
}

} // namespace

bool active() {
	return current_theme.dark;
}
bool rules_loaded() {
	return current_theme.loaded;
}

void load_rules(std::string_view text) {
	current_theme.rules.clear();
	current_theme.dark = false;
	current_theme.loaded = true;
	while(!text.empty()) {
		auto end = text.find('\n');
		parse_line(text.substr(0, end));
		if(end == std::string_view::npos)
			break;
		text.remove_prefix(end + 1);
	}
}

rule const* find_rule(std::string_view path) {
	auto full = normal_path(path);
	auto name = without_extension(full);
	// the last rule that fits wins, so that exceptions can be written below the general rules
	for(auto it = current_theme.rules.rbegin(); it != current_theme.rules.rend(); ++it) {
		if(glob_match(it->pattern, name) || glob_match(it->pattern, full))
			return &*it;
	}
	return nullptr;
}

bool applies_to(std::string_view path) {
	if(!current_theme.dark)
		return false;
	auto full = normal_path(path);
	std::string_view name{ full };
	if(name.starts_with("gfx/interface/")) {
		if(name.find('/', 14) == std::string_view::npos)
			return true;
		return find_rule(path) != nullptr; // portraits, terrain and news pictures are in folders of their own
	}
	if(name.starts_with("assets/"))
		return find_rule(path) != nullptr;
	return false;
}

treatment guess_treatment(uint8_t const* pixels, int32_t width, int32_t height) {
	// symbols are small; plates are broad, filled and made of paper, marble, stone or wood
	if(width * height < 1400 || width < 20 || height < 12)
		return treatment::keep;
	auto const count = size_t(width) * size_t(height);
	size_t const step = std::max(size_t(1), count / 40000);
	float solid = 0.0f;
	float material = 0.0f;
	float seen = 0.0f;
	float bright = 0.0f;
	for(size_t i = 0; i < count; i += step) {
		auto* p = pixels + i * 4;
		seen += 1.0f;
		if(p[3] < 200)
			continue;
		solid += 1.0f;
		auto k = classify(p[0], p[1], p[2]);
		float high = float(std::max({ p[0], p[1], p[2] }));
		float low = float(std::min({ p[0], p[1], p[2] }));
		float pale = high > 0.0f ? 1.0f - ramp(0.30f, 0.42f, (high - low) / high) : 1.0f;
		material += std::min(1.0f, k.marble + k.gold + pale) * (1.0f - k.vivid);
		bright += k.lum;
	}
	// a window with a see-through middle still has a large title plate
	bool const large_parts = width >= 120 && solid * float(step) > 3000.0f && material > solid * 0.9f;
	if((solid < seen * 0.6f && !large_parts) || material < solid * 0.8f)
		return treatment::keep;
	if(bright / solid < 28.0f) // dark already
		return treatment::frame;
	return treatment::panel;
}

bool restyle(uint8_t* pixels, int32_t width, int32_t height, rule const& how) {
	if(!pixels || width <= 0 || height <= 0)
		return false;
	auto action = how.action;
	if(action == treatment::automatic)
		action = guess_treatment(pixels, width, height);
	if(action == treatment::keep && how.cleared.empty())
		return false;

	rule actual{ std::string{ }, action, how.kept, how.cleared, how.flattened, how.brightness };
	flatten_regions(pixels, width, height, actual);
	switch(action) {
		case treatment::panel:
		case treatment::button:
		case treatment::glyph:
		case treatment::symbol:
			restyle_plates(pixels, width, height, actual);
			break;
		case treatment::engrave:
			restyle_drawing(pixels, width, height, actual);
			break;
		case treatment::keep:
			break;
		default:
			restyle_simple(pixels, width, height, actual);
			break;
	}
	clear_regions(pixels, width, height, actual);
	return true;
}

bool restyle(uint8_t* pixels, int32_t width, int32_t height, std::string_view path) {
	if(!applies_to(path))
		return false;
	if(auto* how = find_rule(path); how)
		return restyle(pixels, width, height, *how);
	return restyle(pixels, width, height, rule{ });
}

void restyle_vector_background(uint8_t* pixels, int32_t width, int32_t height) {
	if(!current_theme.dark || !pixels)
		return;
	for(int32_t y = 0; y < height; ++y) {
		float shade = 1.08f - 0.16f * float(y) / float(std::max(height, 1));
		for(int32_t x = 0; x < width; ++x) {
			auto* p = pixels + (size_t(y) * size_t(width) + size_t(x)) * 4;
			if(p[3] == 0)
				continue;
			float r = p[0];
			float g = p[1];
			float b = p[2];
			float lum = 0.299f * r + 0.587f * g + 0.114f * b;
			float high = std::max({ r, g, b });
			float low = std::min({ r, g, b });
			float saturation = high > 0.0f ? (high - low) / high : 0.0f;
			// brown ink becomes the golden rim, cream paper the plate, washes of colour a tinted plate
			// the red of a switch is darker than the paper too, but it is not ink
			float line = (1.0f - ramp(50.0f, 190.0f, lum)) * (1.0f - ramp(0.45f, 0.65f, saturation));
			float wash = ramp(0.12f, 0.35f, saturation) * (1.0f - line);
			float level = (12.0f + lum * 0.145f) * shade;
			rgb out{ level * 0.90f, level * 1.09f, level * 0.82f };
			float keep = mix(0.85f, 0.37f, ramp(60.0f, 120.0f, lum));
			out.r = mix(out.r, r * keep, wash);
			out.g = mix(out.g, g * keep, wash);
			out.b = mix(out.b, b * keep, wash);
			p[0] = to_byte(mix(out.r, 150.0f, line));
			p[1] = to_byte(mix(out.g, 122.0f, line));
			p[2] = to_byte(mix(out.b, 66.0f, line));
		}
	}
}

rgb ink() {
	return rgb{ 240.0f / 255.0f, 228.0f / 255.0f, 196.0f / 255.0f };
}
rgb plate() {
	return rgb{ 34.0f / 255.0f, 42.0f / 255.0f, 32.0f / 255.0f };
}
rgb rim() {
	return rgb{ 150.0f / 255.0f, 122.0f / 255.0f, 66.0f / 255.0f };
}

exact_text_colours::exact_text_colours() {
	++current_theme.exact_text;
}
exact_text_colours::~exact_text_colours() {
	--current_theme.exact_text;
}

rgb text_on_dark(rgb original) {
	if(!current_theme.dark || current_theme.exact_text > 0)
		return original;
	auto linear = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
	auto luminance = [&](rgb c) { return 0.2126f * linear(c.r) + 0.7152f * linear(c.g) + 0.0722f * linear(c.b); };
	float high = std::max({ original.r, original.g, original.b });
	float low = std::min({ original.r, original.g, original.b });
	if(high < 0.30f || (high - low < 0.08f && high < 0.45f))
		return ink();
	// 4.5 to 1 on the lightest plates (about 60, 70, 55)
	float const wanted = 0.30f;
	rgb c = original;
	for(int32_t i = 0; i < 24 && luminance(c) < wanted; ++i) {
		// first brighter, then paler: the hue stays recognisable
		float top = std::max({ c.r, c.g, c.b });
		if(top < 0.94f) {
			float up = std::min(1.12f, 0.95f / top);
			c = rgb{ c.r * up, c.g * up, c.b * up };
		} else {
			c = rgb{ mix(c.r, 1.0f, 0.08f), mix(c.g, 1.0f, 0.08f), mix(c.b, 1.0f, 0.08f) };
		}
	}
	return c;
}

} // namespace ui_theme
