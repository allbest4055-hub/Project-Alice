#pragma once
#include "commands.hpp"
#include "focus_tree.hpp"
#include "gui_focus_tree.hpp"
#include "military.hpp"
#include "nations.hpp"
#include "network.hpp"
#include "system_state.hpp"

// -test-war ME ENEMY: skips the menu and starts as ME, already at war with ENEMY and looking at the border between them.
// With PEACE as the enemy there is no war, and the focus tree opens if ME has one.
// For trying out a new version quickly. Its saves go into a folder of their own, so that no campaign is overwritten.
namespace test_war {

inline dcon::province_id border_between(sys::state& state, dcon::nation_id us, dcon::nation_id them) {
	for(int32_t i = 0; i < state.province_definitions.first_sea_province.index(); ++i) {
		dcon::province_id p{ dcon::province_id::value_base_t(i) };
		if(state.world.province_get_nation_from_province_control(p) != them)
			continue;
		for(auto adj : state.world.province_get_province_adjacency_as_connected_provinces(p)) {
			auto o = adj.get_connected_provinces(adj.get_connected_provinces(0) == p ? 1 : 0);
			if(o.get_nation_from_province_control() == us && (adj.get_type() & (province::border::impassible_bit | province::border::coastal_bit)) == 0)
				return p;
		}
	}
	return state.world.nation_get_capital(us);
}

// Call after network::init, before the other threads start. False if there are no such nations: then the menu opens as usual.
inline bool prepare(sys::state& state, std::string const& me, std::string const& enemy) {
	dcon::nation_id us, them;
	state.world.for_each_nation([&](dcon::nation_id n) {
		if(state.world.nation_get_owned_province_count(n) == 0)
			return;
		auto tag = nations::int_to_tag(state.world.national_identity_get_identifying_int(state.world.nation_get_identity_from_identity_holder(n)));
		if(tag == me)
			us = n;
		if(tag == enemy)
			them = n;
	});
	bool peace = enemy == "PEACE";
	if(!us || (!peace && (!them || us == them)))
		return false;
	state.mod_save_dir += NATIVE(" test");
	if(state.local_player_nation != us)
		network::switch_one_player(state, us, state.local_player_nation, state.local_player_id);
	if(!peace && !military::are_at_war(state, us, them)) {
		dcon::cb_type_id cb;
		state.world.for_each_cb_type([&](dcon::cb_type_id t) {
			if(!cb && (state.world.cb_type_get_type_bits(t) & military::cb_flag::po_annex) != 0)
				cb = t;
		});
		military::create_war(state, us, them, cb, dcon::state_definition_id{}, dcon::national_identity_id{}, dcon::nation_id{});
	}
	// everybody who joined would report it: the player knows about this war
	while(state.new_messages.front())
		state.new_messages.pop();
	static dcon::province_id look_at;
	look_at = peace ? state.world.nation_get_capital(us) : border_between(state, us, them);
	static bool open_tree;
	open_tree = peace;
	state.ui_state.invoke_on_ui_thread([](sys::state& state, ui::ui_function_argument) {
		command::notify_start_game(state);
		state.map_state.set_zoom(15.0f);
		state.map_state.center_map_on_province(state, look_at);
		if(open_tree)
			ui::toggle_focus_tree(state);
	});
	return true;
}

}
