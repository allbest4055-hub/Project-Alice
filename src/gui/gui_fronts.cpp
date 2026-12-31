#include "gui_fronts.hpp"

#include <algorithm>
#include <limits>

#include "fronts.hpp"
#include "game_scene.hpp"
#include "gui_fleets.hpp"
#include "gui_templates.hpp"
#include "opengl_wrapper.hpp"
#include "prng.hpp"
#include "sound.hpp"
#include "system_state.hpp"
#include "text.hpp"

namespace ui {

namespace {

// pictures in front_tools.png
enum front_icon : int32_t {
	icon_front = 0, icon_offensive = 2, icon_spearhead = 4, icon_fallback = 6, icon_execute = 8, icon_halt = 9,
	icon_withdraw = 10, icon_stance = 12, icon_add = 16, icon_release = 17, icon_delete = 18, icon_invasion = 19, icon_marshal = 21, icon_recruit = 23
};
constexpr int32_t orders_icon_garrison = 0; // in orders_tools.png
constexpr int32_t orders_icon_options = 11;
constexpr int32_t army_card_height = 114;
constexpr int32_t army_card_step = 96;
constexpr int32_t list_row_height = 32;

bool front_selected(sys::state& state) {
	return military::fronts::is_ours(state, state.selected_front);
}
// what the order buttons apply to: one front, or everything a marshal commands
std::vector<dcon::battle_front_id> commanded(sys::state& state) {
	if(state.selected_marshal != 0)
		return military::fronts::fronts_of_marshal(state, state.selected_marshal);
	if(front_selected(state))
		return { state.selected_front };
	return {};
}
template<typename F>
bool any_of_commanded(sys::state& state, F&& func) {
	auto fronts = commanded(state);
	return std::any_of(fronts.begin(), fronts.end(), func);
}
bool only_invasion(sys::state& state) {
	return front_selected(state) && military::fronts::is_invasion(state, state.selected_front);
}
bool only_garrison(sys::state& state) {
	return front_selected(state) && military::fronts::is_garrison(state, state.selected_front);
}
void execute_all(sys::state& state, std::vector<dcon::battle_front_id> const& fronts) {
	bool running = std::any_of(fronts.begin(), fronts.end(), [&](dcon::battle_front_id f) { return state.world.battle_front_get_executing(f); });
	for(auto f : fronts) {
		if(state.world.battle_front_get_executing(f) == running)
			military::fronts::toggle_execute(state, f);
	}
}

void refresh(sys::state& state) {
	state.map_state.unhandled_province_selection = true;
	state.game_state_updated.store(true, std::memory_order_release);
}

// units that were picked on the map and are not all in this front already
bool has_recruits_for(sys::state& state, dcon::battle_front_id f) {
	for(auto a : state.selected_armies) {
		if(military::get_effective_unit_commander(state, a) == state.local_player_nation && military::fronts::front_of(state, a) != f)
			return true;
	}
	return false;
}

void add_selection_to(sys::state& state, dcon::battle_front_id f) {
	auto units = state.selected_armies;
	for(auto a : units)
		military::fronts::add_army(state, f, a);
	game_scene::select_front(state, f);
}

std::string army_number(dcon::battle_front_id f) {
	auto n = f.index() + 1;
	auto ending = n % 100 >= 11 && n % 100 <= 13 ? "th" : (n % 10 == 1 ? "st" : (n % 10 == 2 ? "nd" : (n % 10 == 3 ? "rd" : "th")));
	return std::to_string(n) + ending;
}
std::string army_name(sys::state& state, dcon::battle_front_id f) {
	return army_number(f) + " " + text::produce_simple_string(state, "alice_front_army");
}
// the army and what it is there for
std::string front_title(sys::state& state, dcon::battle_front_id f) {
	if(!military::fronts::has_line(state, f))
		return army_name(state, f);
	if(military::fronts::is_invasion(state, f)) {
		if(auto targets = state.world.battle_front_get_offensive_targets(f); targets.size() > 0)
			return army_name(state, f) + ": " + text::get_name_as_string(state, dcon::fatten(state.world, targets[0]));
	}
	if(military::fronts::is_garrison(state, f)) { // the first state, and how many more
		auto states = state.world.battle_front_get_fallback_line(f);
		auto title = army_name(state, f);
		if(states.size() > 0)
			title += ": " + text::get_dynamic_state_name(state, state.world.province_get_state_membership(states[0]));
		return states.size() > 1 ? title + " +" + std::to_string(states.size() - 1) : title;
	}
	return army_name(state, f) + ": " + text::get_name_as_string(state, state.world.battle_front_get_target(f));
}

dcon::leader_id army_leader(sys::state& state, dcon::battle_front_id f) {
	dcon::leader_id best;
	for(auto a : military::fronts::list_armies(state, f)) {
		auto l = state.world.army_get_general_from_army_leadership(a);
		if(l && (!best || state.world.leader_get_prestige(l) > state.world.leader_get_prestige(best)))
			best = l;
	}
	return best;
}
std::string leader_name(sys::state& state, dcon::leader_id l) {
	return l ? std::string(state.to_string_view(state.world.leader_get_name(l))) : text::produce_simple_string(state, "alice_marshal_nobody");
}
// the same face for a general as everywhere else in the game
dcon::gfx_object_id leader_portrait(sys::state& state, dcon::leader_id l) {
	auto images = state.world.nation_get_primary_culture(state.local_player_nation).get_group_from_culture_group_membership().get_leader();
	if(!l || !images)
		return dcon::gfx_object_id{};
	auto faces = images.get_generals();
	if(faces.size() == 0)
		return dcon::gfx_object_id{};
	auto pick = rng::get_random(state, uint32_t(state.world.leader_get_since(l).value), uint32_t(l.value));
	return faces[rng::reduce(uint32_t(pick), faces.size())];
}
class portrait : public image_element_base {
	dcon::gfx_object_id nobody;
public:
	virtual dcon::leader_id leader(sys::state& state) noexcept = 0;
	void on_update(sys::state& state) noexcept override {
		if(!nobody)
			nobody = base_data.data.image.gfx_object;
		auto face = leader_portrait(state, leader(state));
		base_data.data.image.gfx_object = face ? face : nobody;
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};
void draw_bar(sys::state& state, int32_t x, int32_t y, int32_t width, int32_t height, float filled, float r, float g, float b) {
	ogl::render_alpha_colored_rect(state, float(x), float(y), float(width), float(height), 0.04f, 0.05f, 0.04f, 1.0f);
	if(auto w = std::clamp(filled, 0.0f, 1.0f) * float(width); w > 0.5f)
		ogl::render_alpha_colored_rect(state, float(x), float(y), w, float(height), r, g, b, 1.0f);
}
void draw_army_color(sys::state& state, dcon::battle_front_id f, int32_t x, int32_t y, int32_t width, int32_t height) {
	auto color = military::fronts::color_rgb(military::fronts::color_index(f));
	ogl::render_alpha_colored_rect(state, float(x), float(y), float(width), float(height),
		float((color >> 16) & 0xFF) / 255.0f, float((color >> 8) & 0xFF) / 255.0f, float(color & 0xFF) / 255.0f, 1.0f);
}

std::string_view stance_key(military::fronts::stance s) {
	switch(s) {
	case military::fronts::stance::hold: return "alice_front_stance_hold";
	case military::fronts::stance::cautious: return "alice_front_stance_cautious";
	case military::fronts::stance::balanced: return "alice_front_stance_balanced";
	default: return "alice_front_stance_aggressive";
	}
}

std::string invasion_status(sys::state& state, dcon::battle_front_id f) {
	auto s = military::fronts::get_invasion_state(state, f);
	std::string_view key;
	int64_t x = s.in_place, y = s.armies;
	switch(s.phase) {
	case military::fronts::invasion_phase::no_ships: key = "alice_invasion_no_ships"; x = s.transports; y = s.transports_needed; break;
	case military::fronts::invasion_phase::awaiting_ships: key = "alice_invasion_awaiting_ships"; break;
	case military::fronts::invasion_phase::ready: key = "alice_invasion_ready"; break;
	case military::fronts::invasion_phase::boarding: key = "alice_invasion_boarding"; break;
	case military::fronts::invasion_phase::at_sea: key = "alice_invasion_at_sea"; break;
	case military::fronts::invasion_phase::landing: key = "alice_invasion_landing"; break;
	case military::fronts::invasion_phase::called_off: key = "alice_invasion_called_off"; break;
	default: key = "alice_invasion_gathering"; break;
	}
	if(s.armies == 0)
		key = "alice_front_status_empty";
	text::substitution_map sub{};
	text::add_to_substitution_map(sub, text::variable_type::x, x);
	text::add_to_substitution_map(sub, text::variable_type::y, y);
	return text::resolve_string_substitution(state, key, sub);
}

std::string marshal_name(sys::state& state, int32_t marshal) {
	return leader_name(state, military::fronts::marshal_leader(state, marshal));
}

std::string garrison_status(sys::state& state, dcon::battle_front_id f) {
	auto g = military::fronts::get_garrison_state(state, f);
	std::string_view key = "alice_garrison_guarding";
	if(military::fronts::list_armies(state, f).empty())
		key = "alice_front_status_empty";
	else if(g.fighting > 0)
		key = "alice_front_status_fighting";
	else if(g.hunting > 0)
		key = "alice_garrison_hunting";
	else if(g.retaking > 0)
		key = "alice_garrison_retaking";
	text::substitution_map sub{};
	text::add_to_substitution_map(sub, text::variable_type::x, int64_t(g.fighting));
	return text::resolve_string_substitution(state, key, sub);
}

// a word or two on how things stand; the bars of the card tell the rest
std::string front_status(sys::state& state, dcon::battle_front_id f) {
	if(military::fronts::is_invasion(state, f))
		return invasion_status(state, f);
	if(military::fronts::is_garrison(state, f))
		return garrison_status(state, f);
	auto s = military::fronts::summarize(state, f);
	std::string_view key = "alice_front_status_preparing";
	if(s.armies == 0)
		key = "alice_front_status_empty";
	else if(s.armies_in_battle > 0)
		key = "alice_front_status_fighting";
	else if(!military::fronts::has_line(state, f))
		key = "alice_front_status_no_orders";
	else if(state.world.battle_front_get_falling_back(f))
		key = "alice_front_status_falling_back";
	else if(s.line_length == 0)
		key = "alice_front_status_no_border";
	else if(state.world.battle_front_get_executing(f))
		key = "alice_front_status_attacking";
	else if(s.average_planning >= 0.99f)
		key = "alice_front_status_ready";
	text::substitution_map sub{};
	text::add_to_substitution_map(sub, text::variable_type::x, int64_t(s.armies_in_battle));
	return text::resolve_string_substitution(state, key, sub);
}

// explains itself in a tooltip
class front_button_base : public button_element_base {
public:
	virtual std::string_view explanation(sys::state& state) noexcept = 0;
	tooltip_behavior has_tooltip(sys::state& state) noexcept override {
		return tooltip_behavior::variable_tooltip;
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		text::add_line(state, contents, explanation(state));
	}
};

// takes a drawing tool in hand
template<sys::army_group_order order, front_icon icon>
class front_tool_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override {
		if constexpr(order == sys::army_group_order::front_create)
			return "alice_front_new_tt";
		else if constexpr(order == sys::army_group_order::front_offensive)
			return "alice_front_offensive_tt";
		else if constexpr(order == sys::army_group_order::front_spearhead)
			return "alice_front_spearhead_tt";
		else if constexpr(order == sys::army_group_order::front_invasion)
			return "alice_front_invasion_tt";
		else
			return "alice_front_fallback_tt";
	}
	void button_action(sys::state& state) noexcept override {
		game_scene::pick_front_tool(state, order);
	}
	void on_update(sys::state& state) noexcept override {
		if constexpr(order == sys::army_group_order::front_create || order == sys::army_group_order::front_invasion)
			disabled = false;
		else
			disabled = only_invasion(state) || only_garrison(state) || !any_of_commanded(state, [&](dcon::battle_front_id f) { return military::fronts::has_line(state, f); });
		frame = int32_t(icon) + (state.selected_army_group_order == order ? 1 : 0);
	}
};

class front_withdraw_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_fall_back_tt"; }
	void button_action(sys::state& state) noexcept override {
		toggle_front_withdrawal(state);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = !any_of_commanded(state, [&](dcon::battle_front_id f) { return military::fronts::has_fallback(state, f); });
		frame = icon_withdraw + (any_of_commanded(state, [&](dcon::battle_front_id f) { return state.world.battle_front_get_falling_back(f); }) ? 1 : 0);
	}
};

// the garrison of an area, for an army or for the units picked on the map
class front_garrison_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_garrison_tt"; }
	void button_action(sys::state& state) noexcept override {
		game_scene::pick_front_tool(state, sys::army_group_order::front_garrison);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = state.selected_marshal != 0 || (!front_selected(state) && state.selected_armies.empty());
		frame = orders_icon_garrison + (state.selected_army_group_order == sys::army_group_order::front_garrison || only_garrison(state) ? 1 : 0);
	}
};
template<uint8_t option, int32_t place>
class garrison_option_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override {
		if constexpr(option == military::fronts::garrison_coasts)
			return "alice_garrison_coasts_tt";
		else if constexpr(option == military::fronts::garrison_borders)
			return "alice_garrison_borders_tt";
		else
			return "alice_garrison_rebels_tt";
	}
	void button_action(sys::state& state) noexcept override {
		military::fronts::toggle_garrison_option(state, state.selected_front, option);
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		frame = orders_icon_options + place * 2 + (front_selected(state) && military::fronts::garrison_option(state, state.selected_front, option) ? 1 : 0);
	}
};
class garrison_window_text : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override { set_text(state, text::produce_simple_string(state, "alice_garrison_title")); }
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};
class garrison_window : public window_element_base {
public:
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override {
		if(name == "title")
			return make_element_by_type<garrison_window_text>(state, id);
		if(name == "coasts")
			return make_element_by_type<garrison_option_button<military::fronts::garrison_coasts, 0>>(state, id);
		if(name == "borders")
			return make_element_by_type<garrison_option_button<military::fronts::garrison_borders, 1>>(state, id);
		if(name == "rebels")
			return make_element_by_type<garrison_option_button<military::fronts::garrison_rebels, 2>>(state, id);
		return nullptr;
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::consumed; }
};
bool orders_defined(sys::state& state, std::string_view name) { // the files may be missing
	return state.ui_state.defs_by_name.find(state.lookup_key(name)) != state.ui_state.defs_by_name.end();
}

// how to attack: the button shows the present choice and opens the others
bool choosing_stance = false;
class front_stance_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_stance_tt"; }
	void button_action(sys::state& state) noexcept override {
		choosing_stance = !choosing_stance;
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		auto fronts = commanded(state);
		disabled = fronts.empty() || only_invasion(state) || only_garrison(state);
		frame = icon_stance + int32_t(fronts.empty() ? military::fronts::stance::balanced : military::fronts::get_stance(state, fronts[0]));
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		if(auto fronts = commanded(state); !fronts.empty())
			text::add_line(state, contents, stance_key(military::fronts::get_stance(state, fronts[0])));
		text::add_line(state, contents, explanation(state));
	}
};
template<military::fronts::stance choice>
class front_stance_choice : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override {
		if constexpr(choice == military::fronts::stance::hold)
			return "alice_front_stance_hold_tt";
		else if constexpr(choice == military::fronts::stance::cautious)
			return "alice_front_stance_cautious_tt";
		else if constexpr(choice == military::fronts::stance::balanced)
			return "alice_front_stance_balanced_tt";
		else
			return "alice_front_stance_aggressive_tt";
	}
	void button_action(sys::state& state) noexcept override {
		for(auto f : commanded(state))
			military::fronts::set_stance(state, f, choice);
		choosing_stance = false;
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override { frame = icon_stance + int32_t(choice); }
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		if(auto fronts = commanded(state); !fronts.empty() && military::fronts::get_stance(state, fronts[0]) == choice)
			ogl::render_alpha_colored_rect(state, float(x - 2), float(y - 2), float(base_data.size.x + 4), float(base_data.size.y + 4), 1.0f, 0.86f, 0.5f, 1.0f);
		button_element_base::render(state, x, y);
	}
};
class stance_window_text : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override { set_text(state, text::produce_simple_string(state, "alice_front_stance_title")); }
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};
class stance_window : public window_element_base {
public:
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override {
		using military::fronts::stance;
		if(name == "title")
			return make_element_by_type<stance_window_text>(state, id);
		if(name == "hold")
			return make_element_by_type<front_stance_choice<stance::hold>>(state, id);
		if(name == "cautious")
			return make_element_by_type<front_stance_choice<stance::cautious>>(state, id);
		if(name == "balanced")
			return make_element_by_type<front_stance_choice<stance::balanced>>(state, id);
		if(name == "aggressive")
			return make_element_by_type<front_stance_choice<stance::aggressive>>(state, id);
		return nullptr;
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::consumed; }
};

class front_gather_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_add_tt"; }
	void button_action(sys::state& state) noexcept override {
		if(state.selected_marshal != 0) {
			military::fronts::gather_for_marshal(state, state.selected_marshal);
			game_scene::select_marshal(state, state.selected_marshal);
		} else {
			military::fronts::gather_nearby(state, state.selected_front);
			game_scene::select_front(state, state.selected_front);
		}
	}
	void on_update(sys::state& state) noexcept override {
		disabled = commanded(state).empty();
		frame = icon_add;
	}
};

class front_release_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_remove_tt"; }
	void button_action(sys::state& state) noexcept override {
		release_front_units(state);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = commanded(state).empty() || state.selected_armies.empty();
		frame = icon_release;
	}
};

class front_delete_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_delete_tt"; }
	void button_action(sys::state& state) noexcept override {
		delete_front_orders(state);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = commanded(state).empty();
		frame = icon_delete;
	}
};

// the window for raising troops: what is asked for, kept between uses
bool recruiting = false;
military::fronts::troops recruit_order{ 4, 3, 1 };

// recruits for a marshal go to his weakest army
dcon::battle_front_id recruiting_front(sys::state& state) {
	dcon::battle_front_id weakest;
	int32_t fewest = std::numeric_limits<int32_t>::max();
	for(auto f : commanded(state)) {
		auto size = military::fronts::troops_in_front(state, f).total() + military::fronts::recruits_for(state, f).total();
		if(size < fewest) {
			fewest = size;
			weakest = f;
		}
	}
	return weakest;
}

class front_recruit_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_recruit_tt"; }
	void button_action(sys::state& state) noexcept override {
		recruiting = !recruiting;
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = commanded(state).empty();
		frame = icon_recruit + (recruiting && !disabled ? 1 : 0);
	}
};

// puts the selected front under a field marshal, or takes it away from him
class front_marshal_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override {
		return state.selected_marshal != 0 || military::fronts::marshal_of(state, state.selected_front) != 0 ? "alice_marshal_leave_tt" : "alice_marshal_tt";
	}
	void button_action(sys::state& state) noexcept override {
		if(state.selected_marshal != 0) {
			military::fronts::dismiss_marshal(state, state.selected_marshal);
			game_scene::select_front(state, dcon::battle_front_id{});
		} else if(military::fronts::marshal_of(state, state.selected_front) != 0) {
			military::fronts::leave_marshal(state, state.selected_front);
			refresh(state);
		} else if(auto m = military::fronts::appoint_marshal(state, state.selected_front); m != 0) {
			game_scene::select_marshal(state, m);
		}
	}
	void on_update(sys::state& state) noexcept override {
		disabled = state.selected_marshal == 0 && !military::fronts::can_have_marshal(state, state.selected_front);
		frame = icon_marshal + (state.selected_marshal != 0 || (front_selected(state) && military::fronts::marshal_of(state, state.selected_front) != 0) ? 1 : 0);
	}
};

// the header of the order bar: what is selected and what to do with the tool in hand
class toolbar_text : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		std::string_view key;
		switch(state.selected_army_group_order) {
		case sys::army_group_order::front_create: key = "alice_front_hint_front"; break;
		case sys::army_group_order::front_offensive: key = "alice_front_hint_offensive"; break;
		case sys::army_group_order::front_spearhead: key = "alice_front_hint_spearhead"; break;
		case sys::army_group_order::front_fallback: key = "alice_front_hint_fallback"; break;
		case sys::army_group_order::front_invasion: key = "alice_front_hint_invasion"; break;
		case sys::army_group_order::front_garrison: key = "alice_garrison_hint"; break;
		default: break;
		}
		auto who = state.selected_marshal != 0 ? text::produce_simple_string(state, "alice_marshal_title") + " " + marshal_name(state, state.selected_marshal) : (front_selected(state) ? front_title(state, state.selected_front) : std::string());
		if(key.empty()) {
			auto f = state.selected_front;
			if(commanded(state).empty())
				key = "alice_front_hint_units";
			else if(state.selected_marshal != 0)
				key = "";
			else if(!military::fronts::has_line(state, f))
				key = "alice_front_hint_no_line";
			else if(only_garrison(state))
				key = "";
			else if(only_invasion(state)) {
				if(!state.world.battle_front_get_executing(f))
					key = military::fronts::get_invasion_state(state, f).outgunned ? "alice_front_hint_embark_danger" : "alice_front_hint_embark";
			} else if(state.world.battle_front_get_offensive_targets(f).size() == 0)
				key = "alice_front_hint_next";
		} else {
			who.clear();
		}
		auto what = key.empty() ? std::string() : text::produce_simple_string(state, key);
		set_text(state, who.empty() ? what : (what.empty() ? who : who + "  -  " + what));
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};

class front_toolbar : public window_element_base {
	static constexpr int32_t button_step = 38;
public:
	// The garrison button belongs between the fallback line and the withdrawal, but has files of its own: the others make room for it
	void on_create(sys::state& state) noexcept override {
		window_element_base::on_create(state);
		auto fallback = get_child_by_name(state, "alice_front_tool_fallback");
		if(!fallback || !orders_defined(state, "alice_orders_garrison"))
			return;
		auto before = fallback->base_data.position.x;
		for(auto& c : children) {
			if(c->base_data.get_element_type() == element_type::button)
				c->base_data.position.x = int16_t(c->base_data.position.x + (c->base_data.position.x <= before ? -button_step / 2 : button_step / 2));
		}
		auto button = make_element_by_type<front_garrison_button>(state, "alice_orders_garrison");
		button->base_data.position.x = int16_t(fallback->base_data.position.x + button_step);
		button->base_data.position.y = fallback->base_data.position.y;
		add_child_to_front(std::move(button));
	}
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override {
		if(name == "title")
			return make_element_by_type<toolbar_text>(state, id);
		if(name == "alice_front_tool_front")
			return make_element_by_type<front_tool_button<sys::army_group_order::front_create, icon_front>>(state, id);
		if(name == "alice_front_tool_offensive")
			return make_element_by_type<front_tool_button<sys::army_group_order::front_offensive, icon_offensive>>(state, id);
		if(name == "alice_front_tool_spearhead")
			return make_element_by_type<front_tool_button<sys::army_group_order::front_spearhead, icon_spearhead>>(state, id);
		if(name == "alice_front_tool_fallback")
			return make_element_by_type<front_tool_button<sys::army_group_order::front_fallback, icon_fallback>>(state, id);
		if(name == "alice_front_tool_invasion")
			return make_element_by_type<front_tool_button<sys::army_group_order::front_invasion, icon_invasion>>(state, id);
		if(name == "alice_front_tool_recruit")
			return make_element_by_type<front_recruit_button>(state, id);
		if(name == "alice_front_tool_marshal")
			return make_element_by_type<front_marshal_button>(state, id);
		if(name == "alice_front_tool_withdraw")
			return make_element_by_type<front_withdraw_button>(state, id);
		if(name == "alice_front_tool_stance")
			return make_element_by_type<front_stance_button>(state, id);
		if(name == "alice_front_tool_gather")
			return make_element_by_type<front_gather_button>(state, id);
		if(name == "alice_front_tool_release")
			return make_element_by_type<front_release_button>(state, id);
		if(name == "alice_front_tool_delete")
			return make_element_by_type<front_delete_button>(state, id);
		return nullptr;
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override {
		return message_result::consumed;
	}
};

enum class troop_class : uint8_t { infantry, artillery, cavalry };
template<troop_class kind>
int32_t& ordered() {
	if constexpr(kind == troop_class::infantry)
		return recruit_order.infantry;
	else if constexpr(kind == troop_class::artillery)
		return recruit_order.artillery;
	else
		return recruit_order.cavalry;
}

template<troop_class kind, int32_t step>
class recruit_step_button : public front_button_base {
	void change(sys::state& state, int32_t amount) noexcept {
		ordered<kind>() = std::clamp(ordered<kind>() + amount, 0, 50);
		sound::play_interface_sound(state, sound::get_click_sound(state), state.user_settings.interface_volume * state.user_settings.master_volume);
		refresh(state);
	}
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_recruit_step_tt"; }
	void button_action(sys::state& state) noexcept override { change(state, step); }
	void button_shift_action(sys::state& state) noexcept override { change(state, step * 5); }
	void on_update(sys::state& state) noexcept override {
		frame = step > 0 ? 1 : 0;
		disabled = step < 0 && ordered<kind>() == 0;
	}
};

template<troop_class kind>
class recruit_class_text : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		auto n = state.local_player_nation;
		auto type = kind == troop_class::infantry ? military::get_best_infantry(state, n) : (kind == troop_class::artillery ? military::get_best_artillery(state, n) : military::get_best_cavalry(state, n));
		set_text(state, std::to_string(ordered<kind>()) + "  " + (type ? text::produce_simple_string(state, state.military_definitions.unit_base_definitions[type].name) : std::string("-")));
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type t) noexcept override { return message_result::unseen; }
};

template<int32_t line>
class recruit_info_text : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		auto f = recruiting_front(state);
		if(!recruiting || !f)
			return;
		text::substitution_map sub{};
		if constexpr(line == 0) {
			set_text(state, text::produce_simple_string(state, "alice_recruit_title") + " " + front_title(state, f));
		} else if constexpr(line == 1) {
			auto outlook = military::fronts::get_recruit_outlook(state, f, recruit_order);
			text::add_to_substitution_map(sub, text::variable_type::x, int64_t(outlook.soldiers));
			set_text(state, text::resolve_string_substitution(state, "alice_recruit_soldiers", sub));
		} else if constexpr(line == 2) {
			auto outlook = military::fronts::get_recruit_outlook(state, f, recruit_order);
			text::add_to_substitution_map(sub, text::variable_type::x, text::fp_currency{ outlook.cost });
			text::add_to_substitution_map(sub, text::variable_type::y, int64_t(outlook.days));
			set_text(state, text::resolve_string_substitution(state, "alice_recruit_cost", sub));
		} else {
			auto coming = military::fronts::recruits_for(state, f);
			text::add_to_substitution_map(sub, text::variable_type::x, int64_t(coming.total()));
			set_text(state, text::resolve_string_substitution(state, "alice_recruit_coming", sub));
		}
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type t) noexcept override { return message_result::unseen; }
};

class recruit_go_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_recruit_go_tt"; }
	void button_action(sys::state& state) noexcept override {
		military::fronts::raise_troops(state, recruiting_front(state), recruit_order);
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		auto f = recruiting_front(state);
		auto possible = recruiting && f ? std::min(recruit_order.total(), military::fronts::get_recruit_outlook(state, f, recruit_order).soldiers) : 0;
		disabled = possible <= 0;
		text::substitution_map sub{};
		text::add_to_substitution_map(sub, text::variable_type::x, int64_t(possible));
		set_button_text(state, text::resolve_string_substitution(state, "alice_recruit_go", sub));
	}
};

class recruit_replace_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_recruit_replace_tt"; }
	void button_action(sys::state& state) noexcept override {
		bool on = any_of_commanded(state, [&](dcon::battle_front_id f) { return state.world.battle_front_get_replace_losses(f); });
		for(auto f : commanded(state)) {
			if(state.world.battle_front_get_replace_losses(f) == on)
				military::fronts::toggle_replace_losses(state, f);
		}
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = commanded(state).empty();
		frame = any_of_commanded(state, [&](dcon::battle_front_id f) { return state.world.battle_front_get_replace_losses(f); }) ? 1 : 0;
	}
};

class recruit_window : public window_element_base {
public:
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override {
		if(name == "title")
			return make_element_by_type<recruit_info_text<0>>(state, id);
		if(name == "soldiers")
			return make_element_by_type<recruit_info_text<1>>(state, id);
		if(name == "cost")
			return make_element_by_type<recruit_info_text<2>>(state, id);
		if(name == "coming")
			return make_element_by_type<recruit_info_text<3>>(state, id);
		if(name == "infantry_text")
			return make_element_by_type<recruit_class_text<troop_class::infantry>>(state, id);
		if(name == "infantry_less")
			return make_element_by_type<recruit_step_button<troop_class::infantry, -1>>(state, id);
		if(name == "infantry_more")
			return make_element_by_type<recruit_step_button<troop_class::infantry, 1>>(state, id);
		if(name == "artillery_text")
			return make_element_by_type<recruit_class_text<troop_class::artillery>>(state, id);
		if(name == "artillery_less")
			return make_element_by_type<recruit_step_button<troop_class::artillery, -1>>(state, id);
		if(name == "artillery_more")
			return make_element_by_type<recruit_step_button<troop_class::artillery, 1>>(state, id);
		if(name == "cavalry_text")
			return make_element_by_type<recruit_class_text<troop_class::cavalry>>(state, id);
		if(name == "cavalry_less")
			return make_element_by_type<recruit_step_button<troop_class::cavalry, -1>>(state, id);
		if(name == "cavalry_more")
			return make_element_by_type<recruit_step_button<troop_class::cavalry, 1>>(state, id);
		if(name == "replace")
			return make_element_by_type<recruit_replace_button>(state, id);
		if(name == "go")
			return make_element_by_type<recruit_go_button>(state, id);
		return nullptr;
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override {
		return message_result::consumed;
	}
};

class front_card : public window_element_base {
public:
	dcon::battle_front_id front;
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override;
};

class front_card_button : public button_element_base {
public:
	void button_action(sys::state& state) noexcept override {
		auto f = static_cast<front_card*>(parent)->front;
		if(state.selected_front == f && game_scene::whole_front_selected(state)) // once more: go and see
			game_scene::center_on_front(state, f);
		else
			game_scene::select_front(state, f);
	}
	void button_ctrl_action(sys::state& state) noexcept override {
		add_selection_to(state, static_cast<front_card*>(parent)->front);
	}
	void button_right_action(sys::state& state) noexcept override {
		if(auto f = static_cast<front_card*>(parent)->front; has_recruits_for(state, f))
			add_selection_to(state, f);
	}
	void on_update(sys::state& state) noexcept override {
		frame = state.selected_front == static_cast<front_card*>(parent)->front ? 1 : 0;
	}
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		button_element_base::render(state, x, y);
		draw_army_color(state, static_cast<front_card*>(parent)->front, x + 5, y + 5, 16, 12);
	}
	tooltip_behavior has_tooltip(sys::state& state) noexcept override { return tooltip_behavior::variable_tooltip; }
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		auto f = static_cast<front_card*>(parent)->front;
		if(!military::fronts::is_ours(state, f))
			return;
		if(military::fronts::is_invasion(state, f)) {
			auto i = military::fronts::get_invasion_state(state, f);
			text::add_line(state, contents, "alice_invasion_info_from", text::variable_type::x, state.world.province_get_name(state.world.battle_front_get_anchor(f)));
			text::add_line(state, contents, "alice_invasion_info_ships", text::variable_type::x, int64_t(i.transports), text::variable_type::y, int64_t(i.transports_needed));
			if(i.outgunned)
				text::add_line(state, contents, "alice_invasion_info_danger");
			text::add_line(state, contents, "alice_invasion_info_steps");
			text::add_line_break_to_layout(state, contents);
			text::add_line(state, contents, "alice_front_card_tt");
			return;
		}
		auto s = military::fronts::summarize(state, f);
		if(military::fronts::is_garrison(state, f))
			s.enemy_strength = military::fronts::get_garrison_state(state, f).enemy_strength;
		{
			auto title = front_title(state, f) + " (" + leader_name(state, army_leader(state, f)) + ")";
			auto box = text::open_layout_box(contents);
			text::add_unparsed_text_to_layout_box(state, contents, box, title);
			text::close_layout_box(contents, box);
		}
		text::add_line(state, contents, "alice_front_info_strength", text::variable_type::x, text::fp_one_place{ s.own_strength }, text::variable_type::y, text::fp_one_place{ s.enemy_strength });
		text::add_line(state, contents, "alice_front_info_battles", text::variable_type::x, int64_t(s.armies_in_battle));
		if(auto coming = military::fronts::recruits_for(state, f).total(); coming > 0)
			text::add_line(state, contents, "alice_recruit_coming", text::variable_type::x, int64_t(coming));
		if(state.world.battle_front_get_replace_losses(f))
			text::add_line(state, contents, "alice_recruit_replacing");
		text::add_line(state, contents, "alice_front_info_planning", text::variable_type::x, text::fp_percentage{ s.average_planning });
		if(!military::fronts::has_line(state, f))
			text::add_line(state, contents, "alice_front_info_no_orders");
		else if(military::fronts::is_garrison(state, f)) {
			auto g = military::fronts::get_garrison_state(state, f);
			text::add_line(state, contents, "alice_garrison_info", text::variable_type::x, int64_t(g.held), text::variable_type::y, int64_t(g.posts), text::variable_type::val, int64_t(g.provinces));
		} else if(s.line_length == 0)
			text::add_line(state, contents, "alice_front_info_no_border");
		text::add_line_break_to_layout(state, contents);
		text::add_line(state, contents, "alice_front_card_tt");
	}
};

class front_card_portrait : public portrait {
public:
	dcon::leader_id leader(sys::state& state) noexcept override { return army_leader(state, static_cast<front_card*>(parent)->front); }
};

class front_card_name : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		if(auto f = static_cast<front_card*>(parent)->front; military::fronts::is_ours(state, f))
			set_text(state, army_name(state, f));
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};

// how many units, and how many regiments are coming
template<bool recruits>
class front_card_count : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		auto f = static_cast<front_card*>(parent)->front;
		if(!military::fronts::is_ours(state, f))
			return;
		auto n = recruits ? military::fronts::recruits_for(state, f).total() : int32_t(military::fronts::list_armies(state, f).size());
		set_text(state, !recruits ? std::to_string(n) : (n > 0 ? "+" + std::to_string(n) : std::string()));
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};

// the bars above the text: preparations, strength
class front_card_status : public simple_text_element_base {
	float planning = 0.0f;
	float strength = 0.0f;
public:
	void on_update(sys::state& state) noexcept override {
		auto f = static_cast<front_card*>(parent)->front;
		if(!military::fronts::is_ours(state, f))
			return;
		set_text(state, front_status(state, f));
		planning = military::fronts::summarize(state, f).average_planning;
		strength = 0.0f;
		auto units = military::fronts::list_armies(state, f);
		for(auto a : units)
			strength += military::fronts::average_strength(state, a) / float(units.size());
	}
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		draw_bar(state, x, y - 13, base_data.size.x, 5, planning, 0.93f, 0.76f, 0.32f);
		draw_bar(state, x, y - 6, base_data.size.x, 4, strength, 0.42f, 0.72f, 0.34f);
		simple_text_element_base::render(state, x, y);
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};

// attack or halt; while loose units are selected it takes them in instead
class front_card_order_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return frame == 2 ? "alice_front_card_add_tt" : "alice_front_execute_tt"; }
	void button_action(sys::state& state) noexcept override {
		auto f = static_cast<front_card*>(parent)->front;
		if(has_recruits_for(state, f) && commanded(state).empty()) {
			add_selection_to(state, f);
		} else {
			military::fronts::toggle_execute(state, f);
			refresh(state);
		}
	}
	void on_update(sys::state& state) noexcept override {
		auto f = static_cast<front_card*>(parent)->front;
		if(!military::fronts::is_ours(state, f))
			return;
		disabled = false;
		if(has_recruits_for(state, f) && commanded(state).empty())
			frame = 2;
		else if(!military::fronts::can_execute(state, f)) {
			disabled = true;
			frame = 0;
		} else
			frame = state.world.battle_front_get_executing(f) ? 1 : 0;
	}
};

std::unique_ptr<element_base> front_card::make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept {
	if(name == "alice_front_card_button")
		return make_element_by_type<front_card_button>(state, id);
	if(name == "alice_front_card_name")
		return make_element_by_type<front_card_name>(state, id);
	if(name == "alice_front_card_status")
		return make_element_by_type<front_card_status>(state, id);
	if(name == "alice_front_card_portrait")
		return make_element_by_type<front_card_portrait>(state, id);
	if(name == "alice_front_card_count")
		return make_element_by_type<front_card_count<false>>(state, id);
	if(name == "alice_front_card_coming")
		return make_element_by_type<front_card_count<true>>(state, id);
	if(name == "alice_front_card_order")
		return make_element_by_type<front_card_order_button>(state, id);
	return nullptr;
}

// a field marshal's card stands before those of his armies
class marshal_card : public window_element_base {
public:
	int32_t marshal = 0;
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override;
};

class marshal_card_button : public button_element_base {
public:
	void button_action(sys::state& state) noexcept override {
		game_scene::select_marshal(state, static_cast<marshal_card*>(parent)->marshal);
	}
	void on_update(sys::state& state) noexcept override {
		auto m = static_cast<marshal_card*>(parent)->marshal;
		frame = m != 0 && state.selected_marshal == m ? 1 : 0;
	}
	tooltip_behavior has_tooltip(sys::state& state) noexcept override { return tooltip_behavior::variable_tooltip; }
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		auto m = static_cast<marshal_card*>(parent)->marshal;
		text::substitution_map sub{};
		auto name = marshal_name(state, m);
		text::add_to_substitution_map(sub, text::variable_type::x, std::string_view{ name });
		text::add_line(state, contents, "alice_marshal_info_name", text::variable_type::x, std::string_view{ name });
		for(auto f : military::fronts::fronts_of_marshal(state, m)) {
			auto line = front_title(state, f) + ": " + front_status(state, f);
			auto box = text::open_layout_box(contents);
			text::add_unparsed_text_to_layout_box(state, contents, box, line);
			text::close_layout_box(contents, box);
		}
		text::add_line_break_to_layout(state, contents);
		text::add_line(state, contents, "alice_marshal_card_tt");
	}
};

class marshal_card_name : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		if(auto m = static_cast<marshal_card*>(parent)->marshal; m != 0)
			set_text(state, text::produce_simple_string(state, "alice_marshal_title"));
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};

class marshal_card_status : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		text::substitution_map sub{};
		text::add_to_substitution_map(sub, text::variable_type::x, int64_t(military::fronts::fronts_of_marshal(state, static_cast<marshal_card*>(parent)->marshal).size()));
		set_text(state, text::resolve_string_substitution(state, "alice_marshal_status", sub));
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};

class marshal_card_portrait : public portrait {
public:
	dcon::leader_id leader(sys::state& state) noexcept override { return military::fronts::marshal_leader(state, static_cast<marshal_card*>(parent)->marshal); }
};

class marshal_card_order_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_marshal_execute_tt"; }
	void button_action(sys::state& state) noexcept override {
		execute_all(state, military::fronts::fronts_of_marshal(state, static_cast<marshal_card*>(parent)->marshal));
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = true;
		frame = 0;
		for(auto f : military::fronts::fronts_of_marshal(state, static_cast<marshal_card*>(parent)->marshal)) {
			disabled = disabled && !military::fronts::can_execute(state, f);
			frame = state.world.battle_front_get_executing(f) ? 1 : frame;
		}
	}
};

std::unique_ptr<element_base> marshal_card::make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept {
	if(name == "alice_marshal_card_button")
		return make_element_by_type<marshal_card_button>(state, id);
	if(name == "alice_marshal_card_name")
		return make_element_by_type<marshal_card_name>(state, id);
	if(name == "alice_marshal_card_portrait")
		return make_element_by_type<marshal_card_portrait>(state, id);
	if(name == "alice_marshal_card_status")
		return make_element_by_type<marshal_card_status>(state, id);
	if(name == "alice_marshal_card_order")
		return make_element_by_type<marshal_card_order_button>(state, id);
	return nullptr;
}

// an army from the units picked on the map
class front_new_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_new_army_tt"; }
	void button_action(sys::state& state) noexcept override { game_scene::start_army(state); }
};
class front_new_text : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override { set_text(state, text::produce_simple_string(state, "alice_front_new")); }
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};
class front_free_text : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		text::substitution_map sub{};
		text::add_to_substitution_map(sub, text::variable_type::x, int64_t(military::fronts::list_free_armies(state).size()));
		set_text(state, text::resolve_string_substitution(state, "alice_front_free", sub));
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};
class front_new_card : public window_element_base {
public:
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override {
		if(name == "button")
			return make_element_by_type<front_new_button>(state, id);
		if(name == "title")
			return make_element_by_type<front_new_text>(state, id);
		if(name == "free")
			return make_element_by_type<front_free_text>(state, id);
		return nullptr;
	}
};

// ---------------------------------------------------------------- the units of the selected army, on the left

class army_list_row : public window_element_base {
public:
	dcon::army_id army;
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override;
};
dcon::army_id army_of_row(element_base* row) { return static_cast<army_list_row*>(row)->army; }

class army_row_button : public front_button_base {
	float strength = 0.0f;
	float org = 0.0f;
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_row_tt"; }
	void button_action(sys::state& state) noexcept override { game_scene::select_unit_of_front(state, army_of_row(parent)); }
	void on_update(sys::state& state) noexcept override {
		auto a = army_of_row(parent);
		if(!a || !state.world.army_is_valid(a))
			return;
		frame = !game_scene::whole_front_selected(state) && std::find(state.selected_armies.begin(), state.selected_armies.end(), a) != state.selected_armies.end() ? 1 : 0;
		strength = military::fronts::average_strength(state, a);
		org = military::fronts::average_org(state, a);
	}
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		button_element_base::render(state, x, y);
		// standing bars: morale, strength
		auto standing = [&](int32_t at, float filled, float r, float g, float b) {
			auto h = float(list_row_height - 12);
			auto part = h * std::clamp(filled, 0.0f, 1.0f);
			ogl::render_alpha_colored_rect(state, float(x + at), float(y + 5), 5.0f, h, 0.04f, 0.05f, 0.04f, 1.0f);
			ogl::render_alpha_colored_rect(state, float(x + at), float(y + 5) + h - part, 5.0f, part, r, g, b, 1.0f);
		};
		standing(6, org, 0.42f, 0.72f, 0.34f);
		standing(13, strength, 0.85f, 0.62f, 0.28f);
	}
};

enum class row_part { troops, place, doing };
template<row_part part>
class army_row_text : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		auto a = army_of_row(parent);
		if(!a || !state.world.army_is_valid(a))
			return;
		if constexpr(part == row_part::troops) {
			int32_t infantry = 0, artillery = 0, cavalry = 0;
			for(auto r : state.world.army_get_army_membership(a)) {
				switch(state.military_definitions.unit_base_definitions[r.get_regiment().get_type()].type) {
				case military::unit_type::infantry: ++infantry; break;
				case military::unit_type::cavalry: ++cavalry; break;
				default: ++artillery; break;
				}
			}
			set_text(state, std::to_string(infantry) + "/" + std::to_string(cavalry) + "/" + std::to_string(artillery));
		} else if constexpr(part == row_part::place) {
			set_text(state, text::produce_simple_string(state, state.world.province_get_name(state.world.army_get_location_from_army_location(a))));
		} else {
			std::string_view key = "alice_front_row_waiting";
			auto path = state.world.army_get_path(a);
			auto f = military::fronts::front_of(state, a);
			auto here = state.world.army_get_location_from_army_location(a);
			auto line = military::fronts::compute_front_line(state, f);
			if(state.world.army_get_battle_from_army_battle_participation(a))
				key = "alice_front_row_battle";
			else if(state.world.army_get_is_retreating(a))
				key = "alice_front_row_retreat";
			else if(state.world.army_get_navy_from_army_transport(a))
				key = "alice_front_row_sea";
			else if(path.size() > 0 && military::fronts::under_manual_orders(state, a))
				key = "alice_front_row_hand";
			else if(path.size() > 0)
				key = "alice_front_row_marching";
			else if(military::province_is_under_siege(state, here) && state.world.province_get_nation_from_province_control(here) != state.local_player_nation)
				key = "alice_front_row_siege";
			else if(std::find(line.begin(), line.end(), here) != line.end())
				key = "alice_front_row_line";
			else if(auto& posts = military::fronts::garrison_posts(f); f && military::fronts::is_garrison(state, f) && std::find(posts.begin(), posts.end(), here) != posts.end())
				key = "alice_garrison_row_guard";
			set_text(state, text::produce_simple_string(state, key));
		}
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};

class army_row_remove : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_row_remove_tt"; }
	void button_action(sys::state& state) noexcept override {
		auto f = state.selected_front;
		military::fronts::remove_army(state, army_of_row(parent));
		game_scene::select_front(state, f);
	}
};

std::unique_ptr<element_base> army_list_row::make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept {
	if(name == "button")
		return make_element_by_type<army_row_button>(state, id);
	if(name == "troops")
		return make_element_by_type<army_row_text<row_part::troops>>(state, id);
	if(name == "place")
		return make_element_by_type<army_row_text<row_part::place>>(state, id);
	if(name == "doing")
		return make_element_by_type<army_row_text<row_part::doing>>(state, id);
	if(name == "remove")
		return make_element_by_type<army_row_remove>(state, id);
	return nullptr;
}

class army_list_portrait : public portrait {
public:
	dcon::leader_id leader(sys::state& state) noexcept override { return army_leader(state, state.selected_front); }
};
template<int32_t line>
class army_list_text : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		auto f = state.selected_front;
		if(!front_selected(state))
			return;
		auto units = military::fronts::list_armies(state, f);
		if constexpr(line == 0) {
			set_text(state, front_title(state, f));
		} else if constexpr(line == 1) {
			set_text(state, leader_name(state, army_leader(state, f)));
		} else if constexpr(line == 2) {
			text::substitution_map sub{};
			text::add_to_substitution_map(sub, text::variable_type::x, int64_t(units.size()));
			text::add_to_substitution_map(sub, text::variable_type::y, int64_t(military::fronts::troops_in_front(state, f).total()));
			set_text(state, text::resolve_string_substitution(state, "alice_front_list_size", sub));
		} else {
			text::substitution_map sub{};
			text::add_to_substitution_map(sub, text::variable_type::x, text::fp_percentage{ military::fronts::summarize(state, f).average_planning });
			set_text(state, text::resolve_string_substitution(state, "alice_front_info_planning", sub));
		}
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};
class army_list_all : public front_button_base { // the whole army again, after picking one of its units
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_list_all_tt"; }
	void button_action(sys::state& state) noexcept override {
		if(game_scene::whole_front_selected(state))
			game_scene::center_on_front(state, state.selected_front);
		else
			game_scene::select_front(state, state.selected_front);
	}
};
class army_list_close : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_list_close_tt"; }
	void button_action(sys::state& state) noexcept override { game_scene::select_front(state, dcon::battle_front_id{}); }
};

} // namespace

void front_bar_window::on_create(sys::state& state) noexcept {
	window_element_base::on_create(state);
	for(int32_t i = 0; i < card_count; ++i) {
		auto card = make_element_by_type<front_card>(state, "alice_front_card");
		cards.push_back(card.get());
		add_child_to_front(std::move(card));
	}
	for(int32_t i = 0; i < military::fronts::max_marshals; ++i) {
		auto card = make_element_by_type<marshal_card>(state, "alice_marshal_card");
		marshal_cards.push_back(card.get());
		add_child_to_front(std::move(card));
	}
	if(auto bar = make_fleet_toolbar(state); bar) {
		fleets = bar.get();
		add_child_to_front(std::move(bar));
	}
	if(orders_defined(state, "alice_garrison_window")) {
		auto options = make_element_by_type<garrison_window>(state, "alice_garrison_window");
		garrisons = options.get();
		add_child_to_front(std::move(options));
	}
}

std::unique_ptr<element_base> front_bar_window::make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept {
	if(name == "alice_front_toolbar") {
		auto ptr = make_element_by_type<front_toolbar>(state, id);
		toolbar = ptr.get();
		return ptr;
	}
	if(name == "alice_recruit_window") {
		auto ptr = make_element_by_type<recruit_window>(state, id);
		recruits = ptr.get();
		return ptr;
	}
	if(name == "alice_stance_window") {
		auto ptr = make_element_by_type<stance_window>(state, id);
		stances = ptr.get();
		return ptr;
	}
	if(name == "alice_front_new_card") {
		auto ptr = make_element_by_type<front_new_card>(state, id);
		new_card = ptr.get();
		return ptr;
	}
	return nullptr;
}

bool front_bar_window::wanted(sys::state& state) noexcept {
	if(!state.local_player_nation)
		return false;
	return state.world.nation_get_is_at_war(state.local_player_nation) || !state.selected_armies.empty()
		|| state.selected_army_group_order == sys::army_group_order::front_create || state.selected_army_group_order == sys::army_group_order::front_invasion
		|| !military::fronts::list_fronts(state).empty();
}

// The number of cards per row follows from the room between the province window and the minimap
void front_bar_window::on_update(sys::state& state) noexcept {
	auto fronts = military::fronts::list_fronts(state);
	auto marshals = military::fronts::list_marshals(state);
	bool show = wanted(state);
	bool tools = show && (!commanded(state).empty() || !state.selected_armies.empty() || state.selected_army_group_order == sys::army_group_order::front_create
		|| state.selected_army_group_order == sys::army_group_order::front_invasion);

	// every marshal followed by his armies, then the fronts without one, and last the card that starts a new front
	std::vector<element_base*> order;
	int32_t used = 0;
	auto show_front = [&](dcon::battle_front_id f) {
		if(used < card_count) {
			static_cast<front_card*>(cards[used])->front = f;
			order.push_back(cards[used++]);
		}
	};
	for(size_t i = 0; i < marshals.size(); ++i) {
		static_cast<marshal_card*>(marshal_cards[i])->marshal = marshals[i];
		order.push_back(marshal_cards[i]);
		for(auto f : fronts) {
			if(military::fronts::marshal_of(state, f) == marshals[i])
				show_front(f);
		}
	}
	for(auto f : fronts) {
		if(military::fronts::marshal_of(state, f) == 0)
			show_front(f);
	}
	for(int32_t i = 0; i < card_count; ++i) {
		if(i >= used)
			static_cast<front_card*>(cards[i])->front = dcon::battle_front_id{};
		cards[i]->set_visible(state, show && i < used);
	}
	for(size_t i = 0; i < marshal_cards.size(); ++i)
		marshal_cards[i]->set_visible(state, show && i < marshals.size());
	new_card->set_visible(state, show);
	order.push_back(new_card);

	auto screen_width = int32_t(float(state.x_size) / state.user_settings.ui_scale);
	auto per_row = std::clamp((screen_width - 760) / army_card_step, 5, 11);
	auto slots = int32_t(order.size());
	auto rows = (slots + per_row - 1) / per_row;
	for(int32_t i = 0; i < slots; ++i) {
		auto row = i / per_row; // the first row is the lowest
		auto in_row = std::min(per_row, slots - row * per_row);
		auto left = (base_data.size.x - in_row * army_card_step) / 2;
		order[i]->base_data.position.x = int16_t(left + (i % per_row) * army_card_step);
		order[i]->base_data.position.y = int16_t(base_data.size.y - (row + 1) * (army_card_height + 4));
	}
	auto top = base_data.size.y - rows * (army_card_height + 4);
	if(fleets) {
		bool ships = fleet_toolbar_wanted(state) && state.selected_army_group_order != sys::army_group_order::front_create && state.selected_army_group_order != sys::army_group_order::front_invasion;
		tools = tools && !ships;
		fleets->set_visible(state, ships);
		fleets->base_data.position.x = int16_t((base_data.size.x - fleets->base_data.size.x) / 2);
		fleets->base_data.position.y = int16_t((show ? top : int32_t(base_data.size.y)) - fleets->base_data.size.y - 4); // without cards it sinks to the bottom
	}
	toolbar->set_visible(state, tools);
	toolbar->base_data.position.x = int16_t((base_data.size.x - toolbar->base_data.size.x) / 2);
	toolbar->base_data.position.y = int16_t(top - toolbar->base_data.size.y - 4);
	auto any = !commanded(state).empty();
	auto recruits_open = tools && recruiting && any;
	recruits->set_visible(state, recruits_open);
	recruits->base_data.position.x = int16_t((base_data.size.x - recruits->base_data.size.x) / 2);
	recruits->base_data.position.y = int16_t(toolbar->base_data.position.y - recruits->base_data.size.y - 4);
	if(!any || only_invasion(state) || only_garrison(state))
		choosing_stance = false;
	if(garrisons) { // above its button
		garrisons->set_visible(state, tools && !recruits_open && only_garrison(state));
		garrisons->base_data.position.x = int16_t(toolbar->base_data.position.x + 361 - garrisons->base_data.size.x / 2);
		garrisons->base_data.position.y = int16_t(toolbar->base_data.position.y - garrisons->base_data.size.y - 4);
	}
	stances->set_visible(state, tools && choosing_stance);
	stances->base_data.position.x = int16_t(toolbar->base_data.position.x);
	stances->base_data.position.y = int16_t(toolbar->base_data.position.y - stances->base_data.size.y - 4);

	if(auto list = state.ui_state.army_list; list) {
		bool open = game_scene::front_list_open(state);
		if(open && list->is_visible())
			list->impl_on_update(state);
		else
			list->set_visible(state, open);
		// the window of a single unit stands beside the list
		state.ui_state.army_status_window->base_data.position.x = int16_t(open ? list->base_data.size.x + 4 : 0);
	}
}

void front_bar_window::render(sys::state& state, int32_t x, int32_t y) noexcept {
	// a marshal and his armies stand on one plate
	for(auto m : marshal_cards) {
		if(!m->is_visible())
			continue;
		auto marshal = static_cast<marshal_card*>(m)->marshal;
		auto behind = [&](element_base* card) {
			ogl::render_alpha_colored_rect(state, float(x + card->base_data.position.x - 3), float(y + card->base_data.position.y - 3),
				float(army_card_step + 2), float(army_card_height + 6), 0.62f, 0.48f, 0.2f, 0.75f);
		};
		behind(m);
		for(auto c : cards) {
			if(c->is_visible() && military::fronts::marshal_of(state, static_cast<front_card*>(c)->front) == marshal)
				behind(c);
		}
	}
	window_element_base::render(state, x, y);
}

void army_list_window::on_create(sys::state& state) noexcept {
	window_element_base::on_create(state);
	for(int32_t i = 0; i < row_count; ++i) {
		auto row = make_element_by_type<army_list_row>(state, "alice_army_list_row");
		row->base_data.position.y = int16_t(header_height + i * list_row_height);
		rows.push_back(row.get());
		add_child_to_front(std::move(row));
	}
}
std::unique_ptr<element_base> army_list_window::make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept {
	if(name == "portrait")
		return make_element_by_type<army_list_portrait>(state, id);
	if(name == "title")
		return make_element_by_type<army_list_text<0>>(state, id);
	if(name == "general")
		return make_element_by_type<army_list_text<1>>(state, id);
	if(name == "size")
		return make_element_by_type<army_list_text<2>>(state, id);
	if(name == "planning")
		return make_element_by_type<army_list_text<3>>(state, id);
	if(name == "all")
		return make_element_by_type<army_list_all>(state, id);
	if(name == "close")
		return make_element_by_type<army_list_close>(state, id);
	return nullptr;
}
void army_list_window::on_update(sys::state& state) noexcept {
	auto units = military::fronts::list_armies(state, state.selected_front);
	first = std::clamp(first, 0, std::max(0, int32_t(units.size()) - row_count));
	for(int32_t i = 0; i < row_count; ++i) {
		bool used = first + i < int32_t(units.size());
		static_cast<army_list_row*>(rows[i])->army = used ? units[first + i] : dcon::army_id{};
		rows[i]->set_visible(state, used);
	}
}
message_result army_list_window::test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept {
	auto shown = std::count_if(rows.begin(), rows.end(), [](element_base* r) { return r->is_visible(); });
	return y < header_height + int32_t(shown) * list_row_height ? message_result::consumed : message_result::unseen;
}
message_result army_list_window::on_scroll(sys::state& state, int32_t x, int32_t y, float amount, sys::key_modifiers mods) noexcept {
	first += amount > 0.0f ? -1 : 1;
	impl_on_update(state);
	return message_result::consumed;
}

void toggle_front_withdrawal(sys::state& state) {
	auto with_line = commanded(state);
	std::erase_if(with_line, [&](dcon::battle_front_id f) { return !military::fronts::has_fallback(state, f); });
	bool running = std::any_of(with_line.begin(), with_line.end(), [&](dcon::battle_front_id f) { return state.world.battle_front_get_falling_back(f); });
	for(auto f : with_line) {
		if(state.world.battle_front_get_falling_back(f) == running)
			military::fronts::toggle_fall_back(state, f);
	}
	refresh(state);
}

void release_front_units(sys::state& state) {
	auto f = state.selected_front;
	auto units = state.selected_armies;
	for(auto a : units) {
		if(military::fronts::front_of(state, a))
			military::fronts::remove_army(state, a);
	}
	game_scene::select_front(state, military::fronts::is_ours(state, f) && !military::fronts::list_armies(state, f).empty() ? f : dcon::battle_front_id{});
}

// step by step: first the plans, then the line, at last the army or the marshal's command itself
void delete_front_orders(sys::state& state) {
	auto fronts = commanded(state);
	if(fronts.empty())
		return;
	if(state.selected_army_group_order != sys::army_group_order::none)
		state.selected_army_group_order = sys::army_group_order::none;
	bool plans = std::any_of(fronts.begin(), fronts.end(), [&](dcon::battle_front_id f) {
		return !military::fronts::is_invasion(state, f) && (state.world.battle_front_get_offensive_targets(f).size() > 0 || military::fronts::has_fallback(state, f));
	});
	if(plans) {
		for(auto f : fronts)
			military::fronts::clear_plans(state, f);
		refresh(state);
	} else if(state.selected_marshal != 0) {
		military::fronts::dismiss_marshal(state, state.selected_marshal);
		game_scene::select_front(state, dcon::battle_front_id{});
	} else if(military::fronts::has_line(state, fronts[0])) {
		military::fronts::clear_line(state, fronts[0]);
		refresh(state);
	} else {
		military::fronts::delete_front(state, fronts[0]);
		game_scene::select_front(state, dcon::battle_front_id{});
	}
}

}
