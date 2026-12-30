#include "gui_fronts.hpp"

#include <algorithm>
#include <limits>

#include "fronts.hpp"
#include "game_scene.hpp"
#include "gui_templates.hpp"
#include "opengl_wrapper.hpp"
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
constexpr int32_t card_width = 126;
constexpr int32_t card_height = 54;
constexpr int32_t card_step = 130;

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

std::string front_title(sys::state& state, dcon::battle_front_id f) {
	if(military::fronts::is_invasion(state, f)) {
		if(auto targets = state.world.battle_front_get_offensive_targets(f); targets.size() > 0)
			return std::to_string(f.index() + 1) + ". " + text::get_name_as_string(state, dcon::fatten(state.world, targets[0]));
	}
	return std::to_string(f.index() + 1) + ". " + text::get_name_as_string(state, state.world.battle_front_get_target(f));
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
	auto l = military::fronts::marshal_leader(state, marshal);
	return l ? std::string(state.to_string_view(state.world.leader_get_name(l))) : text::produce_simple_string(state, "alice_marshal_nobody");
}

std::string front_status(sys::state& state, dcon::battle_front_id f) {
	if(military::fronts::is_invasion(state, f))
		return invasion_status(state, f);
	auto s = military::fronts::summarize(state, f);
	std::string_view key = "alice_front_status_holding";
	if(s.line_length == 0)
		key = "alice_front_status_no_border";
	else if(s.armies == 0)
		key = "alice_front_status_empty";
	else if(state.world.battle_front_get_falling_back(f))
		key = "alice_front_status_falling_back";
	else if(state.world.battle_front_get_executing(f))
		key = "alice_front_status_attacking";
	text::substitution_map sub{};
	text::add_to_substitution_map(sub, text::variable_type::x, int64_t(s.armies));
	text::add_to_substitution_map(sub, text::variable_type::y, text::fp_percentage{ s.average_planning });
	if(auto coming = military::fronts::recruits_for(state, f).total(); coming > 0) { // no room for the preparations as well: the tooltip has them
		if(key == std::string_view("alice_front_status_holding"))
			key = "alice_front_status_recruits";
		text::add_to_substitution_map(sub, text::variable_type::num, int64_t(coming));
	}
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
			disabled = commanded(state).empty() || only_invasion(state);
		frame = int32_t(icon) + (state.selected_army_group_order == order ? 1 : 0);
	}
};

class front_execute_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_execute_tt"; }
	void button_action(sys::state& state) noexcept override {
		execute_all(state, commanded(state));
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = !any_of_commanded(state, [&](dcon::battle_front_id f) { return military::fronts::can_execute(state, f); });
		frame = any_of_commanded(state, [&](dcon::battle_front_id f) { return state.world.battle_front_get_executing(f); }) ? icon_halt : icon_execute;
	}
};

class front_withdraw_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_fall_back_tt"; }
	void button_action(sys::state& state) noexcept override {
		bool running = any_of_commanded(state, [&](dcon::battle_front_id f) { return state.world.battle_front_get_falling_back(f); });
		for(auto f : commanded(state)) {
			if(state.world.battle_front_get_falling_back(f) == running)
				military::fronts::toggle_fall_back(state, f);
		}
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = !any_of_commanded(state, [&](dcon::battle_front_id f) { return state.world.battle_front_get_fallback_line(f).size() > 0; });
		frame = icon_withdraw + (any_of_commanded(state, [&](dcon::battle_front_id f) { return state.world.battle_front_get_falling_back(f); }) ? 1 : 0);
	}
};

class front_stance_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_stance_tt"; }
	void button_action(sys::state& state) noexcept override {
		auto fronts = commanded(state);
		if(fronts.empty())
			return;
		military::fronts::cycle_stance(state, fronts[0]);
		for(auto f : fronts)
			military::fronts::set_stance(state, f, military::fronts::get_stance(state, fronts[0]));
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		auto fronts = commanded(state);
		disabled = fronts.empty() || only_invasion(state);
		frame = icon_stance + int32_t(fronts.empty() ? military::fronts::stance::balanced : military::fronts::get_stance(state, fronts[0]));
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		if(auto fronts = commanded(state); !fronts.empty())
			text::add_line(state, contents, stance_key(military::fronts::get_stance(state, fronts[0])));
		text::add_line(state, contents, explanation(state));
	}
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
		auto f = state.selected_front;
		auto units = state.selected_armies;
		for(auto a : units) {
			if(military::fronts::front_of(state, a) == f)
				military::fronts::remove_army(state, a);
		}
		game_scene::select_front(state, f);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = !front_selected(state) || state.selected_armies.empty();
		frame = icon_release;
	}
};

class front_delete_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_delete_tt"; }
	void button_action(sys::state& state) noexcept override {
		// first the plans, then the front or the marshal's command itself
		if(state.selected_marshal != 0) {
			auto fronts = commanded(state);
			if(std::any_of(fronts.begin(), fronts.end(), [&](dcon::battle_front_id f) {
				return state.world.battle_front_get_offensive_targets(f).size() > 0 || state.world.battle_front_get_fallback_line(f).size() > 0;
			})) {
				for(auto f : fronts)
					military::fronts::clear_plans(state, f);
				refresh(state);
			} else {
				military::fronts::dismiss_marshal(state, state.selected_marshal);
				game_scene::select_front(state, dcon::battle_front_id{});
			}
			return;
		}
		auto f = state.selected_front;
		if(military::fronts::is_invasion(state, f)) {
			military::fronts::delete_front(state, f);
			game_scene::select_front(state, dcon::battle_front_id{});
		} else if(state.world.battle_front_get_offensive_targets(f).size() > 0 || state.world.battle_front_get_fallback_line(f).size() > 0) {
			military::fronts::clear_plans(state, f);
			refresh(state);
		} else {
			military::fronts::delete_front(state, f);
			game_scene::select_front(state, dcon::battle_front_id{});
		}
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

class front_toolbar : public window_element_base {
public:
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override {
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
		if(name == "alice_front_tool_execute")
			return make_element_by_type<front_execute_button>(state, id);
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

// what to do with the tool in hand
class front_hint_text : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		std::string_view key;
		switch(state.selected_army_group_order) {
		case sys::army_group_order::front_create: key = "alice_front_hint_front"; break;
		case sys::army_group_order::front_offensive: key = "alice_front_hint_offensive"; break;
		case sys::army_group_order::front_spearhead: key = "alice_front_hint_spearhead"; break;
		case sys::army_group_order::front_fallback: key = "alice_front_hint_fallback"; break;
		case sys::army_group_order::front_invasion: key = "alice_front_hint_invasion"; break;
		default: break;
		}
		if(!key.empty())
			set_text(state, text::produce_simple_string(state, key));
		else if(only_invasion(state) && !state.world.battle_front_get_executing(state.selected_front))
			set_text(state, text::produce_simple_string(state, military::fronts::get_invasion_state(state, state.selected_front).outgunned ? "alice_front_hint_embark_danger" : "alice_front_hint_embark"));
		else if(front_selected(state) && state.world.battle_front_get_offensive_targets(state.selected_front).size() == 0)
			set_text(state, text::produce_simple_string(state, "alice_front_hint_next"));
		else
			set_text(state, "");
	}
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		if(!cached_text.empty())
			ogl::render_alpha_colored_rect(state, float(x), float(y), float(base_data.size.x), float(base_data.size.y), 0.05f, 0.07f, 0.05f, 0.75f);
		simple_text_element_base::render(state, x, y);
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override {
		return message_result::unseen;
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
		game_scene::select_front(state, static_cast<front_card*>(parent)->front);
	}
	void button_ctrl_action(sys::state& state) noexcept override {
		add_selection_to(state, static_cast<front_card*>(parent)->front);
	}
	void on_update(sys::state& state) noexcept override {
		frame = state.selected_front == static_cast<front_card*>(parent)->front ? 1 : 0;
	}
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		button_element_base::render(state, x, y);
		auto color = military::fronts::color_rgb(military::fronts::color_index(static_cast<front_card*>(parent)->front));
		ogl::render_alpha_colored_rect(state, float(x + 4), float(y + 5), 5.0f, float(base_data.size.y - 10),
			float((color >> 16) & 0xFF) / 255.0f, float((color >> 8) & 0xFF) / 255.0f, float(color & 0xFF) / 255.0f, 1.0f);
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
		text::add_line(state, contents, "alice_front_info_strength", text::variable_type::x, text::fp_one_place{ s.own_strength }, text::variable_type::y, text::fp_one_place{ s.enemy_strength });
		text::add_line(state, contents, "alice_front_info_battles", text::variable_type::x, int64_t(s.armies_in_battle));
		if(auto coming = military::fronts::recruits_for(state, f).total(); coming > 0)
			text::add_line(state, contents, "alice_recruit_coming", text::variable_type::x, int64_t(coming));
		if(state.world.battle_front_get_replace_losses(f))
			text::add_line(state, contents, "alice_recruit_replacing");
		text::add_line(state, contents, "alice_front_info_planning", text::variable_type::x, text::fp_percentage{ s.average_planning });
		if(s.line_length == 0)
			text::add_line(state, contents, "alice_front_info_no_border");
		text::add_line_break_to_layout(state, contents);
		text::add_line(state, contents, "alice_front_card_tt");
	}
};

class front_card_name : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		auto f = static_cast<front_card*>(parent)->front;
		if(military::fronts::is_ours(state, f))
			set_text(state, front_title(state, f));
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};

class front_card_status : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		auto f = static_cast<front_card*>(parent)->front;
		if(military::fronts::is_ours(state, f))
			set_text(state, front_status(state, f));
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
			set_text(state, marshal_name(state, m));
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};

class marshal_card_status : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		auto m = static_cast<marshal_card*>(parent)->marshal;
		auto fronts = military::fronts::fronts_of_marshal(state, m);
		int64_t armies = 0;
		for(auto f : fronts)
			armies += int64_t(military::fronts::list_armies(state, f).size());
		text::substitution_map sub{};
		text::add_to_substitution_map(sub, text::variable_type::x, int64_t(fronts.size()));
		text::add_to_substitution_map(sub, text::variable_type::y, armies);
		set_text(state, text::resolve_string_substitution(state, "alice_marshal_status", sub));
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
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
	if(name == "alice_marshal_card_status")
		return make_element_by_type<marshal_card_status>(state, id);
	if(name == "alice_marshal_card_order")
		return make_element_by_type<marshal_card_order_button>(state, id);
	return nullptr;
}

class front_new_card : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_new_tt"; }
	void button_action(sys::state& state) noexcept override {
		// a further front, not a new place for the selected one; units picked on the map move over to it
		auto units = game_scene::whole_front_selected(state) ? std::vector<dcon::army_id>{} : state.selected_armies;
		game_scene::select_front(state, dcon::battle_front_id{});
		state.selected_armies = units;
		game_scene::pick_front_tool(state, sys::army_group_order::front_create);
	}
	void on_update(sys::state& state) noexcept override {
		frame = commanded(state).empty() && state.selected_army_group_order == sys::army_group_order::front_create ? 1 : 0;
		set_button_text(state, text::produce_simple_string(state, "alice_front_new"));
	}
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
	if(name == "alice_front_hint") {
		auto ptr = make_element_by_type<front_hint_text>(state, id);
		hint = ptr.get();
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
	auto per_row = std::clamp((screen_width - 820) / card_step, 3, 8);
	auto slots = int32_t(order.size());
	auto rows = (slots + per_row - 1) / per_row;
	for(int32_t i = 0; i < slots; ++i) {
		auto row = i / per_row; // the first row is the lowest
		auto in_row = std::min(per_row, slots - row * per_row);
		auto left = (base_data.size.x - in_row * card_step) / 2;
		order[i]->base_data.position.x = int16_t(left + (i % per_row) * card_step);
		order[i]->base_data.position.y = int16_t(base_data.size.y - (row + 1) * (card_height + 4));
	}
	auto top = base_data.size.y - rows * (card_height + 4);
	toolbar->set_visible(state, tools);
	toolbar->base_data.position.x = int16_t((base_data.size.x - toolbar->base_data.size.x) / 2);
	toolbar->base_data.position.y = int16_t(top - toolbar->base_data.size.y - 4);
	hint->set_visible(state, tools);
	hint->base_data.position.x = int16_t((base_data.size.x - hint->base_data.size.x) / 2);
	hint->base_data.position.y = int16_t(toolbar->base_data.position.y - hint->base_data.size.y - 4);
	recruits->set_visible(state, tools && recruiting && !commanded(state).empty());
	recruits->base_data.position.x = int16_t((base_data.size.x - recruits->base_data.size.x) / 2);
	recruits->base_data.position.y = int16_t(hint->base_data.position.y - recruits->base_data.size.y - 4);
}

}
