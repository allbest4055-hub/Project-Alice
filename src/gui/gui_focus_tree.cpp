#include "gui_focus_tree.hpp"
#include "focus_tree.hpp"
#include "gui_effect_tooltips.hpp"
#include "gui_story_text.hpp"
#include "gui_templates.hpp"
#include "gui_trigger_tooltips.hpp"
#include "commands.hpp"
#include "opengl_wrapper.hpp"
#include "sound.hpp"
#include "system_state.hpp"
#include "triggers.hpp"

namespace ui {

namespace {

constexpr float cell_w = 82.0f;  // boxes usually stand two cells apart
constexpr float cell_h = 146.0f;
constexpr float box_w = 140.0f;
constexpr float box_h = 108.0f;
constexpr float plate_y = 70.0f; // where the name begins
constexpr float zooms[] = { 0.55f, 0.7f, 0.85f, 1.0f, 1.2f };
constexpr int32_t unknown_icon = 15;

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

class focus_canvas : public element_base {
	struct label {
		text::layout lines;
		float height = 0.0f;
		uint16_t font = 0;
	};
	std::vector<label> labels;
	int32_t labels_for_zoom = -1;
	focus_tree::tree const* labels_for = nullptr;

public:
	focus_tree::tree const* tree = nullptr;
	std::vector<focus_tree::status> states;
	int32_t selected = -1;
	int32_t zoom = 3;
	float left = 0.0f; // of the sheet, relative to this element
	float top = 0.0f;
	int32_t days_left = 0;
	bool dragged = false;

	void place(float& x, float& y, int32_t i) const {
		auto z = zooms[zoom];
		x = left + (float(tree->boxes[i].x) * cell_w) * z;
		y = top + (float(tree->boxes[i].y) * cell_h) * z;
	}
	void sheet_size(float& w, float& h) const {
		int32_t mx = 0;
		int32_t my = 0;
		for(auto& b : tree->boxes) {
			mx = std::max(mx, b.x);
			my = std::max(my, b.y);
		}
		w = (float(mx) * cell_w + box_w) * zooms[zoom];
		h = (float(my) * cell_h + box_h) * zooms[zoom];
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
		limit(top, h, float(base_data.size.y));
		if(h + 2.0f * edge <= float(base_data.size.y))
			top = std::min(top, 60.0f);
	}
	void show(int32_t i) { // brings a box to the middle
		float x, y;
		place(x, y, i);
		left += float(base_data.size.x) / 2.0f - x - box_w * zooms[zoom] / 2.0f;
		top += float(base_data.size.y) / 2.0f - y - box_h * zooms[zoom] / 2.0f;
		keep_in_sight();
	}
	int32_t box_at(int32_t mx, int32_t my) const {
		if(!tree)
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
		auto z = zooms[zoom];
		auto thick = std::max(2.0f, std::round(3.0f * z));
		auto bar = [&](float x, float y, float w, float h, ogl::color3f c) {
			ogl::render_alpha_colored_rect(state, float(x0) + x, float(y0) + y, w, h, c.r, c.g, c.b, 1.0f);
		};
		constexpr ogl::color3f met{ 0.81f, 0.67f, 0.36f };
		constexpr ogl::color3f open{ 0.36f, 0.40f, 0.32f };
		constexpr ogl::color3f rival{ 0.62f, 0.25f, 0.19f };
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
			bool faint = st == focus_tree::status::locked || st == focus_tree::status::closed;
			auto light = int32_t(i) == under ? ogl::color_modification::interactable : none;
			if(int32_t(i) == selected)
				bar(x - 2.0f, y - 2.0f, box_w * z + 2.0f, box_h * z + 1.0f, ogl::color3f{ 0.93f, 0.87f, 0.69f });
			if(boxes)
				ogl::render_subsprite(state, light, int32_t(st), 9, float(x0) + x, float(y0) + y, box_w * z, box_h * z, boxes, ui::rotation::upright, false, false);
			auto icon = st == focus_tree::status::hinted ? unknown_icon : tree->boxes[i].icon;
			if(icons)
				ogl::render_subsprite(state, faint ? ogl::color_modification::disabled : light, icon, 16, float(x0) + x + (box_w / 2.0f - 32.0f) * z, float(y0) + y + 5.0f * z, 64.0f * z, 64.0f * z, icons, ui::rotation::upright, false, false);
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
		}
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

class focus_start_button : public button_element_base {
public:
	void button_action(sys::state& state) noexcept override;
	void on_update(sys::state& state) noexcept override { }
};
class focus_close_button : public button_element_base {
public:
	void button_action(sys::state& state) noexcept override {
		parent->set_visible(state, false);
	}
};

// what a box needs, costs and brings; the same words in the tooltip and on the page at the side
void describe_box(sys::state& state, text::layout_base& contents, focus_tree::tree const& t, std::vector<focus_tree::status> const& states, int32_t index, int32_t days_left) {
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
	bool open = st == focus_tree::status::available || st == focus_tree::status::waiting || st == focus_tree::status::locked;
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
	default: return "";
	}
}

class focus_tree_window : public window_element_base {
	element_base* background = nullptr;
	element_base* page = nullptr;
	element_base* rule = nullptr;
	element_base* close = nullptr;
	simple_text_element_base* title = nullptr;
	simple_text_element_base* state_line = nullptr;
	multiline_text_element_base* name = nullptr;
	story_text* description = nullptr;
	story_text* facts = nullptr;
	focus_start_button* start = nullptr;
	xy_pair arranged_for{ 0, 0 };
	int32_t page_shows = -2;
	focus_tree::status page_state = focus_tree::status::hidden;

public:
	focus_canvas* canvas = nullptr;

	void on_create(sys::state& state) noexcept override {
		window_element_base::on_create(state);
		auto place = canvas_place;
		auto ptr = std::make_unique<focus_canvas>();
		ptr->base_data.position = place;
		ptr->base_data.size = xy_pair{ 600, 400 };
		canvas = ptr.get();
		add_child_to_front(std::move(ptr));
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
		if(n == "page")
			return keep(make_element_by_type<image_element_base>(state, id), page);
		if(n == "rule")
			return keep(make_element_by_type<image_element_base>(state, id), rule);
		if(n == "close")
			return keep(make_element_by_type<focus_close_button>(state, id), close);
		if(n == "title")
			return keep(make_element_by_type<simple_text_element_base>(state, id), title);
		if(n == "state")
			return keep(make_element_by_type<simple_text_element_base>(state, id), state_line);
		if(n == "name")
			return keep(make_element_by_type<multiline_text_element_base>(state, id), name);
		if(n == "description")
			return keep(make_element_by_type<story_text>(state, id), description);
		if(n == "facts")
			return keep(make_element_by_type<story_text>(state, id), facts);
		if(n == "start")
			return keep(make_element_by_type<focus_start_button>(state, id), start);
		return nullptr;
	}

	void arrange(sys::state& state) {
		auto screen = state.ui_state.root->base_data.size;
		arranged_for = screen;
		base_data.position = xy_pair{ 16, 84 };
		base_data.size = xy_pair{ int16_t(screen.x - 32), int16_t(screen.y - 100) };
		background->base_data.size = base_data.size;
		constexpr int32_t page_w = 348;
		int32_t inner_h = base_data.size.y - 44 - 14;
		int32_t page_x = base_data.size.x - page_w - 12;
		canvas->base_data.position = canvas_place;
		canvas->base_data.size = xy_pair{ int16_t(page_x - 12 - 10), int16_t(inner_h) };
		canvas->keep_in_sight();
		page->base_data.position = xy_pair{ int16_t(page_x), 44 };
		page->base_data.size = xy_pair{ int16_t(page_w), int16_t(inner_h) };
		close->base_data.position = xy_pair{ int16_t(base_data.size.x - 34), 14 };
		rule->base_data.size = xy_pair{ int16_t(page_w - 40), 7 };
		page_shows = -2;
	}

	void fill_page(sys::state& state) {
		auto t = canvas->tree;
		auto i = canvas->selected;
		if(!t || i < 0 || i >= int32_t(t->boxes.size()))
			return;
		auto& b = t->boxes[i];
		auto st = canvas->states[i];
		bool fresh = page_shows != i || page_state != st;
		page_shows = i;
		page_state = st;
		constexpr int32_t page_w = 348;
		int32_t x = page->base_data.position.x;
		int32_t y = page->base_data.position.y + 12;
		int32_t bottom = page->base_data.position.y + page->base_data.size.y;
		bool hinted = st == focus_tree::status::hinted;
		{
			name->black_text = false;
			auto contents = text::create_endless_layout(state, name->internal_layout, text::layout_parameters{ 0, 0, int16_t(page_w - 28), 200, name->base_data.data.text.font_handle, 0, text::alignment::center, text::text_color::white, false });
			if(hinted) {
				write_line(state, contents, "?");
			} else {
				auto box = text::open_layout_box(contents);
				text::add_to_layout_box(state, contents, box, b.name);
				text::close_layout_box(contents, box);
			}
			auto h = int32_t(std::ceil(float(name->internal_layout.number_of_lines) * name->line_height));
			name->base_data.position = xy_pair{ int16_t(x + 14), int16_t(y) };
			name->base_data.size = xy_pair{ int16_t(page_w - 28), int16_t(h) };
			name->visible_lines = name->internal_layout.number_of_lines;
			y += h + 2;
		}
		state_line->base_data.position = xy_pair{ int16_t(x + 12), int16_t(y) };
		state_line->set_text(state, words(state, state_key(st, canvas->states)));
		y += 22;
		rule->base_data.position = xy_pair{ int16_t(x + 20), int16_t(y) };
		y += 14;

		bool can_start = false;
		bool can_cancel = false;
		start->base_data.size = xy_pair{ int16_t(page_w - 24), 36 };
		start->base_data.position = xy_pair{ int16_t(x + 12), int16_t(bottom - 48) };
		if(st == focus_tree::status::running) {
			start->set_button_text(state, words(state, "alice_focus_cancel"));
			can_cancel = true;
		} else if(st == focus_tree::status::available) {
			bool settle = b.settle && command::can_take_decision(state, state.local_player_nation, b.settle);
			start->set_button_text(state, words(state, settle ? "alice_focus_settle" : "alice_focus_start"));
			can_start = true;
		} else {
			start->set_button_text(state, words(state, "alice_focus_start"));
		}
		start->disabled = !can_start && !can_cancel;
		bool with_button = st == focus_tree::status::running || st == focus_tree::status::available || st == focus_tree::status::waiting || st == focus_tree::status::locked;
		start->set_visible(state, with_button);

		constexpr int32_t text_w = page_w - 28 - 18;
		int32_t room = bottom - (with_button ? 58 : 14) - y;
		auto want_facts = facts->write(state, text_w, [&](text::endless_layout& contents) { describe_box(state, contents, *t, canvas->states, i, canvas->days_left); });
		int32_t want_story = 0;
		description->set_visible(state, !hinted);
		if(!hinted) {
			want_story = description->write(state, text_w, [&](text::endless_layout& contents) {
				auto box = text::open_layout_box(contents);
				text::add_to_layout_box(state, contents, box, b.description);
				text::close_layout_box(contents, box);
			});
		}
		// the story may take what the facts leave, but both always get something
		auto facts_h = std::min(want_facts, std::max(room / 2, room - want_story - 14));
		auto story_h = std::min(want_story, room - facts_h - 14);
		auto keep_scroll = [&](story_text* e, int32_t h) {
			if(fresh || e->base_data.size.y != h)
				e->resize(state, text_w, std::max(h, 20));
			else
				e->calibrate_scrollbar(state);
		};
		description->base_data.position = xy_pair{ int16_t(x + 14), int16_t(y) };
		keep_scroll(description, story_h);
		facts->base_data.position = xy_pair{ int16_t(x + 14), int16_t(hinted ? y : y + story_h + 14) };
		keep_scroll(facts, facts_h);
	}

	void refresh(sys::state& state) {
		auto n = state.local_player_nation;
		auto t = focus_tree::tree_of(state, n);
		bool other = t != canvas->tree;
		canvas->tree = t;
		if(!t) {
			canvas->states.clear();
			return;
		}
		canvas->states.resize(t->boxes.size());
		for(size_t i = 0; i < t->boxes.size(); ++i)
			canvas->states[i] = focus_tree::status_of(state, n, *t, int32_t(i));
		auto r = focus_tree::running(state, n, *t);
		if(r >= 0) {
			if(auto d = focus_tree::finish_date(state, n, t->boxes[r]); d)
				canvas->days_left = std::max(0, int32_t(d.value) - int32_t(state.current_date.value));
		}
		if(state.key_is_localized(t->name))
			title->set_text(state, text::produce_simple_string(state, t->name));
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
		if(arranged_for.x != state.ui_state.root->base_data.size.x || arranged_for.y != state.ui_state.root->base_data.size.y)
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
	if(auto i = box_at(x, y); i >= 0) {
		sound::play_interface_sound(state, sound::get_click_sound(state), state.user_settings.interface_volume * state.user_settings.master_volume);
		selected = i;
		the_window->fill_page(state);
	}
	state.ui_state.drag_target = this;
	return message_result::consumed;
}

void focus_canvas::update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept {
	auto i = box_at(x, y);
	if(!tree || i < 0)
		return;
	if(states[i] != focus_tree::status::hinted) {
		write_line(state, contents, box_name(state, tree->boxes[i]), text::text_color::yellow);
		write_line(state, contents, words(state, state_key(states[i], states)));
		text::add_line_break_to_layout(state, contents);
	}
	describe_box(state, contents, *tree, states, i, days_left);
}

void focus_start_button::button_action(sys::state& state) noexcept {
	auto c = the_window->canvas;
	if(!c->tree || c->selected < 0)
		return;
	auto& b = c->tree->boxes[c->selected];
	auto n = state.local_player_nation;
	if(c->states[c->selected] == focus_tree::status::running) {
		command::take_decision(state, n, c->tree->cancel);
	} else if(b.settle && command::can_take_decision(state, n, b.settle)) {
		command::take_decision(state, n, b.settle);
	} else if(command::can_take_decision(state, n, b.start)) {
		command::take_decision(state, n, b.start);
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
	}
};

class focus_panel : public window_element_base {
	focus_panel_button* open = nullptr;
	image_element_base* icon = nullptr;
	simple_text_element_base* name = nullptr;
	simple_text_element_base* days = nullptr;
	float part = -1.0f;
	bool shown = false;

public:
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
		auto t = focus_tree::tree_of(state, n);
		auto r = t ? focus_tree::running(state, n, *t) : -1;
		bool choose = t && r < 0 && focus_tree::any_available(state, n, *t);
		shown = r >= 0 || choose || (t != nullptr);
		open->set_visible(state, shown);
		icon->set_visible(state, shown);
		name->set_visible(state, shown);
		days->set_visible(state, shown);
		part = -1.0f;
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
std::unique_ptr<element_base> make_focus_panel(sys::state& state) {
	return make_element_by_type<focus_panel>(state, "alice_focus_panel");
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

} // namespace ui
