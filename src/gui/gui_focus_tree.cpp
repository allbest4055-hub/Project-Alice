#include "gui_focus_tree.hpp"
#include "explain.hpp"
#include "focus_tree.hpp"
#include "gui_effect_tooltips.hpp"
#include "gui_feed.hpp"
#include "gui_story_text.hpp"
#include "gui_templates.hpp"
#include "gui_trigger_tooltips.hpp"
#include "commands.hpp"
#include "culture_constants.hpp"
#include "opengl_wrapper.hpp"
#include "simple_fs.hpp"
#include "sound.hpp"
#include "system_state.hpp"
#include "triggers.hpp"
#include <set>

namespace text {
dcon::text_key localize_month(sys::state const& state, uint16_t month); // in text.cpp
}

namespace ui {

namespace {

constexpr float cell_w = 82.0f;  // boxes usually stand two cells apart
constexpr float cell_h = 170.0f;
constexpr float box_w = 140.0f;
constexpr float box_h = 132.0f;
constexpr float plate_y = 94.0f; // where the name begins
constexpr float icon_size = 88.0f;
constexpr int32_t large_in_a_row = 16; // the emblems for the page beside the tree lie in several pictures of so many
constexpr float zooms[] = { 0.55f, 0.7f, 0.85f, 1.0f, 1.2f };
constexpr int32_t unknown_icon = 15;
constexpr float era_gap = 48.0f;     // above the first row of an era, for its name
constexpr float era_strip = 24.0f;
constexpr float branch_strip = 26.0f; // stays at the top of the window, whatever the zoom

GLuint picture_of(sys::state& state, std::string_view name) {
	auto it = state.ui_state.gfx_by_name.find(state.lookup_key(name));
	if(it == state.ui_state.gfx_by_name.end())
		return 0;
	auto const& def = state.ui_defs.gfx[it->second];
	return ogl::get_texture_handle(state, def.primary_texture_handle, true);
}

void write_line(sys::state& state, text::layout_base& contents, std::string const& s, text::text_color color = text::text_color::white, int32_t indent = 0) {
	auto box = text::open_layout_box(contents, indent);
	text::add_to_layout_box(state, contents, box, s, color);
	text::close_layout_box(contents, box);
}
std::string words(sys::state& state, std::string_view key) {
	return text::produce_simple_string(state, key);
}
std::string box_name(sys::state& state, focus_tree::box const& b) {
	return text::produce_simple_string(state, b.name);
}

std::string on_day(sys::state& state, std::string_view key, sys::date day, int64_t number = 0) {
	text::substitution_map sub;
	auto written = text::date_to_string(state, day);
	text::add_to_substitution_map(sub, text::variable_type::x, std::string_view(written));
	text::add_to_substitution_map(sub, text::variable_type::y, number);
	return text::resolve_string_substitution(state, key, sub);
}
bool to_be_done(focus_tree::status s) {
	return s == focus_tree::status::locked || s == focus_tree::status::waiting || s == focus_tree::status::available || s == focus_tree::status::early;
}
// 0: there is time, 1: soon, 2: now or it will be late
int32_t haste(int32_t days) {
	return days <= focus_tree::urgent ? 2 : days <= focus_tree::soon ? 1 : 0;
}
constexpr ogl::color3f haste_colors[] = { { 0.33f, 0.36f, 0.29f }, { 0.78f, 0.58f, 0.16f }, { 0.72f, 0.21f, 0.14f } };
text::text_color haste_text(int32_t h) {
	return h == 2 ? text::text_color::red : h == 1 ? text::text_color::yellow : text::text_color::white;
}

void write_text(sys::state& state, text::layout_base& contents, dcon::text_key key) { // with its colors and its lines
	auto box = text::open_layout_box(contents);
	text::add_to_layout_box(state, contents, box, key);
	text::close_layout_box(contents, box);
}

// One look at the whole tree, for the window, the panel, the warnings and the alert
struct snapshot {
	focus_tree::tree const* tree = nullptr;
	std::vector<focus_tree::status> states;
	std::vector<focus_tree::timing> times;
	int32_t running = -1;
	// deadlines of their own that are still ahead, the most urgent first, one of several rivals for all
	std::vector<int32_t> due() const {
		std::vector<int32_t> r;
		for(size_t i = 0; i < times.size(); ++i) {
			auto& b = tree->boxes[i];
			if(b.kind == focus_tree::penalty::none || times[i].days == focus_tree::no_hurry || !to_be_done(states[i]) || b.penalty_of != b.key)
				continue;
			if(std::any_of(b.excludes.begin(), b.excludes.end(), [&](int32_t e) { return states[e] == focus_tree::status::running; }))
				continue;
			r.push_back(int32_t(i));
		}
		std::sort(r.begin(), r.end(), [&](int32_t a, int32_t b) { return times[a].days < times[b].days; });
		return r;
	}
};
snapshot look(sys::state& state) {
	snapshot s;
	auto n = state.local_player_nation;
	s.tree = focus_tree::tree_of(state, n);
	if(!s.tree)
		return s;
	s.states.resize(s.tree->boxes.size());
	for(size_t i = 0; i < s.states.size(); ++i)
		s.states[i] = focus_tree::status_of(state, n, *s.tree, int32_t(i));
	s.running = focus_tree::running(state, n, *s.tree);
	int32_t busy_for = 0;
	if(s.running >= 0) {
		if(auto d = focus_tree::finish_date(state, n, s.tree->boxes[s.running]); d)
			busy_for = std::max(0, int32_t(d.value) - int32_t(state.current_date.value));
	}
	s.times = focus_tree::timings(state, n, *s.tree, s.states, busy_for);
	return s;
}
std::string names_with_rivals(sys::state& state, focus_tree::tree const& t, int32_t i) {
	auto s = box_name(state, t.boxes[i]);
	for(auto e : t.boxes[i].excludes) {
		if(t.boxes[e].penalty_of == t.boxes[i].key)
			s += " " + words(state, "alice_focus_or") + " " + box_name(state, t.boxes[e]);
	}
	return s;
}

// What the player wants to do next. It is his plan and not a rule of the game, so it is kept beside the settings and not in saved
// games: loading an older one keeps the plan, and what is done or closed by then falls out of it.
struct line_of_projects {
	std::vector<std::string> keys;
	uint32_t seed = 0;
	bool read = false;
	sys::date ordered; // on this day a start was ordered; the command needs a moment

	void load(sys::state& state) {
		if(read && seed == state.game_seed)
			return;
		read = true;
		seed = state.game_seed;
		keys.clear();
		if(auto f = simple_fs::open_file(simple_fs::get_or_create_settings_directory(), NATIVE("focus_line.txt")); f) {
			auto c = simple_fs::view_contents(*f);
			std::string word;
			std::vector<std::string> all;
			for(uint32_t i = 0; i <= c.file_size; ++i) {
				if(i < c.file_size && uint8_t(c.data[i]) > ' ')
					word += c.data[i];
				else if(!word.empty())
					all.push_back(std::move(word)), word.clear();
			}
			if(!all.empty() && all[0] == std::to_string(seed))
				keys.assign(all.begin() + 1, all.end());
		}
	}
	void save() const {
		auto s = std::to_string(seed);
		for(auto& k : keys)
			s += "\n" + k;
		simple_fs::write_file(simple_fs::get_or_create_settings_directory(), NATIVE("focus_line.txt"), s.data(), uint32_t(s.size()));
	}
	int32_t place(std::string const& key) const { // from 1, 0: not in it
		auto it = std::find(keys.begin(), keys.end(), key);
		return it == keys.end() ? 0 : int32_t(it - keys.begin()) + 1;
	}
	void toggle(std::string const& key) {
		if(auto p = place(key); p > 0)
			keys.erase(keys.begin() + (p - 1));
		else
			keys.push_back(key);
		save();
	}
	// throws out what can no longer be done and starts the first that can, if nothing runs
	void go_on(sys::state& state, snapshot const& s) {
		load(state);
		auto index = [&](std::string const& key) {
			for(size_t i = 0; i < s.tree->boxes.size(); ++i) {
				if(s.tree->boxes[i].key == key)
					return int32_t(i);
			}
			return -1;
		};
		auto n = std::erase_if(keys, [&](std::string const& key) {
			auto i = index(key);
			return i >= 0 && !to_be_done(s.states[i]);
		});
		if(n > 0)
			save();
		if(s.running >= 0 || (ordered && ordered == state.current_date))
			return;
		for(auto& key : keys) {
			if(index(key) < 0) // of another country's tree
				continue;
			auto& b = s.tree->boxes[index(key)];
			if(s.states[index(key)] == focus_tree::status::available && command::can_take_decision(state, state.local_player_nation, b.start)) {
				ordered = state.current_date;
				command::take_decision(state, state.local_player_nation, b.start);
				return;
			}
		}
	}
};
line_of_projects waiting_line;

// a few words the canvas draws by itself
struct short_text {
	text::layout lines;
	std::string written;
	uint16_t font = 0;
	float width = 0.0f;
	void write(sys::state& state, std::string const& s, std::string_view font_name) {
		auto f = text::name_into_font_id(state, font_name);
		if(s == written && f == font)
			return;
		written = s;
		font = f;
		auto contents = text::create_endless_layout(state, lines, text::layout_parameters{ 0, 0, 1000, 40, f, 0, text::alignment::left, text::text_color::white, false });
		write_line(state, contents, s);
		width = 0.0f;
		for(auto& t : lines.contents)
			width = std::max(width, float(t.x + t.width));
	}
	void draw(sys::state& state, float x, float y, ogl::color3f c) {
		for(auto& t : lines.contents)
			render_text_chunk(state, t, x + t.x, y + t.y, font, c, ogl::color_modification::none);
	}
	float height(sys::state& state) const { return state.font_collection.line_height(state, font); }
};

class focus_canvas : public element_base {
	struct label {
		text::layout lines;
		float height = 0.0f;
		uint16_t font = 0;
	};
	std::vector<label> labels;
	struct tab { // above a box: until when
		short_text words;
		ogl::color3f color;
		bool shown = false;
	};
	std::vector<tab> tabs;
	std::vector<short_text> era_names;
	std::vector<short_text> branch_names;
	std::vector<short_text> places; // in the line of projects
	int32_t labels_for_zoom = -1;
	focus_tree::tree const* labels_for = nullptr;

public:
	focus_tree::tree const* tree = nullptr;
	std::vector<focus_tree::status> states;
	std::vector<focus_tree::timing> times;
	int32_t selected = -1;
	int32_t zoom = 3;
	float left = 0.0f; // of the sheet, relative to this element
	float top = 0.0f;
	int32_t days_left = 0;
	bool dragged = false;

	void place(float& x, float& y, int32_t i) const {
		auto z = zooms[zoom];
		x = left + (float(tree->boxes[i].x) * cell_w) * z;
		y = top + (float(tree->boxes[i].y) * cell_h + float(tree->boxes[i].era + 1) * era_gap) * z;
	}
	float strip_y(int32_t era) const {
		return top + (float(tree->eras[era].first_row) * cell_h + float(era) * era_gap) * zooms[zoom];
	}
	float head() const { return tree && !tree->branches.empty() ? branch_strip : 0.0f; }
	void branch_place(int32_t i, float& x, float& w) const { // its name in the strip at the top
		w = float(base_data.size.x) / float(tree->branches.size());
		x = w * float(i);
	}
	int32_t branch_at(int32_t mx, int32_t my) const {
		if(!tree || float(my) >= head() || mx < 0 || mx >= base_data.size.x)
			return -1;
		return int32_t(float(mx) * float(tree->branches.size()) / float(base_data.size.x));
	}
	void show_branch(sys::state& state, int32_t i) { // the rows of our time
		auto z = zooms[zoom];
		auto& b = tree->branches[i];
		auto middle = (float(b.from + b.to) / 2.0f * cell_w + box_w / 2.0f) * z;
		left = float(base_data.size.x) / 2.0f - middle;
		if(auto e = focus_tree::era_now(state, *tree); e >= 0)
			top += head() + 8.0f - strip_y(e);
		keep_in_sight();
	}
	void sheet_size(float& w, float& h) const {
		int32_t mx = 0;
		int32_t my = 0;
		for(auto& b : tree->boxes) {
			mx = std::max(mx, b.x);
			my = std::max(my, b.y);
		}
		w = (float(mx) * cell_w + box_w) * zooms[zoom];
		h = (float(my) * cell_h + box_h + float(tree->eras.size()) * era_gap) * zooms[zoom];
	}
	void keep_in_sight() {
		if(!tree)
			return;
		float w, h;
		sheet_size(w, h);
		constexpr float edge = 28.0f;
		auto limit = [&](float& at, float size, float room) {
			if(size + 2.0f * edge <= room)
				at = (room - size) / 2.0f;
			else
				at = std::clamp(at, room - size - edge, edge);
		};
		limit(left, w, float(base_data.size.x));
		top -= head();
		limit(top, h, float(base_data.size.y) - head());
		if(h + 2.0f * edge <= float(base_data.size.y) - head())
			top = std::min(top, 60.0f);
		top += head();
	}
	void show(int32_t i) { // brings a box to the middle
		float x, y;
		place(x, y, i);
		left += float(base_data.size.x) / 2.0f - x - box_w * zooms[zoom] / 2.0f;
		top += float(base_data.size.y) / 2.0f - y - box_h * zooms[zoom] / 2.0f;
		keep_in_sight();
	}
	int32_t box_at(int32_t mx, int32_t my) const {
		if(!tree || float(my) < head())
			return -1;
		for(size_t i = 0; i < tree->boxes.size(); ++i) {
			float x, y;
			place(x, y, int32_t(i));
			if(states[i] != focus_tree::status::hidden && float(mx) >= x && float(mx) < x + box_w * zooms[zoom] && float(my) >= y && float(my) < y + box_h * zooms[zoom])
				return int32_t(i);
		}
		return -1;
	}

	void make_labels(sys::state& state) {
		if(labels_for == tree && labels_for_zoom == zoom && labels.size() == tree->boxes.size())
			return;
		labels_for = tree;
		labels_for_zoom = zoom;
		constexpr std::string_view fonts[] = { "Arial10", "Arial12", "Arial14", "Arial16", "Arial18" };
		labels.clear();
		labels.resize(tree->boxes.size());
		for(size_t i = 0; i < labels.size(); ++i) {
			auto& l = labels[i];
			for(int32_t smaller = 0; smaller < 2; ++smaller) { // a name of three lines is set in a smaller letter
				l.font = text::name_into_font_id(state, fonts[std::max(0, zoom - smaller)]);
				auto contents = text::create_endless_layout(state, l.lines, text::layout_parameters{ 0, 0, int16_t((box_w - 12.0f) * zooms[zoom]), 200, l.font, 0, text::alignment::center, text::text_color::white, false });
				auto box = text::open_layout_box(contents);
				text::add_to_layout_box(state, contents, box, tree->boxes[i].name);
				text::close_layout_box(contents, box);
				l.height = float(l.lines.number_of_lines) * state.font_collection.line_height(state, l.font);
				if(l.lines.number_of_lines <= 2)
					break;
			}
		}
	}

	void make_marks(sys::state& state) { // what the clock and the player's plan add to the boxes
		constexpr std::string_view small_fonts[] = { "Arial10", "Arial10", "Arial10", "Arial12", "Arial14" };
		tabs.resize(tree->boxes.size());
		places.resize(tree->boxes.size());
		for(size_t i = 0; i < tabs.size(); ++i) {
			auto& b = tree->boxes[i];
			auto st = states[i];
			auto& t = tabs[i];
			auto month = [&](std::string_view key, sys::date d) {
				auto ymd = d.to_ymd(state.start_date);
				text::substitution_map sub;
				auto written = text::produce_simple_string(state, text::localize_month(state, ymd.month)) + " " + std::to_string(ymd.year);
				text::add_to_substitution_map(sub, text::variable_type::x, std::string_view(written));
				return text::resolve_string_substitution(state, key, sub);
			};
			t.shown = true;
			if(st == focus_tree::status::missed) {
				t.words.write(state, words(state, "alice_focus_tab_missed"), small_fonts[zoom]);
				t.color = ogl::color3f{ 0.42f, 0.13f, 0.10f };
			} else if(st == focus_tree::status::done && b.forced_flag && state.world.nation_get_flag_variables(state.local_player_nation, b.forced_flag)) {
				t.words.write(state, words(state, "alice_focus_tab_forced"), small_fonts[zoom]);
				t.color = ogl::color3f{ 0.42f, 0.13f, 0.10f };
			} else if(to_be_done(st) && b.kind != focus_tree::penalty::none && times[i].days != focus_tree::no_hurry) {
				t.words.write(state, month("alice_focus_tab_by", b.closes), small_fonts[zoom]);
				t.color = haste_colors[haste(times[i].days)];
			} else if(to_be_done(st) && b.opens && b.opens > state.current_date && b.era >= 0 && b.opens > tree->eras[b.era].from) {
				t.words.write(state, month("alice_focus_tab_from", b.opens), small_fonts[zoom]);
				t.color = haste_colors[0];
			} else if(to_be_done(st) && b.era >= 0 && b.closes && b.closes != tree->eras[b.era].until) {
				t.words.write(state, month("alice_focus_tab_until", b.closes), small_fonts[zoom]);
				t.color = haste_colors[int32_t(b.closes.value) - int32_t(state.current_date.value) < focus_tree::soon ? 1 : 0];
			} else {
				t.shown = false;
			}
			auto p = waiting_line.place(b.key);
			places[i].write(state, p > 0 ? std::to_string(p) : std::string(), "Arial14");
		}
		era_names.resize(tree->eras.size());
		for(size_t i = 0; i < era_names.size(); ++i) {
			auto& e = tree->eras[i];
			era_names[i].write(state, text::produce_simple_string(state, e.name) + "   " + std::to_string(e.from.to_ymd(state.start_date).year) + "-" + std::to_string(e.until.to_ymd(state.start_date).year), zoom < 2 ? "Arial12" : "Arial14");
		}
		branch_names.resize(tree->branches.size());
		for(size_t i = 0; i < branch_names.size(); ++i)
			branch_names[i].write(state, text::produce_simple_string(state, tree->branches[i].name), base_data.size.x < 900 ? "Arial12" : "Arial14");
	}

	void render(sys::state& state, int32_t x0, int32_t y0) noexcept override {
		auto bounds = ogl::scissor_box(state, x0, y0, base_data.size.x, base_data.size.y);
		auto none = ogl::color_modification::none;
		if(auto ground = picture_of(state, "GFX_alice_focus_ground"); ground) {
			for(int32_t gx = 0; gx < base_data.size.x; gx += 256) {
				for(int32_t gy = 0; gy < base_data.size.y; gy += 256)
					ogl::render_textured_rect(state, none, float(x0 + gx), float(y0 + gy), 256.0f, 256.0f, ground, ui::rotation::upright, false, false);
			}
		}
		if(!tree)
			return;
		make_labels(state);
		make_marks(state);
		auto z = zooms[zoom];
		auto thick = std::max(2.0f, std::round(3.0f * z));
		auto bar = [&](float x, float y, float w, float h, ogl::color3f c) {
			ogl::render_alpha_colored_rect(state, float(x0) + x, float(y0) + y, w, h, c.r, c.g, c.b, 1.0f);
		};
		constexpr ogl::color3f met{ 0.81f, 0.67f, 0.36f };
		constexpr ogl::color3f open{ 0.36f, 0.40f, 0.32f };
		constexpr ogl::color3f rival{ 0.62f, 0.25f, 0.19f };
		auto era = focus_tree::era_now(state, *tree);
		for(size_t i = 0; i < tree->eras.size(); ++i) { // the part that has gone by is lighter
			auto y = strip_y(int32_t(i));
			auto h = std::max(18.0f, era_strip * z);
			auto& e = tree->eras[i];
			auto part = std::clamp(float(int32_t(state.current_date.value) - int32_t(e.from.value)) / float(int32_t(e.until.value) - int32_t(e.from.value) + 1), 0.0f, 1.0f);
			auto now = int32_t(i) == era;
			bar(0.0f, y, float(base_data.size.x), h, ogl::color3f{ 0.11f, 0.12f, 0.09f });
			bar(0.0f, y, float(base_data.size.x) * part, h, now ? ogl::color3f{ 0.34f, 0.29f, 0.15f } : ogl::color3f{ 0.17f, 0.17f, 0.13f });
			bar(0.0f, y, float(base_data.size.x), 1.0f, ogl::color3f{ 0.45f, 0.38f, 0.21f });
			bar(0.0f, y + h, float(base_data.size.x), 1.0f, ogl::color3f{ 0.45f, 0.38f, 0.21f });
			era_names[i].draw(state, float(x0) + 14.0f, float(y0) + y + (h - era_names[i].height(state)) / 2.0f, now ? ogl::color3f{ 0.97f, 0.89f, 0.66f } : ogl::color3f{ 0.62f, 0.59f, 0.47f });
		}
		// from the bottom of one box, along a street between the rows, to the top of the other
		auto connect = [&](int32_t from, int32_t to, bool one_of_several) {
			if(states[from] == focus_tree::status::hidden || states[to] == focus_tree::status::hidden)
				return;
			float ax, ay, bx, by;
			place(ax, ay, from);
			place(bx, by, to);
			ax += box_w * z / 2.0f;
			bx += box_w * z / 2.0f;
			ay += box_h * z - 3.0f;
			auto street = by - (cell_h - box_h) * z * (one_of_several ? 0.35f : 0.55f);
			auto c = states[from] == focus_tree::status::done || states[from] == focus_tree::status::settled ? met : open;
			auto dash = [&](float x, float y, float w, float h) {
				if(!one_of_several) {
					bar(x, y, w, h, c);
					return;
				}
				auto step = 9.0f * z;
				for(float at = 0.0f; at < std::max(w, h); at += step * 1.7f) {
					if(w > h)
						bar(x + at, y, std::min(step, w - at), h, c);
					else
						bar(x, y + at, w, std::min(step, h - at), c);
				}
			};
			dash(ax - thick / 2.0f, ay, thick, street - ay);
			dash(std::min(ax, bx) - thick / 2.0f, street, std::abs(bx - ax) + thick, thick);
			dash(bx - thick / 2.0f, street, thick, by - street + 4.0f);
		};
		for(int32_t pass = 0; pass < 2; ++pass) { // the ways that are open to us lie on top
			for(size_t i = 0; i < tree->boxes.size(); ++i) {
				auto& b = tree->boxes[i];
				auto is_met = [&](int32_t p) { return states[p] == focus_tree::status::done || states[p] == focus_tree::status::settled; };
				for(auto p : b.after) {
					if(is_met(p) == (pass == 1))
						connect(p, int32_t(i), false);
				}
				for(auto& g : b.any) {
					for(auto p : g) {
						if(is_met(p) == (pass == 1))
							connect(p, int32_t(i), g.size() > 1);
					}
				}
			}
		}
		for(size_t i = 0; i < tree->boxes.size(); ++i) {
			for(auto e : tree->boxes[i].excludes) {
				if(e <= int32_t(i) || states[i] == focus_tree::status::hidden || states[e] == focus_tree::status::hidden)
					continue;
				float ax, ay, bx, by;
				place(ax, ay, int32_t(i));
				place(bx, by, e);
				if(ax > bx) {
					std::swap(ax, bx);
					std::swap(ay, by);
				}
				auto from = ax + box_w * z - 2.0f;
				auto y = ay + plate_y * z / 2.0f;
				bar(from, y, bx - from + 4.0f, thick, rival);
				auto mid = (from + bx) / 2.0f;
				auto r = 7.0f * z;
				bar(mid - r, y + thick / 2.0f - r, 2.0f * r, 2.0f * r, rival);
				bar(mid - r + 2.0f, y + thick / 2.0f - r + 2.0f, 2.0f * r - 4.0f, 2.0f * r - 4.0f, ogl::color3f{ 0.13f, 0.08f, 0.07f });
				bar(mid - r * 0.6f, y + thick / 2.0f - 1.0f, r * 1.2f, 2.0f, ogl::color3f{ 0.92f, 0.5f, 0.38f });
			}
		}
		auto boxes = picture_of(state, "GFX_alice_focus_boxes");
		auto icons = picture_of(state, "GFX_alice_focus_icons");
		auto under = state.ui_state.under_mouse == this ? box_at(int32_t(state.mouse_x_position / state.user_settings.ui_scale) - x0, int32_t(state.mouse_y_position / state.user_settings.ui_scale) - y0) : -1;
		for(size_t i = 0; i < tree->boxes.size(); ++i) {
			auto st = states[i];
			if(st == focus_tree::status::hidden)
				continue;
			float x, y;
			place(x, y, int32_t(i));
			if(x > float(base_data.size.x) || y > float(base_data.size.y) || x + box_w * z < 0.0f || y + box_h * z < 0.0f)
				continue;
			bool faint = st == focus_tree::status::locked || st == focus_tree::status::closed || st >= focus_tree::status::early;
			bool over_and_done = st == focus_tree::status::closed || st > focus_tree::status::early;
			auto look_of = st == focus_tree::status::early ? focus_tree::status::locked : st > focus_tree::status::early ? focus_tree::status::closed : st; // the picture has nine
			auto light = int32_t(i) == under ? ogl::color_modification::interactable : none;
			if(int32_t(i) == selected)
				bar(x - 2.0f, y - 2.0f, box_w * z + 2.0f, box_h * z + 1.0f, ogl::color3f{ 0.93f, 0.87f, 0.69f });
			if(boxes)
				ogl::render_subsprite(state, light, int32_t(look_of), 9, float(x0) + x, float(y0) + y, box_w * z, box_h * z, boxes, ui::rotation::upright, false, false);
			auto icon = st == focus_tree::status::hinted ? unknown_icon : tree->boxes[i].icon;
			if(icons)
				ogl::render_subsprite(state, over_and_done ? ogl::color_modification::disabled : light, icon, icon_count(state), float(x0) + x + (box_w - icon_size) / 2.0f * z, float(y0) + y + 4.0f * z, icon_size * z, icon_size * z, icons, ui::rotation::upright, false, false);
			if(faint && !over_and_done) // still to come: in the shade, but with its colors
				ogl::render_alpha_colored_rect(state, float(x0) + x + 5.0f * z, float(y0) + y + 5.0f * z, (box_w - 12.0f) * z, (plate_y - 6.0f) * z, 0.08f, 0.10f, 0.07f, int32_t(i) == under ? 0.12f : 0.3f);
			if(st != focus_tree::status::hinted) {
				auto color = faint ? ogl::color3f{ 0.55f, 0.55f, 0.48f } : ogl::color3f{ 0.97f, 0.92f, 0.79f };
				auto at = plate_y * z + ((box_h - plate_y - 4.0f) * z - labels[i].height) / 2.0f;
				for(auto& t : labels[i].lines.contents)
					render_text_chunk(state, t, float(x0) + x + 5.0f * z + t.x, float(y0) + y + at + t.y, labels[i].font, color, none);
			}
			if(st == focus_tree::status::running && tree->boxes[i].days > 0) {
				auto part = std::clamp(1.0f - float(days_left) / float(tree->boxes[i].days), 0.0f, 1.0f);
				bar(x + 6.0f * z, y + (plate_y - 7.0f) * z, (box_w - 15.0f) * z, 5.0f * z, ogl::color3f{ 0.08f, 0.09f, 0.06f });
				bar(x + 6.0f * z, y + (plate_y - 7.0f) * z, (box_w - 15.0f) * z * part, 5.0f * z, ogl::color3f{ 0.91f, 0.8f, 0.42f });
			}
			if(st == focus_tree::status::hinted)
				continue;
			if(auto& t = tabs[i]; t.shown) {
				if(zoom < 2) { // too small to read: only the color
					bar(x + 6.0f * z, y - 5.0f, (box_w - 15.0f) * z, 4.0f, t.color);
				} else {
					auto h = t.words.height(state);
					auto w = t.words.width + 12.0f;
					auto tx = x + (box_w * z - w) / 2.0f;
					bar(tx, y - h + 1.0f, w, h, t.color);
					t.words.draw(state, float(x0) + tx + 6.0f, float(y0) + y - h + 1.0f, ogl::color3f{ 0.98f, 0.95f, 0.86f });
				}
			}
			if(tree->boxes[i].starts_event && !faint) { // a sheet of paper: this one has a story to tell
				auto px = x + (box_w - 24.0f) * z;
				auto py = y + 9.0f * z;
				bar(px, py, 13.0f * z, 16.0f * z, ogl::color3f{ 0.88f, 0.82f, 0.66f });
				for(int32_t l = 0; l < 3; ++l)
					bar(px + 2.5f * z, py + (4.0f + 4.0f * float(l)) * z, 8.0f * z, std::max(1.0f, 1.3f * z), ogl::color3f{ 0.35f, 0.3f, 0.2f });
			}
			if(!places[i].written.empty()) { // its number in the line
				auto w = std::max(20.0f, places[i].width + 10.0f);
				bar(x + 5.0f * z, y + 7.0f * z, w, 20.0f, ogl::color3f{ 0.91f, 0.8f, 0.42f });
				bar(x + 5.0f * z + 1.0f, y + 7.0f * z + 1.0f, w - 2.0f, 18.0f, ogl::color3f{ 0.13f, 0.14f, 0.1f });
				places[i].draw(state, float(x0) + x + 5.0f * z + (w - places[i].width) / 2.0f, float(y0) + y + 7.0f * z + (20.0f - places[i].height(state)) / 2.0f, ogl::color3f{ 0.97f, 0.89f, 0.6f });
			}
		}
		if(!tree->branches.empty()) {
			bar(0.0f, 0.0f, float(base_data.size.x), branch_strip, ogl::color3f{ 0.10f, 0.11f, 0.08f });
			auto over = state.ui_state.under_mouse == this ? branch_at(int32_t(state.mouse_x_position / state.user_settings.ui_scale) - x0, int32_t(state.mouse_y_position / state.user_settings.ui_scale) - y0) : -1;
			for(size_t i = 0; i < tree->branches.size(); ++i) {
				float x, w;
				branch_place(int32_t(i), x, w);
				auto& b = tree->branches[i];
				auto from = left + float(b.from) * cell_w * z;
				auto to = left + (float(b.to - 1) * cell_w + box_w) * z;
				bool seen = to > 0.0f && from < float(base_data.size.x);
				int32_t worst = 0;
				for(size_t k = 0; k < tree->boxes.size(); ++k) {
					if(tree->boxes[k].x >= b.from && tree->boxes[k].x <= b.to && tree->boxes[k].kind != focus_tree::penalty::none && to_be_done(states[k]))
						worst = std::max(worst, haste(times[k].days));
				}
				if(int32_t(i) == over)
					bar(x, 0.0f, w, branch_strip, ogl::color3f{ 0.22f, 0.22f, 0.16f });
				if(i > 0)
					bar(x, 5.0f, 1.0f, branch_strip - 10.0f, ogl::color3f{ 0.35f, 0.31f, 0.2f });
				auto tx = x + (w - branch_names[i].width) / 2.0f;
				if(worst > 0)
					bar(tx - 13.0f, branch_strip / 2.0f - 4.0f, 8.0f, 8.0f, haste_colors[worst]);
				branch_names[i].draw(state, float(x0) + tx, float(y0) + (branch_strip - branch_names[i].height(state)) / 2.0f, seen ? ogl::color3f{ 0.97f, 0.89f, 0.66f } : ogl::color3f{ 0.62f, 0.59f, 0.47f });
			}
			bar(0.0f, branch_strip, float(base_data.size.x), 1.0f, ogl::color3f{ 0.45f, 0.38f, 0.21f });
		}
	}

	static int32_t icon_count(sys::state& state) {
		auto it = state.ui_state.gfx_by_name.find(state.lookup_key("GFX_alice_focus_icons"));
		return it == state.ui_state.gfx_by_name.end() ? 16 : std::max(16, int32_t(state.ui_defs.gfx[it->second].number_of_frames));
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override {
		return message_result::consumed;
	}
	message_result on_lbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override;
	message_result on_rbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override {
		return message_result::consumed;
	}
	void on_drag(sys::state& state, int32_t oldx, int32_t oldy, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override {
		left += float(x - oldx);
		top += float(y - oldy);
		keep_in_sight();
	}
	message_result on_scroll(sys::state& state, int32_t x, int32_t y, float amount, sys::key_modifiers mods) noexcept override {
		auto next = std::clamp(zoom + (amount > 0.0f ? 1 : -1), 0, int32_t(std::size(zooms)) - 1);
		if(next != zoom) { // the place under the mouse stays under it
			auto k = zooms[next] / zooms[zoom];
			left = float(x) - (float(x) - left) * k;
			top = float(y) - (float(y) - top) * k;
			zoom = next;
			keep_in_sight();
		}
		return message_result::consumed;
	}
	tooltip_behavior has_tooltip(sys::state& state) noexcept override {
		return tooltip_behavior::position_sensitive_tooltip;
	}
	void tooltip_position(sys::state& state, int32_t x, int32_t y, int32_t& ident, urect& subrect) noexcept override {
		ident = box_at(x, y);
		subrect.top_left = get_absolute_location(state, *this);
		subrect.size = base_data.size;
		if(ident >= 0) {
			float bx, by;
			place(bx, by, ident);
			subrect.top_left.x += int16_t(bx);
			subrect.top_left.y += int16_t(by);
			subrect.size = xy_pair{ int16_t(box_w * zooms[zoom]), int16_t(box_h * zooms[zoom]) };
		}
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override;
};

class focus_close_button : public button_element_base {
public:
	void button_action(sys::state& state) noexcept override {
		parent->set_visible(state, false);
	}
};

void show_opening(sys::state& state);
class opening_again_button : public button_element_base { // in the tree: how things stand, at any time
public:
	void button_action(sys::state& state) noexcept override { show_opening(state); }
};

// what a box needs, costs and brings; the same words in the tooltip and on the page at the side
void describe_box(sys::state& state, text::layout_base& contents, focus_tree::tree const& t, std::vector<focus_tree::status> const& states, std::vector<focus_tree::timing> const& times, int32_t index, int32_t days_left) {
	auto n = state.local_player_nation;
	auto& b = t.boxes[index];
	auto st = states[index];
	auto heading = [&](std::string_view key) {
		write_line(state, contents, words(state, key), text::text_color::gold);
	};
	if(st == focus_tree::status::hinted) {
		if(state.key_is_localized(b.hint_text)) {
			auto box = text::open_layout_box(contents);
			text::add_to_layout_box(state, contents, box, b.hint_text);
			text::close_layout_box(contents, box);
		}
		return;
	}
	bool open = to_be_done(st);
	bool deadline = b.kind != focus_tree::penalty::none;
	if(open && b.closes && (b.era >= 0 || deadline)) {
		heading("alice_focus_time");
		if(b.opens && b.opens > state.current_date)
			write_line(state, contents, on_day(state, "alice_focus_opens", b.opens));
		auto& time = times[index];
		if(deadline && time.days != focus_tree::no_hurry)
			write_line(state, contents, on_day(state, "alice_focus_due", b.closes), haste_text(haste(time.days)));
		else if(deadline)
			write_line(state, contents, words(state, "alice_focus_due_void"));
		else
			write_line(state, contents, on_day(state, "alice_focus_closes_on", b.closes));
		if(time.days != focus_tree::no_hurry) {
			auto h = haste_text(haste(time.days));
			if(time.days < 0)
				write_line(state, contents, words(state, "alice_focus_too_late"), h);
			else
				write_line(state, contents, on_day(state, "alice_focus_begin_by", state.current_date + time.days, int64_t(time.days)), h);
			if(time.because_of != index && time.because_of >= 0) {
				text::substitution_map sub;
				auto other = box_name(state, t.boxes[time.because_of]);
				text::add_to_substitution_map(sub, text::variable_type::x, std::string_view(other));
				write_line(state, contents, text::resolve_string_substitution(state, "alice_focus_because_of", sub));
			}
		}
	}
	if(open && (!b.after.empty() || !b.any.empty() || state.world.decision_get_allow(b.start)))
		heading("alice_focus_needs");
	if(open) {
		auto one = [&](int32_t i, int32_t indent) {
			bool ok = focus_tree::is_done(state, n, t.boxes[i]);
			write_line(state, contents, box_name(state, t.boxes[i]), ok ? text::text_color::green : text::text_color::red, indent);
		};
		for(auto i : b.after)
			one(i, 0);
		for(auto& g : b.any) {
			if(g.size() > 1)
				write_line(state, contents, words(state, "alice_focus_one_of"));
			for(auto i : g)
				one(i, g.size() > 1 ? 15 : 0);
		}
	}
	if(open) {
		if(auto k = state.world.decision_get_allow(b.start); k)
			trigger_description(state, contents, k, trigger::to_generic(n), trigger::to_generic(n), -1);
		heading("alice_focus_costs");
		text::substitution_map sub;
		text::add_to_substitution_map(sub, text::variable_type::x, int64_t(b.days));
		write_line(state, contents, text::resolve_string_substitution(state, "alice_focus_days", sub));
		if(auto e = state.world.decision_get_effect(b.start); e)
			effect_description(state, contents, e, trigger::to_generic(n), trigger::to_generic(n), -1, uint32_t(state.current_date.value), uint32_t(n.index() << 4 ^ b.start.index()));
	} else if(st == focus_tree::status::running) {
		text::substitution_map sub;
		text::add_to_substitution_map(sub, text::variable_type::x, int64_t(days_left));
		write_line(state, contents, text::resolve_string_substitution(state, "alice_focus_days_left", sub), text::text_color::gold);
	}
	if(open || st == focus_tree::status::running) {
		if(b.review_times > 0) {
			text::substitution_map sub;
			text::add_to_substitution_map(sub, text::variable_type::x, int64_t(b.review_times));
			text::add_to_substitution_map(sub, text::variable_type::y, int64_t(b.review_needed));
			text::add_to_substitution_map(sub, text::variable_type::val, int64_t(b.review_every));
			write_line(state, contents, text::resolve_string_substitution(state, "alice_focus_reviews", sub));
		}
	}
	if(state.key_is_localized(b.result)) {
		heading("alice_focus_result");
		auto box = text::open_layout_box(contents);
		text::add_to_layout_box(state, contents, box, b.result);
		text::close_layout_box(contents, box);
	}
	if(b.starts_event && (open || st == focus_tree::status::running))
		write_line(state, contents, words(state, "alice_focus_event"));
	if(deadline && (st == focus_tree::status::missed || (open && times[index].days != focus_tree::no_hurry)) && state.key_is_localized(b.penalty_text)) {
		bool late = open && times[index].days < 0; // it can still be done, and costs less than leaving it
		heading(st == focus_tree::status::missed ? "alice_focus_was_missed" : "alice_focus_if_missed");
		auto box = text::open_layout_box(contents);
		text::add_to_layout_box(state, contents, box, b.penalty_text);
		text::close_layout_box(contents, box);
		if(late && b.late_text != b.penalty_text) {
			heading("alice_focus_if_late");
			auto lbox = text::open_layout_box(contents);
			text::add_to_layout_box(state, contents, lbox, b.late_text);
			text::close_layout_box(contents, lbox);
		}
		write_line(state, contents, words(state, b.kind == focus_tree::penalty::lasting ? "alice_focus_lasting" : b.kind == focus_tree::penalty::setback ? "alice_focus_setback" : "alice_focus_trouble"),
			b.kind == focus_tree::penalty::lasting ? text::text_color::red : b.kind == focus_tree::penalty::setback ? text::text_color::yellow : text::text_color::white);
	}
	if(!b.excludes.empty()) {
		heading(st == focus_tree::status::closed ? "alice_focus_closed_by" : "alice_focus_closes");
		for(auto e : b.excludes)
			write_line(state, contents, box_name(state, t.boxes[e]), text::text_color::red);
	}
}

std::string_view state_key(focus_tree::status s, std::vector<focus_tree::status> const& all) {
	if(s == focus_tree::status::waiting && std::find(all.begin(), all.end(), focus_tree::status::running) != all.end())
		return "alice_focus_state_busy";
	switch(s) {
	case focus_tree::status::hinted: return "alice_focus_state_hinted";
	case focus_tree::status::locked: return "alice_focus_state_locked";
	case focus_tree::status::waiting: return "alice_focus_state_waiting";
	case focus_tree::status::available: return "alice_focus_state_available";
	case focus_tree::status::running: return "alice_focus_state_running";
	case focus_tree::status::done: return "alice_focus_state_done";
	case focus_tree::status::settled: return "alice_focus_state_settled";
	case focus_tree::status::closed: return "alice_focus_state_closed";
	case focus_tree::status::early: return "alice_focus_state_early";
	case focus_tree::status::expired: return "alice_focus_state_expired";
	case focus_tree::status::missed: return "alice_focus_state_missed";
	default: return "";
	}
}

constexpr ogl::color3f anger_colors[] = { { 0.45f, 0.58f, 0.33f }, { 0.66f, 0.64f, 0.32f }, { 0.83f, 0.66f, 0.27f }, { 0.86f, 0.49f, 0.20f }, { 0.82f, 0.27f, 0.17f }, { 0.82f, 0.14f, 0.11f } };
text::text_color anger_text(int32_t level) {
	return level >= 4 ? text::text_color::red : level >= 2 ? text::text_color::yellow : text::text_color::green;
}
// one cell for every step to the breaking point, which is marked
void draw_meter(sys::state& state, focus_tree::meter const& m, int32_t value, float x, float y, float w, float h) {
	auto c = anger_colors[focus_tree::level_of(m, value)];
	ogl::render_alpha_colored_rect(state, x, y, w, h, 0.06f, 0.07f, 0.05f, 1.0f);
	auto step = (w - 1.0f) / float(m.breaks);
	for(int32_t i = 0; i < m.breaks; ++i) {
		auto cx = x + 1.0f + step * float(i);
		if(i < value)
			ogl::render_alpha_colored_rect(state, cx, y + 1.0f, step - 1.0f, h - 2.0f, c.r, c.g, c.b, 1.0f);
		else
			ogl::render_alpha_colored_rect(state, cx, y + 1.0f, step - 1.0f, h - 2.0f, 0.19f, 0.20f, 0.15f, 1.0f);
	}
	ogl::render_alpha_colored_rect(state, x + w - 2.0f, y - 3.0f, 2.0f, h + 6.0f, 0.82f, 0.22f, 0.15f, 1.0f);
}
void describe_meter(sys::state& state, text::layout_base& contents, focus_tree::meter const& m, int32_t value) {
	auto level = focus_tree::level_of(m, value);
	write_line(state, contents, text::produce_simple_string(state, m.name) + ": " + std::to_string(value) + " " + words(state, "alice_focus_of") + " " + std::to_string(m.breaks) + ", " + text::produce_simple_string(state, m.words[level]), anger_text(level));
	write_line(state, contents, text::produce_simple_string(state, m.about));
	write_line(state, contents, text::produce_simple_string(state, m.breaking), text::text_color::red);
}

text::text_color faction_text(focus_tree::faction const& f) {
	return text::char_to_color(f.color);
}
dcon::ideology_id ruling_ideology(sys::state& state) {
	auto p = state.world.nation_get_ruling_party(state.local_player_nation);
	return p ? state.world.political_party_get_ideology(p) : dcon::ideology_id{};
}
std::vector<int32_t> shares(sys::state& state, focus_tree::tree const& t) {
	std::vector<int32_t> r;
	for(auto& f : t.factions)
		r.push_back(int32_t(focus_tree::share_of(state, state.local_player_nation, f) + 0.01f)); // whole seats only: 39.6 are not yet 40, as the rules see it
	return r;
}
std::string signed_number(int32_t v) {
	return (v > 0 ? "+" : "") + std::to_string(v);
}
int32_t lasting_of(sys::state& state, focus_tree::faction const& f) { // what our own acts have brought it
	return f.lasting ? int32_t(std::round(state.world.nation_get_variables(state.local_player_nation, f.lasting))) : 0;
}
void describe_faction(sys::state& state, text::layout_base& contents, focus_tree::faction const& f) {
	write_line(state, contents, text::produce_simple_string(state, f.name), faction_text(f));
	text::substitution_map sub;
	text::add_to_substitution_map(sub, text::variable_type::x, text::fp_one_place{ focus_tree::share_of(state, state.local_player_nation, f) });
	write_line(state, contents, text::resolve_string_substitution(state, f.outside ? "alice_focus_of_the_people" : "alice_focus_of_the_seats", sub));
	if(!f.outside && f.ideology == ruling_ideology(state))
		write_line(state, contents, words(state, "alice_focus_they_govern"), text::text_color::gold);
	if(auto l = lasting_of(state, f); l != 0) {
		text::substitution_map sub2;
		auto written = signed_number(l); // the map only points to it
		text::add_to_substitution_map(sub2, text::variable_type::x, std::string_view(written));
		write_line(state, contents, text::resolve_string_substitution(state, "alice_focus_by_our_acts", sub2), l > 0 ? text::text_color::green : text::text_color::red);
	}
	auto box = text::open_layout_box(contents);
	text::add_to_layout_box(state, contents, box, f.about);
	text::close_layout_box(contents, box);
}
// the seats side by side, in the colors of the factions
void draw_seats(sys::state& state, focus_tree::tree const& t, std::vector<int32_t> const& share, float x, float y, float w, float h) {
	ogl::render_alpha_colored_rect(state, x, y, w, h, 0.06f, 0.07f, 0.05f, 1.0f);
	float total = 0.0f;
	for(size_t i = 0; i < share.size(); ++i)
		total += t.factions[i].outside ? 0.0f : float(share[i]);
	auto at = x + 1.0f;
	for(size_t i = 0; i < share.size() && total > 0.0f; ++i) {
		if(t.factions[i].outside || share[i] <= 0)
			continue;
		auto part = (w - 2.0f) * float(share[i]) / total;
		auto c = get_text_color(state, faction_text(t.factions[i]));
		ogl::render_alpha_colored_rect(state, at, y + 1.0f, std::max(1.0f, part - 1.0f), h - 2.0f, c.r * 0.85f, c.g * 0.85f, c.b * 0.85f, 1.0f);
		at += part;
	}
}

// The project at the end of the question, and what is still missing for it
struct road {
	struct step {
		int32_t box;
		bool done, lost;
	};
	std::vector<step> steps; // the projects it needs
	bool shown = false, over = false, begun = false;
	bool allowed = false; // what it asks for besides them
	int32_t ready() const {
		return int32_t(std::count_if(steps.begin(), steps.end(), [](step const& s) { return s.done; })) + (allowed ? 1 : 0);
	}
	int32_t all() const { return int32_t(steps.size()) + 1; }
};
road road_to_goal(sys::state& state, focus_tree::tree const& t) {
	road r;
	if(t.goal < 0)
		return r;
	auto n = state.local_player_nation;
	auto& g = t.boxes[t.goal];
	auto st = focus_tree::status_of(state, n, t, t.goal);
	if(st == focus_tree::status::hidden || st == focus_tree::status::done || st == focus_tree::status::settled || state.current_date > g.closes)
		return r;
	r.shown = true;
	r.begun = st == focus_tree::status::running;
	auto add = [&](int32_t i) {
		if(std::any_of(r.steps.begin(), r.steps.end(), [&](road::step const& s) { return s.box == i; }))
			return;
		auto of = focus_tree::status_of(state, n, t, i);
		bool lost = of == focus_tree::status::closed || of == focus_tree::status::expired || of == focus_tree::status::missed;
		r.steps.push_back(road::step{ i, focus_tree::is_done(state, n, t.boxes[i]), lost });
		r.over = r.over || lost;
	};
	for(size_t i = 0; i < t.boxes.size(); ++i) {
		if(std::find(g.reveal_flags.begin(), g.reveal_flags.end(), t.boxes[i].done_flag) != g.reveal_flags.end())
			add(int32_t(i));
	}
	for(auto i : g.after)
		add(i);
	auto k = g.start ? state.world.decision_get_allow(g.start) : dcon::trigger_key{};
	r.allowed = !k || trigger::evaluate(state, k, trigger::to_generic(n), trigger::to_generic(n), 0);
	return r;
}
void describe_road(sys::state& state, text::layout_base& contents, focus_tree::tree const& t, road const& r) {
	auto n = state.local_player_nation;
	auto& g = t.boxes[t.goal];
	write_line(state, contents, text::produce_simple_string(state, g.name), text::text_color::gold);
	if(r.begun) {
		write_line(state, contents, words(state, "alice_focus_road_begun"), text::text_color::green);
		return;
	}
	if(r.over)
		write_line(state, contents, words(state, "alice_focus_road_over"), text::text_color::red);
	for(auto& s : r.steps) {
		auto& b = t.boxes[s.box];
		auto line = box_name(state, b);
		if(s.done)
			line += ": " + words(state, "alice_focus_road_done");
		else if(s.lost)
			line += ": " + words(state, "alice_focus_road_lost");
		else
			line += ": " + on_day(state, b.kind != focus_tree::penalty::none ? "alice_focus_road_done_by" : "alice_focus_road_begin_by", b.closes);
		write_line(state, contents, line, s.done ? text::text_color::green : s.lost ? text::text_color::red : text::text_color::white, 15);
	}
	if(auto k = g.start ? state.world.decision_get_allow(g.start) : dcon::trigger_key{}; k) {
		write_line(state, contents, words(state, "alice_focus_road_on_the_day"), text::text_color::gold);
		trigger_description(state, contents, k, trigger::to_generic(n), trigger::to_generic(n), -1);
	}
	write_line(state, contents, on_day(state, "alice_focus_road_start", g.closes), text::text_color::yellow);
}

// The question of the tree, below the boxes: how angry each side is, and what we can do about it. Under it those who sit in the council
class question_bar : public element_base {
	struct place {
		float x = 0.0f, w = 0.0f;
	};
	std::vector<short_text> names, levels, buttons;
	std::vector<short_text> title;
	std::vector<int32_t> values;
	std::vector<bool> possible;
	std::vector<place> meter_at, action_at;
	std::vector<int32_t> buttons_of, favor_of; // the actions beside the meters; the one that favors each faction
	std::vector<short_text> faction_names, faction_shifts;
	std::vector<int32_t> share, lasting;
	std::vector<place> faction_at;
	int32_t governs = -1;
	road goal;
	focus_tree::tree const* tree = nullptr;
	float title_w = 0.0f;
	static constexpr int32_t council_y = 56;

public:
	static int32_t height_of(focus_tree::tree const& t) { return council_y + (t.factions.empty() ? 0 : 46); }
	void take(sys::state& state, focus_tree::tree const& t) {
		auto n = state.local_player_nation;
		tree = &t;
		names.resize(t.meters.size());
		levels.resize(t.meters.size());
		buttons.resize(t.actions.size());
		title.resize(4);
		goal = road_to_goal(state, t);
		buttons_of.clear();
		for(size_t i = 0; i < t.actions.size(); ++i) {
			if(!t.actions[i].ideology)
				buttons_of.push_back(int32_t(i));
		}
		values.clear();
		possible.clear();
		title[0].write(state, text::produce_simple_string(state, t.question_name), "Arial16");
		title_w = title[0].width;
		if(goal.shown) {
			auto line = text::produce_simple_string(state, t.boxes[t.goal].name) + (goal.begun ? std::string() : "  " + std::to_string(goal.ready()) + "/" + std::to_string(goal.all()));
			title[3].write(state, line, "Arial12");
			title_w = std::max(title_w, title[3].width);
		}
		if(!t.factions.empty()) {
			title[1].write(state, text::produce_simple_string(state, t.council_name), "Arial16");
			title_w = std::max(title_w, title[1].width);
			governs = -1;
			for(size_t i = 0; i < t.factions.size(); ++i) {
				if(!t.factions[i].outside && t.factions[i].ideology == ruling_ideology(state))
					governs = int32_t(i);
			}
			text::substitution_map sub;
			if(governs >= 0)
				text::add_to_substitution_map(sub, text::variable_type::x, t.factions[governs].name);
			title[2].write(state, governs >= 0 ? text::resolve_string_substitution(state, "alice_focus_govern", sub) : std::string(" "), "Arial12");
			title_w = std::max(title_w, title[2].width);
		}
		for(size_t i = 0; i < t.meters.size(); ++i) {
			auto& m = t.meters[i];
			values.push_back(focus_tree::value_of(state, n, m));
			names[i].write(state, text::produce_simple_string(state, m.name) + "  " + std::to_string(values[i]), "Arial14");
			levels[i].write(state, text::produce_simple_string(state, m.words[focus_tree::level_of(m, values[i])]), "Arial14");
		}
		float buttons_w = 0.0f;
		for(size_t i = 0; i < t.actions.size(); ++i) {
			if(t.actions[i].ideology) {
				possible.push_back(command::can_take_decision(state, n, t.actions[i].decision));
				continue;
			}
			possible.push_back(command::can_take_decision(state, n, t.actions[i].decision));
			buttons[i].write(state, text::produce_simple_string(state, t.actions[i].name), "Arial14");
			buttons_w = std::max(buttons_w, buttons[i].width + 20.0f);
		}
		action_at.assign(t.actions.size(), place{});
		meter_at.assign(t.meters.size(), place{});
		auto x = 14.0f + title_w + 24.0f; // the buttons stand one above the other at the right, the meters share what is between
		auto right = float(base_data.size.x) - (buttons_of.empty() ? 14.0f : buttons_w + 22.0f);
		for(auto& a : action_at)
			a = place{ right + 12.0f, buttons_w };
		auto each = (right - x) / float(std::max(size_t(1), t.meters.size()));
		for(size_t i = 0; i < meter_at.size(); ++i)
			meter_at[i] = place{ x + each * float(i), std::min(each - 24.0f, 330.0f) };
		for(size_t i = 0; i < meter_at.size(); ++i) { // too narrow for both: the number matters more than the word, and the tooltip has it
			if(names[i].width + levels[i].width + 10.0f > meter_at[i].w)
				levels[i].write(state, " ", "Arial14");
		}
		auto c = t.factions.size();
		share = shares(state, t);
		lasting.clear();
		faction_names.resize(c);
		faction_shifts.resize(c);
		faction_at.clear();
		favor_of.assign(c, -1);
		auto wide = (float(base_data.size.x) - 14.0f - x) / float(std::max(size_t(1), c));
		for(size_t i = 0; i < c; ++i) {
			auto& f = t.factions[i];
			lasting.push_back(lasting_of(state, f));
			faction_names[i].write(state, text::produce_simple_string(state, f.name) + "  " + std::to_string(share[i]) + "%", "Arial14");
			faction_shifts[i].write(state, lasting[i] ? "(" + signed_number(lasting[i]) + ")" : std::string(" "), "Arial12");
			faction_at.push_back(place{ x + wide * float(i), wide - 6.0f });
			if(19.0f + faction_names[i].width + (lasting[i] ? faction_shifts[i].width + 6.0f : 0.0f) + 5.0f > wide - 6.0f) // the color says who it is
				faction_names[i].write(state, std::to_string(share[i]) + "%", "Arial14");
			for(size_t k = 0; k < t.actions.size(); ++k) {
				if(t.actions[k].ideology == f.ideology)
					favor_of[i] = int32_t(k);
			}
		}
	}
	int32_t faction_under(int32_t x, int32_t y) const {
		for(size_t i = 0; i < faction_at.size(); ++i) {
			if(y >= council_y + 4 && y < council_y + 25 && float(x) >= faction_at[i].x && float(x) < faction_at[i].x + faction_at[i].w)
				return int32_t(i);
		}
		return -1;
	}
	int32_t action_under(int32_t x, int32_t y) const {
		for(size_t i = 0; i < buttons_of.size(); ++i) {
			auto& a = action_at[buttons_of[i]];
			if(float(x) >= a.x && float(x) < a.x + a.w && y >= 5 + 24 * int32_t(i) && y < 5 + 24 * int32_t(i) + 22)
				return buttons_of[i];
		}
		return -1; // a faction is there to be looked at: its card says what its favour costs, and has a button for it
	}
	int32_t meter_under(int32_t x, int32_t y) const {
		if(y >= council_y)
			return -1;
		for(size_t i = 0; i < meter_at.size(); ++i) {
			if(float(x) >= meter_at[i].x && float(x) < meter_at[i].x + meter_at[i].w)
				return int32_t(i);
		}
		return -1;
	}
	void render(sys::state& state, int32_t x0, int32_t y0) noexcept override {
		if(!tree)
			return;
		auto bar = [&](float x, float y, float w, float h, ogl::color3f c) {
			ogl::render_alpha_colored_rect(state, float(x0) + x, float(y0) + y, w, h, c.r, c.g, c.b, 1.0f);
		};
		auto w = float(base_data.size.x);
		auto h = float(height_of(*tree));
		bar(0.0f, 0.0f, w, h, ogl::color3f{ 0.45f, 0.38f, 0.21f });
		bar(1.0f, 1.0f, w - 2.0f, h - 2.0f, ogl::color3f{ 0.12f, 0.13f, 0.10f });
		title[0].draw(state, float(x0) + 14.0f, float(y0) + (goal.shown ? 9.0f : (float(council_y) - title[0].height(state)) / 2.0f), ogl::color3f{ 0.97f, 0.89f, 0.66f });
		if(goal.shown)
			title[3].draw(state, float(x0) + 14.0f, float(y0) + 31.0f, get_text_color(state, goal.over ? text::text_color::red : goal.begun || goal.ready() == goal.all() ? text::text_color::green : text::text_color::yellow));
		for(size_t i = 0; i < meter_at.size() && i < tree->meters.size(); ++i) {
			auto c = anger_colors[focus_tree::level_of(tree->meters[i], values[i])];
			names[i].draw(state, float(x0) + meter_at[i].x, float(y0) + 8.0f, ogl::color3f{ 0.95f, 0.91f, 0.80f });
			levels[i].draw(state, float(x0) + meter_at[i].x + meter_at[i].w - levels[i].width, float(y0) + 8.0f, ogl::color3f{ std::min(1.0f, c.r + 0.15f), std::min(1.0f, c.g + 0.15f), std::min(1.0f, c.b + 0.15f) });
			draw_meter(state, tree->meters[i], values[i], float(x0) + meter_at[i].x, float(y0) + 30.0f, meter_at[i].w, 14.0f);
		}
		auto mx = int32_t(state.mouse_x_position / state.user_settings.ui_scale) - x0;
		auto my = int32_t(state.mouse_y_position / state.user_settings.ui_scale) - y0;
		auto over = state.ui_state.under_mouse == this ? action_under(mx, my) : -1;
		if(!tree->factions.empty()) {
			bar(10.0f, float(council_y) - 1.0f, w - 20.0f, 1.0f, ogl::color3f{ 0.30f, 0.27f, 0.17f });
			title[1].draw(state, float(x0) + 14.0f, float(y0) + float(council_y) + 3.0f, ogl::color3f{ 0.97f, 0.89f, 0.66f });
			if(governs >= 0)
				title[2].draw(state, float(x0) + 14.0f, float(y0) + float(council_y) + 23.0f, get_text_color(state, faction_text(tree->factions[governs])));
			for(size_t i = 0; i < faction_at.size() && i < tree->factions.size(); ++i) {
				auto& p = faction_at[i];
				auto c = get_text_color(state, faction_text(tree->factions[i]));
				auto y = float(council_y) + 4.0f;
				bool can = favor_of[i] >= 0 && possible[favor_of[i]];
				bar(p.x, y, p.w, 21.0f, int32_t(i) == governs ? ogl::color3f{ 0.87f, 0.73f, 0.38f } : can ? ogl::color3f{ 0.50f, 0.44f, 0.26f } : ogl::color3f{ 0.28f, 0.28f, 0.22f });
				bar(p.x + 1.0f, y + 1.0f, p.w - 2.0f, 19.0f, can && favor_of[i] == over ? ogl::color3f{ 0.32f, 0.33f, 0.23f } : ogl::color3f{ 0.17f, 0.18f, 0.14f });
				bar(p.x + 5.0f, y + 6.0f, 9.0f, 9.0f, c);
				faction_names[i].draw(state, float(x0) + p.x + 19.0f, float(y0) + y + (21.0f - faction_names[i].height(state)) / 2.0f, ogl::color3f{ 0.95f, 0.91f, 0.80f });
				if(lasting[i])
					faction_shifts[i].draw(state, float(x0) + p.x + p.w - 5.0f - faction_shifts[i].width, float(y0) + y + (21.0f - faction_shifts[i].height(state)) / 2.0f, get_text_color(state, lasting[i] > 0 ? text::text_color::green : text::text_color::red));
			}
			auto& a = faction_at.front();
			draw_seats(state, *tree, share, float(x0) + a.x, float(y0) + float(council_y) + 29.0f, faction_at.back().x + faction_at.back().w - a.x, 10.0f);
		}
		for(size_t k = 0; k < buttons_of.size(); ++k) {
			auto i = size_t(buttons_of[k]);
			auto y = 5.0f + 24.0f * float(k);
			auto edge = possible[i] ? ogl::color3f{ 0.76f, 0.64f, 0.33f } : ogl::color3f{ 0.30f, 0.30f, 0.24f };
			bar(action_at[i].x, y, action_at[i].w, 22.0f, edge);
			bar(action_at[i].x + 1.0f, y + 1.0f, action_at[i].w - 2.0f, 20.0f, possible[i] ? (int32_t(i) == over ? ogl::color3f{ 0.34f, 0.34f, 0.24f } : ogl::color3f{ 0.23f, 0.25f, 0.18f }) : ogl::color3f{ 0.14f, 0.15f, 0.12f });
			buttons[i].draw(state, float(x0) + action_at[i].x + (action_at[i].w - buttons[i].width) / 2.0f, float(y0) + y + (22.0f - buttons[i].height(state)) / 2.0f, possible[i] ? ogl::color3f{ 0.97f, 0.92f, 0.79f } : ogl::color3f{ 0.50f, 0.50f, 0.44f });
		}
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override {
		return message_result::consumed;
	}
	message_result on_rbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override {
		return message_result::consumed;
	}
	message_result on_lbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override {
		if(tree && y >= council_y) {
			auto f = faction_under(x, y);
			if(f >= 0 && !tree->factions[f].outside)
				explain::open(state, *this, -1, "faction:" + std::string(state.to_string_view(state.world.ideology_get_name(tree->factions[f].ideology))), true);
			else
				explain::open(state, *this, -1, "council", true);
			return message_result::consumed;
		}
		if(auto a = action_under(x, y); tree && a >= 0 && command::can_take_decision(state, state.local_player_nation, tree->actions[a].decision)) {
			sound::play_interface_sound(state, sound::get_click_sound(state), state.user_settings.interface_volume * state.user_settings.master_volume);
			command::take_decision(state, state.local_player_nation, tree->actions[a].decision);
		}
		return message_result::consumed;
	}
	tooltip_behavior has_tooltip(sys::state& state) noexcept override {
		if(explain::any_open())
			return tooltip_behavior::no_tooltip;
		return tooltip_behavior::position_sensitive_tooltip;
	}
	void tooltip_position(sys::state& state, int32_t x, int32_t y, int32_t& ident, urect& subrect) noexcept override {
		auto a = action_under(x, y);
		auto m = meter_under(x, y);
		auto f = faction_under(x, y);
		ident = f >= 0 ? 200 + f : a >= 0 ? 100 + a : y >= council_y ? 300 : m;
		subrect.top_left = get_absolute_location(state, *this);
		subrect.size = base_data.size;
		auto p = f >= 0 ? faction_at[f] : a >= 0 ? action_at[a] : m >= 0 ? meter_at[m] : place{ 0.0f, float(base_data.size.x) };
		subrect.top_left.x += int16_t(p.x);
		subrect.size.x = int16_t(p.w);
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		if(!tree)
			return;
		auto n = state.local_player_nation;
		auto who = faction_under(x, y);
		if(who >= 0) {
			describe_faction(state, contents, tree->factions[who]);
			write_line(state, contents, words(state, "alice_explain_click"), text::text_color::light_grey);
		}
		if(auto i = action_under(x, y); i >= 0) {
			auto& a = tree->actions[i];
			write_line(state, contents, text::produce_simple_string(state, a.name), text::text_color::yellow);
			auto box = text::open_layout_box(contents);
			text::add_to_layout_box(state, contents, box, a.about);
			text::close_layout_box(contents, box);
			if(auto k = state.world.decision_get_allow(a.decision); k)
				trigger_description(state, contents, k, trigger::to_generic(n), trigger::to_generic(n), -1);
		} else if(auto m = meter_under(x, y); m >= 0) {
			describe_meter(state, contents, tree->meters[m], values[m]);
		} else if(y >= council_y) {
			if(who < 0) {
				write_line(state, contents, text::produce_simple_string(state, tree->council_about));
				if((state.world.nation_get_combined_issue_rules(n) & ::issue_rule::same_as_ruling_party) != 0)
					write_line(state, contents, words(state, "alice_focus_one_party_house"), text::text_color::yellow);
			}
		} else {
			auto box = text::open_layout_box(contents);
			text::add_to_layout_box(state, contents, box, tree->question_about);
			text::close_layout_box(contents, box);
			if(goal.shown) {
				text::add_line_break_to_layout(state, contents);
				describe_road(state, contents, *tree, goal);
			}
		}
	}
};

// which era it is and what is left of it, beside the name of the tree
class era_clock : public element_base {
	short_text line;
	float part = 0.0f;
	int32_t left_days = 0;
	bool shown = false;

public:
	void take(sys::state& state, focus_tree::tree const& t) {
		auto e = focus_tree::era_now(state, t);
		shown = e >= 0;
		if(!shown)
			return;
		auto& era = t.eras[e];
		left_days = std::max(0, int32_t(era.until.value) - int32_t(state.current_date.value) + 1);
		part = std::clamp(1.0f - float(left_days) / float(int32_t(era.until.value) - int32_t(era.from.value) + 1), 0.0f, 1.0f);
		text::substitution_map sub;
		auto name = text::produce_simple_string(state, era.name);
		text::add_to_substitution_map(sub, text::variable_type::x, std::string_view(name));
		text::add_to_substitution_map(sub, text::variable_type::y, int64_t(left_days));
		line.write(state, text::resolve_string_substitution(state, "alice_focus_era_left", sub), "Arial14");
	}
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		if(!shown)
			return;
		auto w = float(base_data.size.x);
		line.draw(state, float(x) + w - line.width, float(y), ogl::color3f{ 0.93f, 0.87f, 0.69f });
		auto h = haste(left_days);
		ogl::render_alpha_colored_rect(state, float(x), float(y) + 19.0f, w, 6.0f, 0.07f, 0.08f, 0.05f, 1.0f);
		auto c = h == 0 ? ogl::color3f{ 0.76f, 0.64f, 0.33f } : haste_colors[h];
		ogl::render_alpha_colored_rect(state, float(x) + 1.0f, float(y) + 20.0f, (w - 2.0f) * part, 4.0f, c.r, c.g, c.b, 1.0f);
	}
};

// The chosen project beside the tree. What it needs comes from requirements_of, and so from the rule that decides whether it may begin
class focus_tree_window;
class project_page : public kit::surface {
	focus_tree::tree const* tree = nullptr;
	std::vector<focus_tree::status> states;
	std::vector<focus_tree::timing> times;
	int32_t box = -1, days_left = 0, running = -1;
	std::string shown;

public:
	void tell(sys::state& state, focus_tree_window& w);

protected:
	void build(sys::state& state, kit::sheet& s) override {
		if(!tree || box < 0 || box >= int32_t(tree->boxes.size()))
			return;
		auto n = state.local_player_nation;
		auto& b = tree->boxes[box];
		auto st = states[box];
		bool hinted = st == focus_tree::status::hinted;
		s.words(hinted ? std::string("?") : text::produce_simple_string(state, b.name), kit::face::title, kit::tone::gold, true);
		s.words(words(state, state_key(st, states)), kit::face::small, kit::tone::dim, true);
		auto side = base_data.size.y > 760 ? 180.0f : base_data.size.y > 560 ? 120.0f : 72.0f;
		s.emblem(hinted ? unknown_icon : b.icon, std::min(side, s.width), st == focus_tree::status::closed || st == focus_tree::status::missed || st == focus_tree::status::expired);
		if(hinted) {
			if(state.key_is_localized(b.hint_text))
				s.words(text::produce_simple_string(state, b.hint_text));
			return;
		}
		bool open = to_be_done(st);
		auto& time = times[box];
		bool deadline = b.kind != focus_tree::penalty::none;
		if(st == focus_tree::status::running) {
			s.progress(1.0f - float(days_left) / float(std::max(1, b.days)), kit::tone::gold);
			s.row("left", words(state, "alice_project_days_left"), std::to_string(days_left), {}, {}, kit::tone::gold);
			if(auto d = focus_tree::finish_date(state, n, b); d)
				s.row("finish", words(state, "alice_project_finishes"), kit::day(state, d.value), {}, {}, kit::tone::gold);
		}
		if(open) {
			auto all = requirements_of(state, *tree, box);
			if(!all.empty()) {
				s.section(words(state, "alice_focus_needs"));
				for(auto& q : all) {
					if(q.plain)
						s.rich(q.words, kit::face::body);
					else
						s.row(q.subject, q.name, q.now, q.rule, q.verdict, q.met ? kit::tone::good : kit::tone::bad, q.subject);
				}
			}
			s.section(words(state, "alice_focus_time"));
			if(b.opens && b.opens > state.current_date)
				s.row("opens", words(state, "alice_project_opens"), kit::day(state, b.opens.value), {}, {}, kit::tone::warn);
			if(b.closes && (b.era >= 0 || deadline)) {
				auto h = time.days == focus_tree::no_hurry ? 0 : haste(time.days);
				auto tone = h == 2 ? kit::tone::bad : h == 1 ? kit::tone::warn : kit::tone::dim;
				if(time.days != focus_tree::no_hurry) { // counted back from the deadline, its own or that of one that waits for it
					s.row("begin", words(state, "alice_project_last_day"), time.days < 0 ? words(state, "alice_project_passed") : kit::day(state, uint16_t(state.current_date.value + time.days)), {}, {}, tone);
					if(time.because_of != box && time.because_of >= 0)
						s.row("because", words(state, "alice_project_for"), {}, {}, text::produce_simple_string(state, tree->boxes[time.because_of].name), tone, "box:" + tree->boxes[time.because_of].key);
				}
				if(deadline)
					s.row("due", words(state, time.days == focus_tree::no_hurry ? "alice_project_due_void" : "alice_project_due"), time.days == focus_tree::no_hurry ? std::string() : kit::day(state, b.closes.value), {}, {}, tone);
				else
					s.row("closes", words(state, "alice_project_last_day"), kit::day(state, b.closes.value), {}, {}, tone);
			}
			s.row("days", words(state, "alice_project_takes"), std::to_string(b.days) + " " + words(state, "alice_project_days"), {}, {}, kit::tone::dim);
			if(st == focus_tree::status::available)
				s.row("expected", words(state, "alice_project_if_today"), kit::day(state, uint16_t(state.current_date.value + b.days)), {}, {}, kit::tone::dim);
			if(b.review_times > 0) {
				text::substitution_map sub;
				text::add_to_substitution_map(sub, text::variable_type::x, int64_t(b.review_times));
				text::add_to_substitution_map(sub, text::variable_type::y, int64_t(b.review_needed));
				text::add_to_substitution_map(sub, text::variable_type::val, int64_t(b.review_every));
				s.words(text::resolve_string_substitution(state, "alice_focus_reviews", sub), kit::face::small);
			}
			if(auto e = state.world.decision_get_effect(b.start); e) {
				s.rich_section(words(state, "alice_focus_costs"), [&](text::endless_layout& c) { effect_description(state, c, e, trigger::to_generic(n), trigger::to_generic(n), -1, uint32_t(state.current_date.value), uint32_t(n.index() << 4 ^ b.start.index())); });
			}
		}
		if(state.key_is_localized(b.result)) {
			s.section(words(state, "alice_focus_result"));
			s.rich([&](text::endless_layout& c) { write_text(state, c, b.result); });
			if(b.starts_event && (open || st == focus_tree::status::running))
				s.words(words(state, "alice_focus_event"), kit::face::small, kit::tone::dim);
		}
		if(deadline && (st == focus_tree::status::missed || (open && time.days != focus_tree::no_hurry)) && state.key_is_localized(b.penalty_text)) {
			s.section(words(state, st == focus_tree::status::missed ? "alice_focus_was_missed" : "alice_focus_if_missed"));
			s.rich([&](text::endless_layout& c) { write_text(state, c, b.penalty_text); });
			if(open && time.days < 0 && b.late_text != b.penalty_text) {
				s.section(words(state, "alice_focus_if_late"));
				s.rich([&](text::endless_layout& c) { write_text(state, c, b.late_text); });
			}
			s.words(words(state, b.kind == focus_tree::penalty::lasting ? "alice_focus_lasting" : b.kind == focus_tree::penalty::setback ? "alice_focus_setback" : "alice_focus_trouble"), kit::face::small,
				b.kind == focus_tree::penalty::lasting ? kit::tone::bad : b.kind == focus_tree::penalty::setback ? kit::tone::warn : kit::tone::dim);
		}
		if(!b.excludes.empty()) {
			s.section(words(state, st == focus_tree::status::closed ? "alice_focus_closed_by" : "alice_focus_closes"));
			for(auto e : b.excludes)
				s.row("excludes:" + tree->boxes[e].key, text::produce_simple_string(state, tree->boxes[e].name), {}, {}, {}, kit::tone::bad, "box:" + tree->boxes[e].key);
		}
		s.section(words(state, "alice_project_about"));
		s.rich([&](text::endless_layout& c) { write_text(state, c, focus_tree::description_of(state, n, *tree, box)); });
	}
	void build_foot(sys::state& state, kit::sheet& s) override;
};

class focus_tree_window : public window_element_base {
	element_base* background = nullptr;
	element_base* close = nullptr;
	simple_text_element_base* title = nullptr;
	opening_again_button* again = nullptr;
	xy_pair arranged_for{ 0, 0 };
	float arranged_with = 0.0f;

public:
	focus_canvas* canvas = nullptr;
	era_clock* clock = nullptr;
	project_page* details = nullptr;
	question_bar* question = nullptr;

	void on_create(sys::state& state) noexcept override {
		window_element_base::on_create(state);
		auto place = canvas_place;
		auto ptr = std::make_unique<focus_canvas>();
		ptr->base_data.position = place;
		ptr->base_data.size = xy_pair{ 600, 400 };
		canvas = ptr.get();
		add_child_to_front(std::move(ptr));
		auto c = std::make_unique<era_clock>();
		c->base_data.position = xy_pair{ 400, 12 };
		c->base_data.size = xy_pair{ 330, 26 };
		clock = c.get();
		add_child_to_front(std::move(c));
		auto d = std::make_unique<project_page>();
		details = d.get();
		add_child_to_front(std::move(d));
		auto q = std::make_unique<question_bar>();
		question = q.get();
		add_child_to_front(std::move(q));
		set_visible(state, false);
	}
	xy_pair canvas_place{ 12, 44 };
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view n, dcon::gui_def_id id) noexcept override {
		auto keep = [](auto ptr, auto& where) -> std::unique_ptr<element_base> {
			where = ptr.get();
			return ptr;
		};
		if(n == "background")
			return keep(make_element_by_type<opaque_element_base>(state, id), background);
		if(n == "close")
			return keep(make_element_by_type<focus_close_button>(state, id), close);
		if(n == "title")
			return keep(make_element_by_type<simple_text_element_base>(state, id), title);
		if(n == "again")
			return keep(make_element_by_type<opening_again_button>(state, id), again);
		return nullptr;
	}

	void arrange(sys::state& state) {
		auto screen = state.ui_state.root->base_data.size;
		arranged_for = screen;
		base_data.position = xy_pair{ 16, 84 };
		base_data.size = xy_pair{ int16_t(screen.x - 32), int16_t(screen.y - 100) };
		background->base_data.size = base_data.size;
		// wider for larger words, and never more than two fifths of a narrow window
		arranged_with = kit::prefs().text;
		int32_t page_w = std::min(int32_t(348.0f * (0.35f + 0.65f * arranged_with)) + (screen.x > 2200 ? 60 : 0), base_data.size.x * 2 / 5);
		int32_t inner_h = base_data.size.y - 44 - 14;
		int32_t page_x = base_data.size.x - page_w - 12;
		canvas->base_data.position = canvas_place;
		bool asked = canvas->tree && !canvas->tree->meters.empty();
		auto bar_h = asked ? question_bar::height_of(*canvas->tree) : 0;
		auto below = asked ? bar_h + 6 : 0;
		canvas->base_data.size = xy_pair{ int16_t(page_x - 12 - 10), int16_t(inner_h - below) };
		question->set_visible(state, asked);
		question->base_data.position = xy_pair{ canvas_place.x, int16_t(canvas_place.y + inner_h - bar_h) };
		question->base_data.size = xy_pair{ int16_t(page_x - 12 - 10), int16_t(bar_h) };
		canvas->keep_in_sight();
		details->base_data.position = xy_pair{ int16_t(page_x), 44 };
		details->base_data.size = xy_pair{ int16_t(page_w), int16_t(inner_h) };
		close->base_data.position = xy_pair{ int16_t(base_data.size.x - 34), 14 };
		clock->base_data.position = xy_pair{ int16_t(base_data.size.x - 34 - 20 - 330), 12 };
	}

	void fill_page(sys::state& state) {
		auto t = canvas->tree;
		if(!t || canvas->selected < 0 || canvas->selected >= int32_t(t->boxes.size()))
			return;
		details->tell(state, *this);
	}

	void refresh(sys::state& state) {
		auto n = state.local_player_nation;
		auto s = look(state);
		auto t = s.tree;
		bool other = t != canvas->tree;
		canvas->tree = t;
		canvas->states = std::move(s.states);
		canvas->times = std::move(s.times);
		if(!t)
			return;
		if(other)
			arrange(state);
		if(!t->meters.empty())
			question->take(state, *t);
		clock->take(state, *t);
		auto r = s.running;
		if(r >= 0) {
			if(auto d = focus_tree::finish_date(state, n, t->boxes[r]); d)
				canvas->days_left = std::max(0, int32_t(d.value) - int32_t(state.current_date.value));
		}
		if(state.key_is_localized(t->name))
			title->set_text(state, text::produce_simple_string(state, t->name));
		if(again) {
			again->set_visible(state, state.key_is_localized(t->opening_text));
			again->set_button_text(state, words(state, "alice_focus_how_things_stand"));
		}
		if(other || canvas->selected < 0) {
			canvas->selected = r;
			for(size_t i = 0; i < t->boxes.size() && canvas->selected < 0; ++i) {
				if(canvas->states[i] == focus_tree::status::available)
					canvas->selected = int32_t(i);
			}
			canvas->selected = std::max(canvas->selected, 0);
			canvas->show(canvas->selected);
		}
	}

	void on_update(sys::state& state) noexcept override {
		if(!is_visible())
			return;
		if(arranged_for.x != state.ui_state.root->base_data.size.x || arranged_for.y != state.ui_state.root->base_data.size.y || arranged_with != kit::prefs().text)
			arrange(state);
		refresh(state);
		if(!canvas->tree) {
			set_visible(state, false);
			return;
		}
		fill_page(state);
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override {
		return message_result::consumed;
	}
	message_result on_scroll(sys::state& state, int32_t x, int32_t y, float amount, sys::key_modifiers mods) noexcept override {
		return message_result::consumed; // the map behind stays as it is
	}
	message_result on_lbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override {
		return message_result::consumed;
	}
};

focus_tree_window* the_window = nullptr;

message_result focus_canvas::on_lbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept {
	if(auto b = branch_at(x, y); b >= 0) {
		sound::play_interface_sound(state, sound::get_click_sound(state), state.user_settings.interface_volume * state.user_settings.master_volume);
		show_branch(state, b);
		return message_result::consumed;
	}
	if(auto i = box_at(x, y); i >= 0) {
		sound::play_interface_sound(state, sound::get_click_sound(state), state.user_settings.interface_volume * state.user_settings.master_volume);
		selected = i;
		the_window->fill_page(state);
	}
	state.ui_state.drag_target = this;
	return message_result::consumed;
}

void focus_canvas::update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept {
	if(branch_at(x, y) >= 0) {
		write_line(state, contents, words(state, "alice_focus_branch_tt"));
		return;
	}
	auto i = box_at(x, y);
	if(!tree || i < 0 || i == selected) // of that one the page beside it tells all
		return;
	if(states[i] != focus_tree::status::hinted) {
		write_line(state, contents, box_name(state, tree->boxes[i]), text::text_color::yellow);
		write_line(state, contents, words(state, state_key(states[i], states)));
		text::add_line_break_to_layout(state, contents);
	}
	describe_box(state, contents, *tree, states, times, i, days_left);
}

void project_page::tell(sys::state& state, focus_tree_window& w) {
	auto c = w.canvas;
	tree = c->tree;
	states = c->states;
	times = c->times;
	box = c->selected;
	days_left = c->days_left;
	running = focus_tree::running(state, state.local_player_nation, *tree);
	if(shown != tree->boxes[box].key) { // another one begins at its top, and the same one stays where it was read
		shown = tree->boxes[box].key;
		scroll = 0.0f;
		focus.clear(); // the key Enter must not begin another project than the one that was looked at
	}
	rebuild(state);
}
void project_page::build_foot(sys::state& state, kit::sheet& s) {
	if(!tree || box < 0 || box >= int32_t(tree->boxes.size()))
		return;
	auto n = state.local_player_nation;
	auto& b = tree->boxes[box];
	auto st = states[box];
	auto key = b.key;
	// whatever is pressed is judged again by the rules when it is pressed, and once more when the order is carried out
	auto at = [key](sys::state& q) -> focus_tree::box const* {
		auto t = focus_tree::tree_of(q, q.local_player_nation);
		if(!t)
			return nullptr;
		auto it = std::find_if(t->boxes.begin(), t->boxes.end(), [&](focus_tree::box const& o) { return o.key == key; });
		return it == t->boxes.end() ? nullptr : &*it;
	};
	if(st == focus_tree::status::running) {
		s.wide_button(kit::button{ "cancel", words(state, "alice_focus_cancel"), [](sys::state& q) {
			if(auto t = focus_tree::tree_of(q, q.local_player_nation); t)
				command::take_decision(q, q.local_player_nation, t->cancel);
		} });
	} else if(to_be_done(st)) {
		bool settle = b.settle && command::can_take_decision(state, n, b.settle);
		bool can = settle || (st == focus_tree::status::available && command::can_take_decision(state, n, b.start));
		std::string why;
		if(!can) {
			if(running >= 0)
				why = words(state, "alice_project_why_busy") + " " + box_name(state, tree->boxes[running]);
			for(auto& q : requirements_of(state, *tree, box)) {
				if(!q.met && !q.plain)
					why += (why.empty() ? "" : "\n") + q.name + ": " + q.verdict;
				else if(!q.met)
					why += (why.empty() ? std::string() : "\n") + words(state, "alice_project_why_other");
			}
			if(b.opens && b.opens > state.current_date)
				why += (why.empty() ? "" : "\n") + on_day(state, "alice_focus_opens", b.opens);
			if(why.empty())
				why = words(state, "alice_project_why_not_now");
		}
		s.wide_button(kit::button{ "start", words(state, can ? (settle ? "alice_focus_settle" : "alice_focus_start") : "alice_project_unavailable"), [at](sys::state& q) {
			auto o = at(q);
			if(!o)
				return;
			if(o->settle && command::can_take_decision(q, q.local_player_nation, o->settle))
				command::take_decision(q, q.local_player_nation, o->settle);
			else if(command::can_take_decision(q, q.local_player_nation, o->start))
				command::take_decision(q, q.local_player_nation, o->start);
		}, can, why, true });
	}
	std::vector<kit::button> more;
	if(to_be_done(st) && st != focus_tree::status::available)
		more.push_back(kit::button{ "queue", words(state, waiting_line.place(b.key) > 0 ? "alice_focus_line_out" : "alice_focus_line_in"), [key](sys::state& q) {
			waiting_line.load(q);
			waiting_line.toggle(key);
			the_window->fill_page(q);
		} });
	if(!tree->factions.empty())
		more.push_back(kit::button{ "council", words(state, "alice_project_council"), [this](sys::state& q) { explain::open(q, *this, -1, "council", true); } });
	more.push_back(kit::button{ "treasury", words(state, "alice_project_treasury"), [](sys::state& q) { show_history(q, "treasury"); } });
	s.buttons(more);
}

void list_deadlines(sys::state& state, text::layout_base& contents, snapshot const& s, size_t most, int32_t within);

// The first page of a campaign: who holds power, what cannot wait, what can go wrong. On the left the words of the tree, on the right how things
// stand today, so that it stays useful when it is opened again later.
class opening_window : public window_element_base {
	element_base* background = nullptr;
	element_base* page = nullptr;
	simple_text_element_base* title = nullptr;
	story_text* story = nullptr;
	story_text* facts = nullptr;
	button_element_base* begin = nullptr;
	xy_pair placed_for{ 0, 0 };

	class begin_button : public button_element_base {
	public:
		void button_action(sys::state& state) noexcept override {
			parent->set_visible(state, false);
			if(the_window && !the_window->is_visible())
				toggle_focus_tree(state);
		}
	};

public:
	void on_create(sys::state& state) noexcept override {
		window_element_base::on_create(state);
		set_visible(state, false);
	}
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view n, dcon::gui_def_id id) noexcept override {
		auto keep = [](auto ptr, auto& where) -> std::unique_ptr<element_base> {
			where = ptr.get();
			return ptr;
		};
		if(n == "background")
			return keep(make_element_by_type<opaque_element_base>(state, id), background);
		if(n == "page")
			return keep(make_element_by_type<image_element_base>(state, id), page);
		if(n == "title")
			return keep(make_element_by_type<simple_text_element_base>(state, id), title);
		if(n == "story")
			return keep(make_element_by_type<story_text>(state, id), story);
		if(n == "facts")
			return keep(make_element_by_type<story_text>(state, id), facts);
		if(n == "begin")
			return keep(make_element_by_type<begin_button>(state, id), begin);
		return nullptr;
	}
	void tell_facts(sys::state& state, text::endless_layout& contents, snapshot const& s) {
		auto& t = *s.tree;
		if(!t.factions.empty()) {
			write_line(state, contents, words(state, "alice_focus_opening_power"), text::text_color::gold);
			auto share = shares(state, t);
			for(size_t i = 0; i < t.factions.size(); ++i) {
				auto& f = t.factions[i];
				bool rules = !f.outside && f.ideology == ruling_ideology(state);
				write_line(state, contents, text::produce_simple_string(state, f.name) + ": " + std::to_string(share[i]) + "%" + (rules ? ", " + words(state, "alice_focus_opening_rules") : f.outside ? ", " + words(state, "alice_focus_opening_outside") : std::string()), faction_text(f));
			}
			text::add_line_break_to_layout(state, contents);
		}
		if(!s.due().empty()) {
			write_line(state, contents, words(state, "alice_focus_opening_urgent"), text::text_color::gold);
			list_deadlines(state, contents, s, 4, focus_tree::no_hurry - 1);
			text::add_line_break_to_layout(state, contents);
		}
		write_line(state, contents, words(state, "alice_focus_opening_risks"), text::text_color::gold);
		for(auto& m : t.meters) {
			auto v = focus_tree::value_of(state, state.local_player_nation, m);
			auto level = focus_tree::level_of(m, v);
			write_line(state, contents, text::produce_simple_string(state, m.name) + ": " + std::to_string(v) + "/" + std::to_string(m.breaks) + ", " + text::produce_simple_string(state, m.words[level]), anger_text(level));
			write_line(state, contents, text::produce_simple_string(state, m.breaking), text::text_color::white, 15);
		}
		text::add_line_break_to_layout(state, contents);
		write_line(state, contents, words(state, "alice_focus_opening_money"), text::text_color::gold);
		describe_balance(state, contents);
	}
	void fill(sys::state& state) {
		auto s = look(state);
		if(!s.tree) {
			set_visible(state, false);
			return;
		}
		auto screen = state.ui_state.root->base_data.size;
		placed_for = screen;
		int32_t w = std::min(1000, screen.x - 40);
		int32_t half = (w - 28 - 28 - 24) / 2;
		auto want_story = story->write(state, half - 18, [&](text::endless_layout& contents) { write_text(state, contents, s.tree->opening_text); });
		auto want_facts = facts->write(state, half - 18, [&](text::endless_layout& contents) { tell_facts(state, contents, s); });
		int32_t top = 62;
		int32_t h = std::min(std::max(want_story, want_facts) + top + 74, screen.y - 60);
		int32_t room = h - top - 74;
		base_data.size = xy_pair{ int16_t(w), int16_t(h) };
		base_data.position = xy_pair{ int16_t((screen.x - w) / 2), int16_t((screen.y - h) / 2) };
		background->base_data.size = base_data.size;
		title->base_data.position = xy_pair{ 28, 18 };
		title->set_text(state, text::produce_simple_string(state, s.tree->opening_name));
		page->base_data.position = xy_pair{ int16_t(28 + half + 24 - 14), int16_t(top - 10) };
		page->base_data.size = xy_pair{ int16_t(half + 14 + 14), int16_t(room + 20) };
		story->base_data.position = xy_pair{ 28, int16_t(top) };
		story->resize(state, half - 18, std::min(room, want_story));
		facts->base_data.position = xy_pair{ int16_t(28 + half + 24), int16_t(top) };
		facts->resize(state, half - 18, std::min(room, want_facts));
		begin->base_data.size = xy_pair{ 380, 40 };
		begin->base_data.position = xy_pair{ int16_t((w - 380) / 2), int16_t(h - 56) };
		begin->set_button_text(state, text::produce_simple_string(state, s.tree->opening_button));
	}
	void on_update(sys::state& state) noexcept override { // a page that changes while it is read helps nobody: only another size of the screen counts
		if(is_visible() && (placed_for.x != state.ui_state.root->base_data.size.x || placed_for.y != state.ui_state.root->base_data.size.y))
			fill(state);
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::consumed; }
	message_result on_scroll(sys::state& state, int32_t x, int32_t y, float amount, sys::key_modifiers mods) noexcept override { return message_result::consumed; }
	message_result on_lbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override { return message_result::consumed; }
};
opening_window* the_opening = nullptr;

void show_opening(sys::state& state) {
	auto t = focus_tree::tree_of(state, state.local_player_nation);
	if(!the_opening || !t || !state.key_is_localized(t->opening_text))
		return;
	the_opening->set_visible(state, true);
	the_opening->fill(state);
	state.ui_state.root->move_child_to_front(the_opening);
}
// by itself only on the first day of a campaign, once
void open_on_the_first_day(sys::state& state) {
	static uint32_t load = 0xffffffff;
	static dcon::nation_id nation;
	if(load == focus_tree::games_loaded.load() && nation == state.local_player_nation)
		return;
	load = focus_tree::games_loaded.load();
	nation = state.local_player_nation;
	if(state.current_date.value <= 1)
		show_opening(state);
}

// Tells the player what is finished and which deadlines come near, by comparing with the day before. Nothing is told again when a game is loaded.
struct watcher {
	uint32_t seed = 0;
	uint32_t load = 0;
	dcon::nation_id nation;
	sys::date day;
	std::vector<focus_tree::status> states;
	std::vector<int32_t> days;
	std::vector<int32_t> anger;
	std::vector<int32_t> council;
	std::vector<bool> tied;

	// the news bears the name of the project; a message keeps only a pointer to its title, so the names stay here
	void tell(sys::state& state, focus_tree::box const& b, std::function<void(sys::state&, text::layout_base&)>&& body) {
		tell(state, b.key + "_title", std::move(body));
	}
	void tell(sys::state& state, std::string const& key, std::function<void(sys::state&, text::layout_base&)>&& body) {
		static std::set<std::string> titles;
		auto title = titles.insert(key).first->c_str();
		feed::take_message(state, notification::message{ std::move(body), title, state.local_player_nation, dcon::nation_id{}, dcon::nation_id{}, sys::message_base_type::decision, dcon::province_id{} }, false);
	}
	void look_at(sys::state& state, snapshot const& s) {
		auto& t = *s.tree;
		bool same = load == focus_tree::games_loaded.load() && seed == state.game_seed && nation == state.local_player_nation && states.size() == s.states.size() && day <= state.current_date && int32_t(state.current_date.value) - int32_t(day.value) < 40;
		if(same) {
			for(size_t i = 0; i < states.size(); ++i) {
				if(states[i] == focus_tree::status::done || s.states[i] != focus_tree::status::done)
					continue;
				auto& ff = t.boxes[i].forced_flag; // others have done it
				bool forced = ff && state.world.nation_get_flag_variables(state.local_player_nation, ff);
				auto result = state.key_is_localized(t.boxes[i].result) ? t.boxes[i].result : dcon::text_key{};
				auto& lf = t.boxes[i].late_flag;
				bool was_late = lf && state.world.nation_get_flag_variables(state.local_player_nation, lf);
				auto late = was_late && state.key_is_localized(t.boxes[i].late_text) ? t.boxes[i].late_text : dcon::text_key{};
				std::vector<std::string> now;
				for(size_t k = 0; k < states.size(); ++k) {
					bool was_shut = states[k] == focus_tree::status::hidden || states[k] == focus_tree::status::hinted || states[k] == focus_tree::status::locked;
					if(was_shut && (s.states[k] == focus_tree::status::available || s.states[k] == focus_tree::status::waiting))
						now.push_back(box_name(state, t.boxes[k]));
				}
				tell(state, t.boxes[i], [result, late, now, forced](sys::state& st, text::layout_base& contents) {
					write_line(st, contents, words(st, forced ? "alice_focus_msg_forced" : "alice_focus_msg_done"), forced ? text::text_color::red : text::text_color::green);
					if(result && !forced)
						write_text(st, contents, result);
					if(late) {
						write_line(st, contents, words(st, "alice_focus_came_late"), text::text_color::red);
						write_text(st, contents, late);
					}
					if(!now.empty()) {
						write_line(st, contents, words(st, "alice_focus_now_open"), text::text_color::gold);
						for(auto& o : now)
							write_line(st, contents, o, text::text_color::green, 15);
					}
				});
			}
			for(size_t i = 0; i < t.meters.size() && i < anger.size(); ++i) {
				auto now = focus_tree::value_of(state, state.local_player_nation, t.meters[i]);
				if(now == anger[i])
					continue;
				auto before = anger[i];
				auto m = t.meters[i];
				tell(state, m.key, [m, before, now](sys::state& st, text::layout_base& contents) {
					text::substitution_map sub;
					text::add_to_substitution_map(sub, text::variable_type::x, int64_t(before));
					text::add_to_substitution_map(sub, text::variable_type::y, int64_t(now));
					write_line(st, contents, text::resolve_string_substitution(st, now > before ? "alice_focus_anger_up" : "alice_focus_anger_down", sub), now > before ? text::text_color::red : text::text_color::green);
					describe_meter(st, contents, m, now);
				});
			}
			bool told = false; // the news of a project says itself what it did to the factions
			for(size_t i = 0; i < states.size(); ++i)
				told = told || (states[i] != focus_tree::status::done && s.states[i] == focus_tree::status::done);
			std::vector<dcon::text_key> causes;
			for(size_t i = 0; i < t.ties.size() && i < tied.size(); ++i) {
				if(!tied[i] && t.ties[i].flag && state.world.nation_get_flag_variables(state.local_player_nation, t.ties[i].flag) && state.key_is_localized(t.ties[i].line))
					causes.push_back(t.ties[i].line);
			}
			auto house = shares(state, t);
			bool moved = false;
			for(size_t i = 0; i < house.size() && i < council.size(); ++i)
				moved = moved || (!t.factions[i].outside && std::abs(house[i] - council[i]) >= 1);
			if(house.size() == council.size() && (!causes.empty() || (moved && !told))) {
				auto before = council;
				auto factions = t.factions;
				bool new_year = state.current_date.to_ymd(state.start_date).year != day.to_ymd(state.start_date).year;
				tell(state, std::string(state.to_string_view(t.council_name)), [causes, before, house, factions, new_year](sys::state& st, text::layout_base& contents) {
					for(size_t i = 0; i < factions.size(); ++i) {
						if(factions[i].outside)
							continue;
						auto by = house[i] - before[i];
						write_line(st, contents, text::produce_simple_string(st, factions[i].name) + ": " + std::to_string(house[i]) + "%" + (by ? " (" + signed_number(by) + ")" : std::string()), by > 0 ? text::text_color::green : by < 0 ? text::text_color::red : text::text_color::white);
					}
					if(new_year && causes.empty())
						write_line(st, contents, words(st, "alice_focus_yearly_count"), text::text_color::light_grey);
					for(auto c : causes)
						write_text(st, contents, c);
				});
			}
			for(auto i : s.due()) {
				auto before = days[i];
				auto now = s.times[i].days;
				if(before == focus_tree::no_hurry || haste(now) <= haste(before))
					continue;
				auto name = names_with_rivals(state, t, i);
				auto by = on_day(state, "alice_focus_due", t.boxes[i].closes);
				auto begin = on_day(state, "alice_focus_begin_by", state.current_date + std::max(0, now), int64_t(std::max(0, now)));
				auto cost = state.key_is_localized(t.boxes[i].penalty_text) ? t.boxes[i].penalty_text : dcon::text_key{};
				auto h = haste(now);
				tell(state, t.boxes[i], [h, name, by, begin, cost](sys::state& st, text::layout_base& contents) {
					write_line(st, contents, words(st, h == 2 ? "alice_focus_msg_urgent" : "alice_focus_msg_soon"), haste_text(h));
					write_line(st, contents, name);
					write_line(st, contents, by);
					write_line(st, contents, begin);
					if(cost) {
						write_line(st, contents, words(st, "alice_focus_if_missed"), text::text_color::gold);
						write_text(st, contents, cost);
					}
				});
			}
		}
		seed = state.game_seed;
		load = focus_tree::games_loaded.load();
		nation = state.local_player_nation;
		day = state.current_date;
		states = s.states;
		anger.clear();
		for(auto& m : t.meters)
			anger.push_back(focus_tree::value_of(state, state.local_player_nation, m));
		council = shares(state, t);
		tied.clear();
		for(auto& i : t.ties)
			tied.push_back(i.flag && state.world.nation_get_flag_variables(state.local_player_nation, i.flag));
		days.resize(s.times.size());
		for(size_t i = 0; i < days.size(); ++i)
			days[i] = s.times[i].days;
	}
};
watcher the_watcher;

// the next deadlines, for the tooltips of the panel and the alert
void list_deadlines(sys::state& state, text::layout_base& contents, snapshot const& s, size_t most, int32_t within) {
	size_t shown = 0;
	for(auto i : s.due()) {
		auto left = s.times[i].days;
		if(shown >= most || left > within)
			break;
		++shown;
		write_line(state, contents, names_with_rivals(state, *s.tree, i), haste_text(haste(left)));
		write_line(state, contents, left < 0 ? words(state, "alice_focus_too_late") : on_day(state, "alice_focus_begin_by", state.current_date + left, int64_t(left)), text::text_color::white, 15);
	}
}

class focus_panel_button : public button_element_base {
public:
	void button_action(sys::state& state) noexcept override {
		toggle_focus_tree(state);
	}
	tooltip_behavior has_tooltip(sys::state& state) noexcept override {
		return tooltip_behavior::tooltip;
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		text::add_line(state, contents, "alice_focus_open_tt");
		auto s = look(state);
		if(!s.tree)
			return;
		if(!s.due().empty()) {
			text::add_line_break_to_layout(state, contents);
			write_line(state, contents, words(state, "alice_focus_next_deadlines"), text::text_color::gold);
			list_deadlines(state, contents, s, 4, focus_tree::no_hurry - 1);
		}
		if(!waiting_line.keys.empty()) {
			text::add_line_break_to_layout(state, contents);
			write_line(state, contents, words(state, "alice_focus_line"), text::text_color::gold);
			for(size_t i = 0; i < waiting_line.keys.size() && i < 6; ++i) {
				for(auto& b : s.tree->boxes) {
					if(b.key == waiting_line.keys[i])
						write_line(state, contents, std::to_string(i + 1) + ". " + box_name(state, b));
				}
			}
		}
	}
};

// the same meters on the main screen, below the project that runs
class question_panel : public element_base {
	std::vector<short_text> names, levels;
	std::vector<int32_t> values;
	std::vector<int32_t> share;
	std::vector<short_text> seats;
	focus_tree::tree const* tree = nullptr;

public:
	void take(sys::state& state, focus_tree::tree const* t) {
		tree = t && !t->meters.empty() ? t : nullptr;
		if(!tree)
			return;
		names.resize(t->meters.size());
		levels.resize(t->meters.size());
		values.clear();
		for(size_t i = 0; i < t->meters.size(); ++i) {
			auto& m = t->meters[i];
			values.push_back(focus_tree::value_of(state, state.local_player_nation, m));
			names[i].write(state, text::produce_simple_string(state, m.name), "Arial12");
			levels[i].write(state, std::to_string(values[i]), "Arial12");
		}
		base_data.size.y = int16_t(6 + 17 * int32_t(t->meters.size()) + (t->factions.empty() ? 0 : 19));
		share = shares(state, *t);
		seats.resize(t->factions.size());
		for(size_t i = 0; i < seats.size(); ++i)
			seats[i].write(state, std::to_string(share[i]), "Arial12");
	}
	bool shown() const { return tree != nullptr; }
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		if(!tree)
			return;
		ogl::render_alpha_colored_rect(state, float(x), float(y), float(base_data.size.x), float(base_data.size.y), 0.45f, 0.38f, 0.21f, 1.0f);
		ogl::render_alpha_colored_rect(state, float(x) + 1.0f, float(y) + 1.0f, float(base_data.size.x) - 2.0f, float(base_data.size.y) - 2.0f, 0.12f, 0.13f, 0.10f, 1.0f);
		for(size_t i = 0; i < tree->meters.size(); ++i) {
			auto at = float(y) + 3.0f + 17.0f * float(i);
			names[i].draw(state, float(x) + 7.0f, at, ogl::color3f{ 0.93f, 0.89f, 0.78f });
			levels[i].draw(state, float(x + base_data.size.x) - 8.0f - levels[i].width, at, ogl::color3f{ 0.93f, 0.89f, 0.78f });
			draw_meter(state, tree->meters[i], values[i], float(x) + 64.0f, at + 4.0f, float(base_data.size.x) - 64.0f - 28.0f, 9.0f);
		}
		if(tree->factions.empty())
			return;
		auto at = float(y) + 4.0f + 17.0f * float(tree->meters.size()); // the council: a bar with the percentages in it
		auto from = float(x) + 7.0f, w = float(base_data.size.x) - 14.0f;
		draw_seats(state, *tree, share, from, at, w, 15.0f);
		float total = 0.0f;
		for(size_t i = 0; i < share.size(); ++i)
			total += tree->factions[i].outside ? 0.0f : float(share[i]);
		for(size_t i = 0; i < share.size() && total > 0.0f; ++i) {
			if(tree->factions[i].outside)
				continue;
			auto part = w * float(share[i]) / total;
			if(part > seats[i].width + 4.0f)
				seats[i].draw(state, from + (part - seats[i].width) / 2.0f, at + (15.0f - seats[i].height(state)) / 2.0f, ogl::color3f{ 0.06f, 0.06f, 0.05f });
			from += part;
		}
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override {
		return tree ? message_result::consumed : message_result::unseen;
	}
	message_result on_lbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override {
		toggle_focus_tree(state);
		return message_result::consumed;
	}
	tooltip_behavior has_tooltip(sys::state& state) noexcept override {
		return tree ? tooltip_behavior::tooltip : tooltip_behavior::no_tooltip;
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		if(!tree)
			return;
		write_line(state, contents, text::produce_simple_string(state, tree->question_name), text::text_color::gold);
		for(size_t i = 0; i < tree->meters.size(); ++i) {
			describe_meter(state, contents, tree->meters[i], values[i]);
			text::add_line_break_to_layout(state, contents);
		}
		if(tree->factions.empty())
			return;
		write_line(state, contents, text::produce_simple_string(state, tree->council_name), text::text_color::gold);
		for(size_t i = 0; i < tree->factions.size(); ++i) {
			auto& f = tree->factions[i];
			auto l = lasting_of(state, f);
			write_line(state, contents, text::produce_simple_string(state, f.name) + ": " + std::to_string(share[i]) + "%" + (l ? " (" + signed_number(l) + ")" : std::string()), faction_text(f));
		}
	}
};

class focus_panel : public window_element_base {
	focus_panel_button* open = nullptr;
	image_element_base* icon = nullptr;
	simple_text_element_base* name = nullptr;
	simple_text_element_base* days = nullptr;
	float part = -1.0f;
	bool shown = false;
	question_panel* question = nullptr;

public:
	void on_create(sys::state& state) noexcept override {
		window_element_base::on_create(state);
		auto q = std::make_unique<question_panel>();
		q->base_data.position = xy_pair{ 0, int16_t(base_data.size.y + 1) };
		q->base_data.size = xy_pair{ base_data.size.x, 40 };
		question = q.get();
		add_child_to_front(std::move(q));
	}
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view n, dcon::gui_def_id id) noexcept override {
		auto keep = [](auto ptr, auto& where) -> std::unique_ptr<element_base> {
			where = ptr.get();
			return ptr;
		};
		if(n == "open")
			return keep(make_element_by_type<focus_panel_button>(state, id), open);
		if(n == "icon") {
			auto ptr = make_element_by_type<image_element_base>(state, id);
			ptr->base_data.size = xy_pair{ 32, 32 };
			return keep(std::move(ptr), icon);
		}
		if(n == "name")
			return keep(make_element_by_type<simple_text_element_base>(state, id), name);
		if(n == "days")
			return keep(make_element_by_type<simple_text_element_base>(state, id), days);
		return nullptr;
	}
	void impl_on_update(sys::state& state) noexcept override {
		auto n = state.local_player_nation;
		auto s = look(state);
		auto t = s.tree;
		auto r = s.running;
		if(t) {
			waiting_line.go_on(state, s);
			open_on_the_first_day(state);
			the_watcher.look_at(state, s);
		}
		bool choose = t && r < 0 && std::find(s.states.begin(), s.states.end(), focus_tree::status::available) != s.states.end();
		shown = r >= 0 || choose || (t != nullptr);
		open->set_visible(state, shown);
		icon->set_visible(state, shown);
		name->set_visible(state, shown);
		days->set_visible(state, shown);
		part = -1.0f;
		question->take(state, t);
		question->set_visible(state, question->shown());
		base_data.size.y = int16_t(42 + (question->shown() ? 1 + question->base_data.size.y : 0));
		if(!shown)
			return;
		open->frame = choose ? 1 : 0;
		if(r >= 0) {
			auto& b = t->boxes[r];
			icon->frame = b.icon;
			name->set_text(state, box_name(state, b));
			if(auto d = focus_tree::finish_date(state, n, b); d) {
				auto left = std::max(0, int32_t(d.value) - int32_t(state.current_date.value));
				part = std::clamp(1.0f - float(left) / float(std::max(1, b.days)), 0.0f, 1.0f);
				text::substitution_map sub;
				text::add_to_substitution_map(sub, text::variable_type::x, int64_t(left));
				days->set_text(state, text::resolve_string_substitution(state, "alice_focus_days_left", sub));
			}
		} else {
			icon->frame = unknown_icon;
			name->set_text(state, words(state, choose ? "alice_focus_choose" : "alice_focus_none"));
			days->set_text(state, words(state, "alice_focus_open_short"));
		}
	}
	void impl_render(sys::state& state, int32_t x, int32_t y) noexcept override {
		window_element_base::impl_render(state, x, y);
		if(shown && part >= 0.0f) {
			ogl::render_alpha_colored_rect(state, float(x) + 118.0f, float(y) + 27.0f, 98.0f, 7.0f, 0.07f, 0.08f, 0.05f, 1.0f);
			ogl::render_alpha_colored_rect(state, float(x) + 119.0f, float(y) + 28.0f, 96.0f * part, 5.0f, 0.91f, 0.8f, 0.42f, 1.0f);
		}
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override {
		return message_result::unseen;
	}
};

} // namespace

std::unique_ptr<element_base> make_focus_tree_window(sys::state& state) {
	auto ptr = make_element_by_type<focus_tree_window>(state, "alice_focus_tree");
	the_window = ptr.get();
	return ptr;
}
std::unique_ptr<element_base> make_focus_opening(sys::state& state) {
	auto ptr = make_element_by_type<opening_window>(state, "alice_focus_opening");
	the_opening = ptr.get();
	return ptr;
}
std::unique_ptr<element_base> make_focus_panel(sys::state& state) {
	return make_element_by_type<focus_panel>(state, "alice_focus_panel");
}

bool focus_deadlines_near(sys::state& state) {
	auto s = look(state);
	if(!s.tree)
		return false;
	for(auto& m : s.tree->meters) { // two steps from the breaking point
		if(focus_tree::value_of(state, state.local_player_nation, m) >= m.breaks - 2)
			return true;
	}
	auto due = s.due();
	return !due.empty() && s.times[due.front()].days <= 180;
}
void describe_focus_deadlines(sys::state& state, text::layout_base& contents) {
	auto s = look(state);
	if(!s.tree)
		return;
	for(auto& m : s.tree->meters) {
		if(auto v = focus_tree::value_of(state, state.local_player_nation, m); v >= m.breaks - 2)
			describe_meter(state, contents, m, v);
	}
	list_deadlines(state, contents, s, 6, focus_tree::soon);
}

void toggle_focus_tree(sys::state& state) {
	if(!the_window)
		return;
	if(the_window->is_visible()) {
		the_window->set_visible(state, false);
		return;
	}
	if(!focus_tree::tree_of(state, state.local_player_nation))
		return;
	if(state.ui_state.topbar_subwindow && state.ui_state.topbar_subwindow != the_window && state.ui_state.topbar_subwindow->is_visible())
		state.ui_state.topbar_subwindow->set_visible(state, false);
	state.ui_state.topbar_subwindow = the_window;
	the_window->set_visible(state, true);
	state.ui_state.root->move_child_to_front(the_window);
	the_window->impl_on_update(state);
}

void show_project(sys::state& state, std::string const& key) {
	auto t = focus_tree::tree_of(state, state.local_player_nation);
	if(!the_window || !t)
		return;
	if(!the_window->is_visible())
		toggle_focus_tree(state);
	auto it = std::find_if(t->boxes.begin(), t->boxes.end(), [&](focus_tree::box const& b) { return b.key == key; });
	if(it == t->boxes.end() || !the_window->is_visible())
		return;
	auto i = int32_t(it - t->boxes.begin());
	if(the_window->canvas->selected != i) { // the same one: nothing moves
		the_window->canvas->selected = i;
		the_window->canvas->show(i);
	}
	the_window->fill_page(state);
}
kit::surface* project_surface() {
	return the_window && the_window->is_visible() ? the_window->details : nullptr;
}

} // namespace ui
