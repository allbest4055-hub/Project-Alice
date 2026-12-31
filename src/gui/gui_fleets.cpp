#include "gui_fleets.hpp"

#include <algorithm>

#include "fleets.hpp"
#include "game_scene.hpp"
#include "gui_templates.hpp"
#include "sound.hpp"
#include "system_state.hpp"
#include "text.hpp"

namespace ui {

namespace {

// pictures in orders_tools.png; the pressed one follows
enum fleet_icon : int32_t {
	fleet_icon_patrol = 2, fleet_icon_blockade = 4, fleet_icon_escort = 6, fleet_icon_port = 8, fleet_icon_stop = 10
};

std::vector<dcon::navy_id> commanded_fleets(sys::state& state) {
	auto result = state.selected_navies;
	std::erase_if(result, [&](dcon::navy_id n) { return !military::fleets::can_command(state, n); });
	return result;
}

void show_fleet_change(sys::state& state, bool done) {
	sound::play_effect(state, done ? sound::get_navy_move_sound(state) : sound::get_error_sound(state), state.user_settings.effects_volume * state.user_settings.master_volume);
	state.map_state.unhandled_province_selection = true;
	state.game_state_updated.store(true, std::memory_order_release);
}
void drop_fleet_tool(sys::state& state) {
	auto tool = state.selected_army_group_order;
	if(tool == sys::army_group_order::fleet_patrol || tool == sys::army_group_order::fleet_blockade)
		game_scene::pick_front_tool(state, tool); // the same tool again puts it away
}
void order_escort(sys::state& state) {
	drop_fleet_tool(state);
	show_fleet_change(state, military::fleets::set_escort(state, commanded_fleets(state)));
}
void order_stop(sys::state& state) {
	drop_fleet_tool(state);
	military::fleets::stop(state, commanded_fleets(state));
	show_fleet_change(state, true);
}

std::string fleet_status(sys::state& state, dcon::navy_id n) {
	using military::fleets::activity;
	using military::fleets::order;
	auto s = military::fleets::get_state(state, n);
	std::string_view key = "alice_fleet_waiting";
	switch(s.doing) {
	case activity::sailing: key = "alice_fleet_sailing"; break;
	case activity::on_station: key = s.kind == order::blockade ? "alice_fleet_blockading" : "alice_fleet_patrolling"; break;
	case activity::engaging: key = "alice_fleet_engaging"; break;
	case activity::fighting: key = "alice_fleet_fighting"; break;
	case activity::retreating: key = "alice_fleet_retreating"; break;
	case activity::to_port: key = s.kind == order::port ? "alice_fleet_returning" : "alice_fleet_to_repairs"; break;
	case activity::repairing: key = "alice_fleet_repairing"; break;
	case activity::sheltering: key = "alice_fleet_sheltering"; break;
	case activity::following: key = "alice_fleet_escorting"; break;
	case activity::by_hand: key = "alice_fleet_by_hand"; break;
	case activity::carrying: key = "alice_fleet_carrying"; break;
	case activity::invading: key = "alice_fleet_invading"; break;
	default: key = s.kind == order::escort ? "alice_fleet_no_transports" : "alice_fleet_waiting"; break;
	}
	if(s.kind == order::none)
		key = "alice_fleet_no_orders";
	text::substitution_map sub{};
	text::add_to_substitution_map(sub, text::variable_type::x, state.world.province_get_name(s.place));
	return text::resolve_string_substitution(state, key, sub);
}

class fleet_button_base : public button_element_base {
public:
	virtual std::string_view explanation(sys::state& state) noexcept = 0;
	tooltip_behavior has_tooltip(sys::state& state) noexcept override { return tooltip_behavior::variable_tooltip; }
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		text::add_line(state, contents, explanation(state));
		text::add_line_break_to_layout(state, contents);
		text::add_line(state, contents, "alice_fleet_rules_tt");
	}
	// pressed if every selected fleet has this order
	static bool all_have(sys::state& state, military::fleets::order kind) {
		auto fleets = commanded_fleets(state);
		return !fleets.empty() && std::all_of(fleets.begin(), fleets.end(), [&](dcon::navy_id n) { return military::fleets::get_state(state, n).kind == kind; });
	}
};

class fleet_patrol_button : public fleet_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_fleet_patrol_tt"; }
	void button_action(sys::state& state) noexcept override { game_scene::pick_front_tool(state, sys::army_group_order::fleet_patrol); }
	void on_update(sys::state& state) noexcept override {
		frame = fleet_icon_patrol + (state.selected_army_group_order == sys::army_group_order::fleet_patrol || all_have(state, military::fleets::order::patrol) ? 1 : 0);
	}
};
class fleet_blockade_button : public fleet_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_fleet_blockade_tt"; }
	void button_action(sys::state& state) noexcept override { game_scene::pick_front_tool(state, sys::army_group_order::fleet_blockade); }
	void on_update(sys::state& state) noexcept override {
		disabled = !state.world.nation_get_is_at_war(state.local_player_nation);
		frame = fleet_icon_blockade + (state.selected_army_group_order == sys::army_group_order::fleet_blockade || all_have(state, military::fleets::order::blockade) ? 1 : 0);
	}
};
class fleet_escort_button : public fleet_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_fleet_escort_tt"; }
	void button_action(sys::state& state) noexcept override { order_escort(state); }
	void on_update(sys::state& state) noexcept override { frame = fleet_icon_escort + (all_have(state, military::fleets::order::escort) ? 1 : 0); }
};
class fleet_port_button : public fleet_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_fleet_port_tt"; }
	void button_action(sys::state& state) noexcept override {
		drop_fleet_tool(state);
		show_fleet_change(state, military::fleets::set_return(state, commanded_fleets(state)));
	}
	void on_update(sys::state& state) noexcept override { frame = fleet_icon_port + (all_have(state, military::fleets::order::port) ? 1 : 0); }
};
class fleet_stop_button : public fleet_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_fleet_stop_tt"; }
	void button_action(sys::state& state) noexcept override { order_stop(state); }
	void on_update(sys::state& state) noexcept override { frame = fleet_icon_stop; }
};

// what the fleets are doing, or what to do with the tool in hand
class fleet_toolbar_text : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		if(state.selected_army_group_order == sys::army_group_order::fleet_patrol) {
			set_text(state, text::produce_simple_string(state, "alice_fleet_hint_patrol"));
			return;
		}
		if(state.selected_army_group_order == sys::army_group_order::fleet_blockade) {
			set_text(state, text::produce_simple_string(state, "alice_fleet_hint_blockade"));
			return;
		}
		std::string doing;
		int64_t ships = 0;
		for(auto n : commanded_fleets(state)) {
			auto members = state.world.navy_get_navy_membership(n);
			ships += int64_t(members.end() - members.begin());
			auto status = fleet_status(state, n);
			if(doing.empty())
				doing = status;
			else if(doing != status)
				doing = text::produce_simple_string(state, "alice_fleet_mixed");
		}
		text::substitution_map sub{};
		text::add_to_substitution_map(sub, text::variable_type::x, ships);
		set_text(state, doing + ", " + text::resolve_string_substitution(state, ships == 1 ? "alice_fleet_one_ship" : "alice_fleet_ships", sub));
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};

class fleet_toolbar : public window_element_base {
public:
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override {
		if(name == "title")
			return make_element_by_type<fleet_toolbar_text>(state, id);
		if(name == "patrol")
			return make_element_by_type<fleet_patrol_button>(state, id);
		if(name == "blockade")
			return make_element_by_type<fleet_blockade_button>(state, id);
		if(name == "escort")
			return make_element_by_type<fleet_escort_button>(state, id);
		if(name == "port")
			return make_element_by_type<fleet_port_button>(state, id);
		if(name == "stop")
			return make_element_by_type<fleet_stop_button>(state, id);
		return nullptr;
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::consumed; }
};

} // namespace

std::unique_ptr<element_base> make_fleet_toolbar(sys::state& state) {
	if(state.ui_state.defs_by_name.find(state.lookup_key("alice_fleet_toolbar")) == state.ui_state.defs_by_name.end())
		return nullptr;
	return make_element_by_type<fleet_toolbar>(state, "alice_fleet_toolbar");
}

bool fleet_toolbar_wanted(sys::state& state) {
	return state.selected_armies.empty() && !commanded_fleets(state).empty();
}

bool fleet_hotkeys(sys::state& state, sys::virtual_key keycode) {
	if(!fleet_toolbar_wanted(state))
		return false;
	switch(keycode) {
	case sys::virtual_key::C:
		game_scene::pick_front_tool(state, sys::army_group_order::fleet_patrol);
		return true;
	case sys::virtual_key::B:
		if(state.world.nation_get_is_at_war(state.local_player_nation))
			game_scene::pick_front_tool(state, sys::army_group_order::fleet_blockade);
		return true;
	case sys::virtual_key::V:
		order_escort(state);
		return true;
	case sys::virtual_key::DELETE_KEY:
		order_stop(state);
		return true;
	default:
		return false;
	}
}

}
