#include "explain.hpp"
#include "gui_focus_tree.hpp"
#include "fronts.hpp"
#include "fleets.hpp"
#include "gui_fronts.hpp"
#include "gui_fleets.hpp"
#include "game_scene.hpp"
#include "gui_province_window.hpp"
#include "gui_console.hpp"
#include "gui_chat_window.hpp"
#include "gui_event.hpp"
#include "gui_map_icons.hpp"
#include "gui_battle_bubbles.hpp"
#include "gui_war_overview.hpp"
#include "simple_fs.hpp"
#include "user_interactions.hpp"
#include "gui_combat.hpp"
#include "gui_units.hpp"
#include "gui_leaders.hpp"
#include "alice_ui.hpp"
#include "immediate_mode.hpp"
#include "commands.hpp"


namespace game_scene {

void highlight_given_state(sys::state& state, std::vector<uint32_t>& data, dcon::province_id selected_province);
void production_screen_hotkeys(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod);
void select_production_state(sys::state& state);
void render_unitless_ui_ingame(sys::state& state);
ui::mouse_probe recalculate_mouse_probe_unitless(sys::state& state, ui::mouse_probe mouse_probe, ui::mouse_probe tooltip_probe);
ui::mouse_probe recalculate_tooltip_probe_unitless(sys::state& state, ui::mouse_probe mouse_probe, ui::mouse_probe tooltip_probe);
void notify_production_map_movement_stopped(sys::state& state);

void switch_scene(sys::state& state, scene_id ui_scene) {

	switch(ui_scene) {
	case scene_id::in_game_state_selector:
		state.current_scene = state_wargoal_selector();

		state.stored_map_mode = state.map_state.active_map_mode;
		map_mode::set_map_mode(state, map_mode::mode::state_select);
		state.set_selected_province(dcon::province_id{});

		break;
	case scene_id::in_game_national_identity_selector:
		state.current_scene = national_identity_selector();

		if (state.current_scene.id != scene_id::in_game_state_selector)
			state.stored_map_mode = state.map_state.active_map_mode;
		map_mode::set_map_mode(state, map_mode::mode::nation_identity_select);
		state.set_selected_province(dcon::province_id{});

		break;

	case scene_id::in_game_basic:
		// Bring back remembered map mode we had before the selector
		if(state.current_scene.id == scene_id::in_game_state_selector || state.current_scene.id == scene_id::in_game_national_identity_selector) {
			map_mode::set_map_mode(state, state.stored_map_mode);
		}

		state.current_scene = basic_game();

		break;

	case scene_id::in_game_economy_viewer:
		state.current_scene = economy_viewer_scene();

		break;

	case scene_id::in_game_military:
		state.current_scene = battleplan_editor();
		state.selected_army_group_order = sys::army_group_order::none; // front lines have tools of their own
		state.drawing_front_order = false;
		state.front_draft.clear();

		break;

	case scene_id::end_screen:
		state.current_scene = end_screen();

		break;

	case scene_id::pick_nation:
		state.current_scene = nation_picker();

		break;

	case scene_id::in_game_military_selector:
		state.current_scene = battleplan_editor_add_army();

		break;
	case scene_id::in_game_production_view:
	{
		state.current_scene = scene_properties{
			.id = scene_id::in_game_production_view,

			.get_root = [](sys::state& state) { return state.ui_state.root_production_view.get(); },
			.borders = borders_granularity::state,
			.rbutton_selected_units = do_nothing_province_target,
			.rbutton_province = do_nothing_province_target,
			.allow_drag_selection = false,
			.on_drag_start = do_nothing_screen,
			.drag_selection = do_nothing_screen,
			.lbutton_up = do_nothing,
			.on_province_selected = select_production_state,
			.keycode_mapping = replace_keycodes_map_movement,
			.handle_hotkeys_key_down = production_screen_hotkeys,
			.handle_hotkeys_key_up = do_nothing_hotkeys,
			.console_log = console_log_other,
			.render_ui = render_unitless_ui_ingame,
			.recalculate_mouse_probe = recalculate_mouse_probe_unitless,
			.recalculate_tooltip_probe = recalculate_tooltip_probe_unitless,
			.on_game_state_update = generic_map_scene_update,
			.on_game_state_update_update_ui = do_nothing,
			.on_map_movement_stopped = notify_production_map_movement_stopped,
			.update_highlight_texture = highlight_given_state
		};
		{
			auto ptr = alice_ui::display_at_front<alice_ui::make_production_main>(state);
			ptr->base_data.size.y = state.ui_state.root_production_view->base_data.size.y;
		}
		{
			auto ptr = alice_ui::display_at_front<alice_ui::make_production_rh_view>(state);
			ptr->base_data.size.y = state.ui_state.root_production_view->base_data.size.y;
		}
		alice_ui::display_at_front<alice_ui::make_production_directives_window>(state);
		break;
	}
	case scene_id::in_game_preview:
		state.current_scene = ingame_preview();
		break;
	case scene_id::count: // this should never happen
		assert(false);
		break;
	}
	
	state.game_state_updated.store(true, std::memory_order_release);
}

void notify_production_map_movement_stopped(sys::state& state) {
	alice_ui::display_at_front<alice_ui::make_production_rh_view>(state, alice_ui::display_closure_command::return_pointer)->impl_on_update(state);
}

void do_nothing_province_target(sys::state& state,
		dcon::nation_id nation,
		dcon::province_id target,
		sys::key_modifiers mod) { }
void do_nothing(sys::state& state) { }
void do_nothing_screen(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) { }

bool belongs_on_map(sys::state& state, ui::element_base* checked_element) {
	while(checked_element != nullptr) {
		if(checked_element == state.ui_state.units_root.get())
			return true;
		if(checked_element == state.ui_state.unit_counter_box.get())
			return true;
		if(checked_element == state.ui_state.battle_bubbles.get())
			return true;
		if(checked_element == state.ui_state.unit_details_box.get())
			return true;
		checked_element = checked_element->parent;
	}
	return false;
}

sys::projection_mode get_view(sys::state& state) {
	return state.user_settings.map_is_globe;
}

float get_effects_volume(sys::state& state) {
	return state.user_settings.effects_volume * state.user_settings.master_volume;
}

void selected_units_control(
	sys::state& state,
	dcon::nation_id nation,
	dcon::province_id target,
	sys::key_modifiers mod
) {
	bool fail = false;
	bool army_play = false;
	//as opposed to queueing
	bool reset_orders = (uint8_t(mod) & uint8_t(sys::key_modifiers::modifiers_shift)) == 0;

	float volume = get_effects_volume(state);
	if(reset_orders) {
		for(auto a : state.selected_armies) {
			if(command::can_retreat_move_or_stop_army(state, state.local_player_nation, a, target)) {
				command::move_retreat_or_stop_army(state, state.local_player_nation, a, target, state.ui_state.selected_army_order);
				army_play = true;
			}
			else {
				fail = true;
			}
		}
		for(auto a : state.selected_navies) {
			if(command::can_move_retreat_or_stop_navy(state, state.local_player_nation, a, target)) {
				command::move_retreat_or_stop_navy(state, state.local_player_nation, a, target);
			} else {
				fail = true;
			}
		}
	}
	else {
		for(auto a : state.selected_armies) {
			if(command::can_move_army(state, state.local_player_nation, a, target, false).empty()) {
				fail = true;
			} else {
				command::move_army(state, state.local_player_nation, a, target, false, state.ui_state.selected_army_order);
				army_play = true;
			}
		}
		for(auto a : state.selected_navies) {
			if(command::can_move_navy(state, state.local_player_nation, a, target, false).empty()) {
				fail = true;
			} else {
				command::move_navy(state, state.local_player_nation, a, target, false);
			}
		}
	}

	if(!fail) {
		if(army_play) {
			sound::play_effect(state, sound::get_army_move_sound(state), volume);
		} else {
			sound::play_effect(state, sound::get_navy_move_sound(state), volume);
		}
	} else {
		sound::play_effect(state, sound::get_error_sound(state), volume);
	}
}

void open_diplomacy(
	sys::state& state,
	dcon::nation_id nation,
	dcon::province_id target,
	sys::key_modifiers mod
) {
	auto owner = state.world.province_get_nation_from_province_ownership(target);
	if(owner) {
		sys::open_diplomacy_window(state, owner);
	} else {
		sys::open_diplomacy_window(state, nation);
	}
}

void select_production_state(sys::state& state) {
	auto si = state.world.province_get_state_membership(state.map_state.selected_province);
	if(si.get_nation_from_state_ownership() == state.local_player_nation) {
		auto ptr = alice_ui::display_at_front<alice_ui::make_production_main>(state, alice_ui::display_closure_command::return_pointer);
		auto location_ptr = ptr->get_by_name(state, "selected_location");
		*((dcon::state_instance_id*)location_ptr) = si.id;
		ptr->impl_on_update(state);
	} else {
		auto ptr = alice_ui::display_at_front<alice_ui::make_production_main>(state, alice_ui::display_closure_command::return_pointer);
		auto location_ptr = ptr->get_by_name(state, "selected_location");
		*((dcon::state_instance_id*)location_ptr) = dcon::state_instance_id{};
		ptr->impl_on_update(state);
	}
}

void select_player_nation_from_selected_province(sys::state& state) {
	auto owner = state.world.province_get_nation_from_province_ownership(state.map_state.selected_province);
	if(owner) {

		if(command::can_notify_player_picks_nation(state, state.local_player_nation, owner, state.local_player_id)) {
			command::notify_player_picks_nation(state, state.local_player_nation, owner);
		}
	}
}

void select_wargoal_state_from_selected_province(sys::state& state) {
	auto prov = state.map_state.selected_province;
	auto sdef = state.world.province_get_state_from_abstract_state_membership(prov);
	state.state_select(sdef);
}


void select_national_identity_from_selected_province(sys::state& state) {
	auto prov = state.map_state.selected_province;
	state.national_identity_select(prov);
}

void send_selected_province_to_province_window(sys::state& state) {
	if(state.ui_state.province_window) {
		static_cast<ui::province_view_window*>(state.ui_state.province_window)->set_active_province(state, state.map_state.selected_province);
	}
}

void start_dragging(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	state.x_drag_start = x;
	state.y_drag_start = y;
	state.drag_selecting = true;
	window::change_cursor(state, window::cursor_type::drag_select);
}

void stop_dragging(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	state.is_dragging = false;
	if(state.ui_state.drag_target) {
		state.on_drag_finished(x, y, mod);
	}
}

void render_map_generic(sys::state& state) {
	state.map_state.render(state, state.x_size, state.y_size);
}

void ui_rbutton(sys::state& state, sys::key_modifiers mod) {
	state.ui_state.under_mouse->impl_on_rbutton_down(
		state,
		state.ui_state.relative_mouse_location.x,
		state.ui_state.relative_mouse_location.y,
		mod
	);
}
void ui_lbutton(sys::state& state, sys::key_modifiers mod) {
	auto result = state.ui_state.under_mouse->impl_on_lbutton_down(
		state,
		state.ui_state.relative_mouse_location.x,
		state.ui_state.relative_mouse_location.y,
		mod
	);
	if(result != ui::message_result::unseen) {
		state.ui_state.set_focus_target(state, state.ui_state.under_mouse);
	}
	state.ui_state.left_mouse_hold_target = state.ui_state.under_mouse;
}

void on_rbutton_down_map(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	state.map_state.on_rbutton_down(state, x, y, state.x_size, state.y_size, mod);
}

void on_lbutton_down_map(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	state.map_state.on_lbutton_down(state, x, y, state.x_size, state.y_size, mod);
}

void on_lbutton_up_map(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	state.map_state.on_lbutton_up(state, x, y, state.x_size, state.y_size, mod);
}

void handle_rbutton_down_map_interaction(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	auto current_view = get_view(state);
	screen_space::point_ui mouse_pos = {glm::vec2(x, y)};
	auto screen_size = glm::vec2(state.x_size, state.y_size);
	map_space::point_normalized_inverted_y raw_map_pos;
	if(!state.map_state.screen_to_map(mouse_pos, screen_size, current_view, raw_map_pos)) {
		return;
	}
	auto idx = map_space::to_idx(raw_map_pos, (float)state.map_state.map_data.size_x, (float)state.map_state.map_data.size_y);

	if(0 <= idx && size_t(idx) < state.map_state.map_data.province_id_map.size()) {
		sound::play_interface_sound(state, sound::get_random_province_select_sound(state), get_effects_volume(state));
		auto id = province::from_map_id(state.map_state.map_data.province_id_map[idx]);

		if(state.selected_armies.size() > 0 || state.selected_navies.size() > 0) {
			state.current_scene.rbutton_selected_units(state, state.local_player_nation, id, mod);
		} else {
			state.current_scene.rbutton_province(state, state.local_player_nation, id, mod);
		}
	}

	on_rbutton_down_map(state, x, y, mod);
}

void handle_lbutton_down_map_interaction(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	on_lbutton_down_map(state, x, y, mod);
	state.current_scene.on_drag_start(state, x, y, mod);
}

namespace {

// How the current selection came about: through a front's card, or by picking units on the map
bool selected_by_card = false;
bool picked_from_list = false; // a single unit, picked from the list of its army
std::vector<dcon::army_id> known_selection;
int32_t draft_x = 0;
int32_t draft_y = 0;

bool is_fleet_tool(sys::army_group_order order) {
	return order == sys::army_group_order::fleet_patrol || order == sys::army_group_order::fleet_blockade;
}
bool is_front_tool(sys::army_group_order order) {
	return order == sys::army_group_order::front_create || order == sys::army_group_order::front_offensive
		|| order == sys::army_group_order::front_spearhead || order == sys::army_group_order::front_fallback || order == sys::army_group_order::front_invasion
		|| order == sys::army_group_order::front_garrison || is_fleet_tool(order);
}
bool front_tool_active(sys::state& state) {
	return state.current_scene.id == scene_id::in_game_basic && is_front_tool(state.selected_army_group_order);
}
void refresh_fronts(sys::state& state) {
	state.map_state.unhandled_province_selection = true;
	state.game_state_updated.store(true, std::memory_order_release);
}
void drop_front_tool(sys::state& state) {
	state.drawing_front_order = false;
	state.front_draft.clear();
	if(is_front_tool(state.selected_army_group_order))
		state.selected_army_group_order = sys::army_group_order::none;
	refresh_fronts(state);
}
void add_to_draft(sys::state& state, int32_t x, int32_t y) {
	auto p = state.map_state.get_province_under_mouse(state, x, y, state.x_size, state.y_size);
	if(!p || (p.index() >= state.province_definitions.first_sea_province.index() && !is_fleet_tool(state.selected_army_group_order)))
		return;
	if(std::find(state.front_draft.begin(), state.front_draft.end(), p) == state.front_draft.end()) {
		state.front_draft.push_back(p);
		state.map_state.unhandled_province_selection = true;
	}
}

void begin_front_order(sys::state& state, int32_t x, int32_t y) {
	state.ui_state.set_focus_target(state, nullptr);
	state.front_draft.clear();
	state.drawing_front_order = true;
	draft_x = x;
	draft_y = y;
	add_to_draft(state, x, y);
}

// The selected army takes the new line and stays the same army. Units picked on the map that are not a whole army become a new one,
// and with nothing selected every free unit nearby comes along.
dcon::battle_front_id make_front(sys::state& state, std::vector<dcon::province_id> const& provinces, sys::army_group_order tool) {
	bool invasion = tool == sys::army_group_order::front_invasion;
	auto army = state.selected_front;
	std::vector<dcon::army_id> units;
	if(state.selected_marshal == 0)
		units = state.selected_armies;
	if(military::fronts::is_ours(state, army)) {
		auto members = military::fronts::list_armies(state, army);
		if(selected_by_card || units.size() == members.size() || !military::fronts::has_line(state, army)) {
			if(invasion)
				return military::fronts::create_invasion(state, provinces, members, army);
			if(tool == sys::army_group_order::front_garrison) {
				if(!military::fronts::set_garrison(state, army, provinces))
					return dcon::battle_front_id{};
				if(members.empty())
					military::fronts::gather_nearby(state, army);
				return army;
			}
			for(auto p : provinces) {
				if(military::fronts::set_front_line(state, army, p)) {
					if(members.empty())
						military::fronts::gather_nearby(state, army);
					return army;
				}
			}
			return dcon::battle_front_id{};
		}
	}
	if(invasion)
		return military::fronts::create_invasion(state, provinces, units);
	if(tool == sys::army_group_order::front_garrison) {
		if(units.empty() || military::fronts::garrison_preview(state, provinces).empty())
			return dcon::battle_front_id{};
		auto f = military::fronts::create_army(state, units);
		if(f)
			military::fronts::set_garrison(state, f, provinces);
		return f;
	}
	for(auto p : provinces) {
		auto f = military::fronts::create_front(state, p);
		if(!f)
			continue;
		if(units.empty())
			military::fronts::gather_nearby(state, f);
		for(auto a : units)
			military::fronts::add_army(state, f, a);
		return f;
	}
	return dcon::battle_front_id{};
}

// an army that was started and never got units or orders disappears again
void forget_empty_army(sys::state& state, dcon::battle_front_id f) {
	if(military::fronts::is_ours(state, f) && !military::fronts::has_line(state, f) && military::fronts::list_armies(state, f).empty()
			&& military::fronts::recruits_for(state, f).total() == 0)
		military::fronts::delete_front(state, f);
}

void finish_front_order(sys::state& state) {
	if(!state.drawing_front_order)
		return;
	auto provinces = state.front_draft;
	auto tool = state.selected_army_group_order;
	state.drawing_front_order = false;
	state.front_draft.clear();
	bool done = false;
	if(!provinces.empty()) {
		if(is_fleet_tool(tool)) {
			done = tool == sys::army_group_order::fleet_patrol ? military::fleets::set_patrol(state, state.selected_navies, provinces)
				: military::fleets::set_blockade(state, state.selected_navies, provinces);
		} else if(tool == sys::army_group_order::front_create || tool == sys::army_group_order::front_invasion || tool == sys::army_group_order::front_garrison) {
			if(auto f = make_front(state, provinces, tool); f) {
				select_front(state, f);
				done = true;
			}
		} else if(tool == sys::army_group_order::front_fallback) {
			done = state.selected_marshal != 0 ? military::fronts::set_marshal_fallback(state, state.selected_marshal, provinces)
				: military::fronts::set_fallback(state, state.selected_front, provinces);
		} else {
			bool spearhead = tool == sys::army_group_order::front_spearhead;
			done = state.selected_marshal != 0 ? military::fronts::set_marshal_offensive(state, state.selected_marshal, provinces, spearhead)
				: military::fronts::set_offensive(state, state.selected_front, provinces, spearhead);
		}
	}
	if(done) {
		drop_front_tool(state);
		sound::play_effect(state, is_fleet_tool(tool) ? sound::get_navy_move_sound(state) : sound::get_army_move_sound(state), get_effects_volume(state));
	} else { // the tool stays in hand for another try
		sound::play_effect(state, sound::get_error_sound(state), get_effects_volume(state));
		refresh_fronts(state);
	}
}

// Picking units on the map also selects the front they belong to, and letting go of them lets go of the front
void follow_unit_selection(sys::state& state) {
	if(!military::fronts::is_ours(state, state.selected_front))
		state.selected_front = dcon::battle_front_id{};
	if(state.selected_marshal != 0 && military::fronts::fronts_of_marshal(state, state.selected_marshal).empty())
		state.selected_marshal = 0;
	if(is_fleet_tool(state.selected_army_group_order) && !ui::fleet_toolbar_wanted(state)) // the fleets were let go of
		drop_front_tool(state);
	if(state.selected_armies == known_selection)
		return;
	if(selected_by_card && !state.selected_armies.empty()) {
		// armies that were lost or merged do not change what the player has selected
		auto left = known_selection;
		std::erase_if(left, [&](dcon::army_id a) { 
			if(!state.world.army_is_valid(a))
				return true;
			auto f = military::fronts::front_of(state, a);
			return state.selected_marshal != 0 ? military::fronts::marshal_of(state, f) != state.selected_marshal : f != state.selected_front;
		});
		auto now = state.selected_armies;
		auto by_index = [](dcon::army_id a, dcon::army_id b) { return a.index() < b.index(); };
		std::sort(left.begin(), left.end(), by_index);
		std::sort(now.begin(), now.end(), by_index);
		if(now == left) {
			known_selection = state.selected_armies;
			return;
		}
	}
	bool had_units = !known_selection.empty();
	known_selection = state.selected_armies;
	selected_by_card = false;
	picked_from_list = false;
	auto before = state.selected_front;
	if(state.selected_armies.empty()) {
		if(had_units && !front_tool_active(state)) {
			state.selected_front = dcon::battle_front_id{};
			state.selected_marshal = 0;
		}
	} else {
		state.selected_marshal = 0;
		auto common = military::fronts::front_of(state, state.selected_armies[0]);
		for(auto a : state.selected_armies) {
			if(military::fronts::front_of(state, a) != common)
				common = dcon::battle_front_id{};
		}
		state.selected_front = military::fronts::is_ours(state, common) ? common : dcon::battle_front_id{};
	}
	if(before != state.selected_front)
		forget_empty_army(state, before);
	state.map_state.unhandled_province_selection = true;
}

// keys as in HOI4; true if the key was meant for the fronts
bool front_hotkeys(sys::state& state, sys::virtual_key keycode) {
	if(state.ui_state.edit_target_internal)
		return false;
	bool selected = military::fronts::is_ours(state, state.selected_front) || state.selected_marshal != 0;
	if(!state.ui_state.ctrl_held_down && ui::fleet_hotkeys(state, keycode))
		return true;
	if(state.ui_state.ctrl_held_down) {
		if(keycode == sys::virtual_key::H && selected) {
			ui::release_front_units(state);
			return true;
		}
		return false;
	}
	bool with_line = state.selected_marshal != 0 || (selected && military::fronts::has_line(state, state.selected_front) && !military::fronts::is_invasion(state, state.selected_front)
		&& !military::fronts::is_garrison(state, state.selected_front));
	switch(keycode) {
	case sys::virtual_key::Z:
		pick_front_tool(state, sys::army_group_order::front_create);
		return true;
	case sys::virtual_key::X:
		if(with_line)
			pick_front_tool(state, state.ui_state.shift_held_down ? sys::army_group_order::front_spearhead : sys::army_group_order::front_offensive);
		return selected;
	case sys::virtual_key::C:
		if(with_line)
			pick_front_tool(state, sys::army_group_order::front_fallback);
		return selected;
	case sys::virtual_key::V:
		if(selected)
			ui::toggle_front_withdrawal(state);
		return selected;
	case sys::virtual_key::G:
		// with several units picked on the map the key merges them, as ever
		if(state.selected_marshal != 0 || (!selected && state.selected_armies.empty()) || state.ui_state.multi_unit_selection_window->is_visible())
			return false;
		pick_front_tool(state, sys::army_group_order::front_garrison);
		return true;
	case sys::virtual_key::DELETE_KEY:
		if(selected)
			ui::delete_front_orders(state);
		return selected;
	case sys::virtual_key::N:
		// not while a province is open, whose window has its own use for the key
		if(selected || !state.selected_armies.empty() || state.selected_army_group_order == sys::army_group_order::front_create
				|| (state.local_player_nation && state.world.nation_get_is_at_war(state.local_player_nation) && !(state.ui_state.province_window && state.ui_state.province_window->is_visible()))) {
			pick_front_tool(state, sys::army_group_order::front_invasion);
			return true;
		}
		return false;
	case sys::virtual_key::ESCAPE:
		if(front_tool_active(state)) {
			drop_front_tool(state);
			return true;
		}
		if(selected) {
			select_front(state, dcon::battle_front_id{});
			return true;
		}
		return false;
	default:
		return false;
	}
}

} // namespace

void pick_front_tool(sys::state& state, sys::army_group_order tool) {
	state.drawing_front_order = false;
	state.front_draft.clear();
	state.selected_army_group_order = state.selected_army_group_order == tool ? sys::army_group_order::none : tool;
	refresh_fronts(state);
}

void select_marshal(sys::state& state, int32_t marshal) {
	select_front(state, dcon::battle_front_id{});
	state.selected_marshal = marshal;
	for(auto f : military::fronts::fronts_of_marshal(state, marshal)) {
		for(auto a : military::fronts::list_armies(state, f))
			state.selected_armies.push_back(a);
	}
	known_selection = state.selected_armies;
	selected_by_card = true;
	refresh_fronts(state);
}

void select_front(sys::state& state, dcon::battle_front_id f) {
	if(state.selected_front != f)
		forget_empty_army(state, state.selected_front);
	deselect_units(state);
	picked_from_list = false;
	state.selected_marshal = 0;
	state.selected_front = f;
	if(f) {
		state.selected_armies = military::fronts::list_armies(state, f);
		state.map_state.selected_province = dcon::province_id{};
		if(state.ui_state.province_window)
			state.ui_state.province_window->set_visible(state, false);
	}
	known_selection = state.selected_armies;
	selected_by_card = bool(f);
	refresh_fronts(state);
}

void select_unit_of_front(sys::state& state, dcon::army_id a) {
	if(picked_from_list && state.selected_armies.size() == 1 && state.selected_armies[0] == a) { // once more: go and see
		state.map_state.center_map_on_province(state, state.world.army_get_location_from_army_location(a));
		return;
	}
	auto f = military::fronts::front_of(state, a);
	deselect_units(state);
	state.selected_marshal = 0;
	state.selected_front = f;
	state.selected_armies.push_back(a);
	known_selection = state.selected_armies;
	selected_by_card = false;
	picked_from_list = true;
	refresh_fronts(state);
}

bool front_list_open(sys::state& state) {
	return state.current_scene.id == scene_id::in_game_basic && state.selected_marshal == 0 && military::fronts::is_ours(state, state.selected_front) && (selected_by_card || picked_from_list);
}

// units picked on the map, or none, become an army of their own; what it should do is the next click
void start_army(sys::state& state) {
	auto units = selected_by_card ? std::vector<dcon::army_id>{} : state.selected_armies;
	std::erase_if(units, [&](dcon::army_id a) { return military::get_effective_unit_commander(state, a) != state.local_player_nation; });
	drop_front_tool(state);
	if(auto f = military::fronts::create_army(state, units); f) {
		select_front(state, f);
		pick_front_tool(state, sys::army_group_order::front_create);
	}
}

void center_on_front(sys::state& state, dcon::battle_front_id f) {
	auto line = military::fronts::compute_front_line(state, f);
	dcon::province_id p;
	if(military::fronts::is_invasion(state, f))
		p = state.world.battle_front_get_anchor(f);
	else if(military::fronts::is_garrison(state, f))
		p = state.world.battle_front_get_anchor(f);
	else if(!line.empty())
		p = line[line.size() / 2];
	else if(auto units = military::fronts::list_armies(state, f); !units.empty())
		p = state.world.army_get_location_from_army_location(units[0]);
	if(p)
		state.map_state.center_map_on_province(state, p);
}

bool whole_front_selected(sys::state& state) {
	return selected_by_card && (state.selected_front || state.selected_marshal != 0);
}

void front_order_mouse_move(sys::state& state, int32_t x, int32_t y) {
	if(!state.drawing_front_order)
		return;
	// a quick stroke may jump over whole provinces
	auto steps = std::max(1, std::max(std::abs(x - draft_x), std::abs(y - draft_y)) / 4);
	for(int32_t i = 1; i <= steps; ++i)
		add_to_draft(state, draft_x + (x - draft_x) * i / steps, draft_y + (y - draft_y) * i / steps);
	draft_x = x;
	draft_y = y;
}

void on_rbutton_up(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	if(state.drawing_front_order) {
		front_order_mouse_move(state, x, y);
		finish_front_order(state);
	}
}

void highlight_front_orders(sys::state& state, std::vector<uint32_t>& data, dcon::province_id selected_province) {
	highlight_given_province(state, data, selected_province);
	// red channel 0 and alpha set: the map shader tints the province, green = red tint, blue = blue tint, both = yellow
	auto tint = [&](dcon::province_id p, uint32_t color) { data[province::to_map_id(p)] = color; };
	auto shown = military::fronts::fronts_of_marshal(state, state.selected_marshal);
	if(military::fronts::is_ours(state, state.selected_front))
		shown.push_back(state.selected_front);
	for(auto f : shown) {
		auto plan = military::fronts::compute_offensive(state, f, military::fronts::compute_front_line(state, f));
		for(auto p : plan.area)
			tint(p, 0x4000FF00);
		if(military::fronts::is_invasion(state, f))
			tint(state.world.battle_front_get_anchor(f), 0x90FF0000);
		for(auto p : military::fronts::garrison_area(state, f)) // ours blue, lost provinces red
			tint(p, state.world.province_get_nation_from_province_control(p) == state.local_player_nation ? 0x40FF0000 : 0x7000FF00);
	}
	for(auto f : shown) {
		for(auto p : state.world.battle_front_get_offensive_targets(f))
			tint(p, 0x9000FF00);
	}
	if(state.selected_army_group_order == sys::army_group_order::front_garrison) { // whole states
		for(auto p : military::fronts::garrison_preview(state, state.front_draft))
			tint(p, 0x60FFFF00);
	}
	for(auto p : state.front_draft)
		tint(p, 0x90FFFF00);
}

void on_rbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	// Lose focus on text
	state.ui_state.set_focus_target(state, nullptr);

	if(state.iui_state.over_ui) {
		return;
	}

	bool under_mouse_belongs_on_map = belongs_on_map(state, state.ui_state.under_mouse);
	if(front_tool_active(state) && (state.ui_state.under_mouse == nullptr || under_mouse_belongs_on_map)) {
		begin_front_order(state, x, y);
		return;
	}

	//if we clicked on UI element, handle it
	if(state.ui_state.under_mouse != nullptr && !under_mouse_belongs_on_map) {
		ui_rbutton(state, mod);
		return;
	}
	// otherwise, we clicked on the map and need to handle map clicking logic;
	handle_rbutton_down_map_interaction(state, x, y, mod);
}

void on_lbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	// Lose focus on text

	if(state.iui_state.over_ui) {
		return;
	}

	if(front_tool_active(state) && (state.ui_state.under_mouse == nullptr || belongs_on_map(state, state.ui_state.under_mouse))) {
		begin_front_order(state, x, y);
		return;
	}

	if(state.ui_state.under_mouse != nullptr) {
		ui_lbutton(state, mod);
		return;
	}

	state.ui_state.set_focus_target(state, nullptr);
	handle_lbutton_down_map_interaction(state, x, y, mod);
}

void on_lbutton_up_ui_click_hold_and_release(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	auto rel_x = state.ui_state.relative_mouse_location.x;
	auto rel_y = state.ui_state.relative_mouse_location.y;

	bool mouse_over_target = state.ui_state.under_mouse == state.ui_state.left_mouse_hold_target;

	if(!state.current_scene.allow_drag_selection) {
		if(mouse_over_target) {
			state.ui_state.under_mouse->impl_on_lbutton_up(state, rel_x, rel_y, mod, true);
		} else {
			state.ui_state.left_mouse_hold_target->impl_on_lbutton_up(state, rel_x, rel_y, mod, false);
		}
	} else {
		if(mouse_over_target) {
			state.ui_state.left_mouse_hold_target = nullptr;
			state.ui_state.under_mouse->impl_on_lbutton_up(state, rel_x, rel_y, mod, true);
		} else if(!mouse_over_target && !state.drag_selecting) {
			state.ui_state.left_mouse_hold_target->impl_on_lbutton_up(state, rel_x, rel_y, mod, false);
			ui::element_base* temp_hold_target = state.ui_state.left_mouse_hold_target;
			state.ui_state.left_mouse_hold_target = nullptr;
			if(state.ui_state.scrollbar_continuous_movement) {
				Cyto::Any payload = ui::scrollbar_settings{};
				temp_hold_target->impl_set(state, payload);
				state.ui_state.scrollbar_continuous_movement = false;
			}
		}
	}
}
void deselect_armies(sys::state& state) {
	state.selected_armies.clear();
	state.ui_state.pending_shift_selected_armies.clear();
}
void deselect_navies(sys::state& state) {
	state.selected_navies.clear();
	state.ui_state.pending_shift_selected_navies.clear();
}

// Should be called only from the UI thread
void deselect_units(sys::state& state) {
	deselect_armies(state);
	deselect_navies(state);
}

bool province_mid_point_is_in_selection(sys::state& state, int32_t x, int32_t y, dcon::province_id province) {
	auto mid_point = state.world.province_get_mid_point(province);
	auto map_pos = state.map_state.normalize_map_coord(mid_point);
	auto screen_size = glm::vec2{ float(state.x_size), float(state.y_size) };
	screen_space::point_ui screen_pos;
	if(state.map_state.map_to_screen(map_pos, screen_size, state.user_settings.map_is_globe, screen_pos, { 5.f, 5.f })) {
		if(state.x_drag_start <= int32_t(screen_pos.data.x) && int32_t(screen_pos.data.x) <= x
			&& state.y_drag_start <= int32_t(screen_pos.data.y) && int32_t(screen_pos.data.y) <= y) {
			return true;
		}
	}
	return false;
}

bool province_port_is_in_selection(sys::state& state, int32_t x, int32_t y, dcon::province_id province) {
	auto port_to = state.world.province_get_port_to(province);
	auto adj = state.world.get_province_adjacency_by_province_pair(province, port_to);
	if(adj) {
		auto id = adj.index();
		auto& border_idx = state.map_state.map_data.adj_index_to_border_edge[id];
		auto& border = state.map_state.map_data.border_edges[border_idx];
		auto& vertex = state.map_state.map_data.province_border_vertices[border.offset + border.count / 2];

		auto map_x = vertex.position.x;
		auto map_y = vertex.position.y;
		map_space::point_normalized map_pos { vertex.position };
		auto screen_size = glm::vec2{ float(state.x_size), float(state.y_size) };
		screen_space::point_ui screen_pos;
		if(state.map_state.map_to_screen(map_space::inverted_from_normalized(map_pos), screen_size, state.user_settings.map_is_globe, screen_pos, { 5.f, 5.f })) {
			if(state.x_drag_start <= int32_t(screen_pos.data.x)
				&& int32_t(screen_pos.data.x) <= x
				&& state.y_drag_start <= int32_t(screen_pos.data.y)
				&& int32_t(screen_pos.data.y) <= y
			) {
				return true;
			}
		}
	}
	return false;
}

bool army_is_in_selection(sys::state& state, int32_t x, int32_t y, dcon::army_id a) {
	auto province = state.world.army_get_location_from_army_location(a);
	return province_mid_point_is_in_selection(state, x, y, province);
}

bool navy_is_in_selection(sys::state& state, int32_t x, int32_t y, dcon::navy_id n) {
	auto loc = state.world.navy_get_location_from_navy_location(n);
	if(loc.index() >= state.province_definitions.first_sea_province.index()) {
		if(province_mid_point_is_in_selection(state, x, y, loc)) {
			return true;
		}
	} else {
		if(province_port_is_in_selection(state, x, y, loc)) {
			return true;
		}
	}
	return false;
}


bool select_land_units(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	bool selected_anything = false;
	if((int32_t(sys::key_modifiers::modifiers_ctrl) & int32_t(mod)) == 0) {
		for(auto a : state.world.in_army) {
			if(a.is_valid() && !a.get_navy_from_army_transport() && military::get_effective_unit_commander(state, a) == state.local_player_nation) {
				if(army_is_in_selection(state, x, y, a)) {
					state.select(a);
					selected_anything = true;
				}
			}
		}
	}
	return selected_anything;
}
bool select_naval_units(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	bool selected_anything = false;
	for(auto a : state.world.in_navy) {
		if(a.is_valid() && military::get_effective_unit_commander(state, a) == state.local_player_nation) {
			if(navy_is_in_selection(state, x, y, a)) {
				state.select(a);
				selected_anything = true;
			}
		}
	}
	return selected_anything;
}

void select_units(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	// Hide selected province
	if(state.ui_state.province_window) {
		state.ui_state.province_window->set_visible(state, false);
		state.set_selected_province(dcon::province_id{}); //ensure we deselect from map too
	}
	bool selected_army = false;
	bool selected_navy = false;
	if((int32_t(sys::key_modifiers::modifiers_shift) & int32_t(mod)) != 0) {
		// If shift is held down, select either land or naval units depending on which ones are currently selected. If nothing is selected, try select land units then naval units if that fails
		if(!state.selected_armies.empty()) {
			selected_army = select_land_units(state, x, y, mod);
		}
		else if(!state.selected_navies.empty()) {
			selected_navy = select_naval_units(state, x, y, mod);
		}
		else {
			selected_army = select_land_units(state, x, y, mod);
			if(!selected_army) {
				selected_navy = select_naval_units(state, x, y, mod);
			}
		}
	}
	else {
		// otherwise, delect units first, and then try first land units, then naval units
		deselect_units(state);
		selected_army = select_land_units(state, x, y, mod);
		if(!selected_army) {
			selected_navy = select_naval_units(state, x, y, mod);
		}
	}
	if(!state.selected_armies.empty() && !state.selected_navies.empty()) {
		state.selected_navies.clear();
	}
	// Play selection sound effect
	if(selected_army) {
		sound::play_effect(state, sound::get_army_select_sound(state), get_effects_volume(state));
	} else if(selected_navy) {
		sound::play_effect(state, sound::get_navy_select_sound(state), get_effects_volume(state));
	}
	state.game_state_updated.store(true, std::memory_order_release);
}

void handle_drag_stop(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	bool insignificant_movement =
		std::abs(x - state.x_drag_start) <= int32_t(std::ceil(state.x_size * 0.0025))
		&& std::abs(y - state.y_drag_start) <= int32_t(std::ceil(state.x_size * 0.0025));

	state.ui_state.scrollbar_timer = 0;
	if(state.ui_state.under_mouse != nullptr || !state.drag_selecting) {
		state.drag_selecting = false;
		if(state.ui_state.edit_target_internal == nullptr)
			window::change_cursor(state, window::cursor_type::normal);
	} else if(insignificant_movement) {
		// we assume that user wanted to click
		state.drag_selecting = false;
		window::change_cursor(state, window::cursor_type::normal);
		if(state.current_scene.id == scene_id::in_game_basic && (state.selected_front || state.selected_marshal != 0)) { // a click on the bare map lets go of the front
			select_front(state, dcon::battle_front_id{});
		}
		send_selected_province_to_province_window(state);
		state.game_state_updated.store(true, std::memory_order_release);
	} else {
		// stop dragging and select units
		state.drag_selecting = false;
		window::change_cursor(state, window::cursor_type::normal);
		if(x < state.x_drag_start)
			std::swap(x, state.x_drag_start);
		if(y < state.y_drag_start)
			std::swap(y, state.y_drag_start);

		state.current_scene.drag_selection(state, x, y, mod);
	}
}

void on_lbutton_up(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mod) {
	if(state.drawing_front_order) {
		front_order_mouse_move(state, x, y);
		finish_front_order(state);
		return;
	}
	stop_dragging(state, x, y, mod);
	if(state.user_settings.left_mouse_click_hold_and_release && state.ui_state.left_mouse_hold_target) {
		on_lbutton_up_ui_click_hold_and_release(state, x, y, mod);
	}

	on_lbutton_up_map(state, x, y, mod);

	if(!state.ui_state.under_mouse && !state.iui_state.over_ui) {
		state.current_scene.lbutton_up(state);
	}

	// if we were holding some "button" and this scene doesn't allow drag selection, then we can safely return
	if(state.user_settings.left_mouse_click_hold_and_release
		&& state.ui_state.left_mouse_hold_target
		&& !state.current_scene.allow_drag_selection
	) {
		return;
	}

	state.ui_state.scrollbar_timer = 0;
	handle_drag_stop(state, x, y, mod);
}

sys::virtual_key replace_keycodes_map_movement(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod) {
	//Emulating autohotkey
	if(!state.ui_state.edit_target_internal && state.user_settings.wasd_for_map_movement) {
		if(keycode == sys::virtual_key::W)
			return sys::virtual_key::UP;
		else if(keycode == sys::virtual_key::A)
			return sys::virtual_key::LEFT;
		else if(keycode == sys::virtual_key::S)
			return sys::virtual_key::DOWN;
		else if(keycode == sys::virtual_key::D)
			return sys::virtual_key::RIGHT;
	}
	return keycode;
}

sys::virtual_key replace_keycodes_identity(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod) {
	return keycode;
}

sys::virtual_key replace_keycodes(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod) {
	if(keycode == sys::virtual_key::MINUS)
		return sys::virtual_key::SUBTRACT;
	else if(keycode == sys::virtual_key::PLUS)
		return sys::virtual_key::ADD;

	return state.current_scene.keycode_mapping(state, keycode, mod);
}


void nation_picker_hotkeys(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod) {
	if(state.ui_state.nation_picker->impl_on_key_down(state, keycode, mod) != ui::message_result::consumed) {
		if(keycode == sys::virtual_key::ESCAPE) {
			alice_ui::display_at_front<alice_ui::make_main_menu_base>(state);
		} else if(keycode == sys::virtual_key::TAB) {
			state.current_scene.open_chat(state);
		}
		state.map_state.on_key_down(keycode, mod);
	}
}

void state_selector_hotkeys(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod) {
	if(state.ui_state.select_states_legend->impl_on_key_down(state, keycode, mod) != ui::message_result::consumed) {
		state.map_state.on_key_down(keycode, mod);
		if(keycode == sys::virtual_key::ESCAPE) {
			if(state.state_selection) {
				state.state_selection->on_cancel(state);
			}
			switch_scene(state, scene_id::in_game_basic);
			state.ui_state.root->impl_on_update(state);
		}
	}
}

void nation_identity_selector_hotkeys(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod) {
	if(state.ui_state.select_national_identity_root->impl_on_key_down(state, keycode, mod) != ui::message_result::consumed) {
		state.map_state.on_key_down(keycode, mod);
		if(keycode == sys::virtual_key::ESCAPE) {
			if(state.national_identity_selection) {
				state.national_identity_selection->on_cancel(state);
			}
			switch_scene(state, scene_id::in_game_basic);
			state.ui_state.root->impl_on_update(state);
		}
	}
}

void military_screen_on_lbutton_up(sys::state& state) {
	auto selected_group = state.selected_army_group;
	auto selected_province = state.map_state.selected_province;

	switch(state.selected_army_group_order) {
	case sys::army_group_order::none :
		return;
	case sys::army_group_order::designate_port:
		state.toggle_designated_port(selected_group, selected_province);
		return;
	case sys::army_group_order::siege:
		state.toggle_enforce_control_position(selected_group, selected_province);
		return;
	case sys::army_group_order::defend:
		state.toggle_defensive_position(selected_group, selected_province);
		return;
	default:
		break;
	}
}

void military_screen_hotkeys(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod) {
	auto selected_group = state.selected_army_group;
	auto selected_province = state.map_state.selected_province;

	if(state.ui_state.root->impl_on_key_down(state, keycode, mod) != ui::message_result::consumed) {
		if(keycode == sys::virtual_key::ESCAPE) {
			if(state.selected_army_group_order != sys::army_group_order::none) {
				state.selected_army_group_order = sys::army_group_order::none;
			} else {
				if(!selected_group) {
					game_scene::switch_scene(state, scene_id::in_game_basic);
				} else {
					state.deselect_army_group();
				}
			}
		}
	} if(state.map_state.selected_province) {
		if(keycode == sys::virtual_key::Z) {
			//create HQ
			if(!selected_group) {
				state.new_army_group(state.map_state.selected_province);
			}
		} else if(selected_group) {
			if(keycode == sys::virtual_key::X) {
				state.toggle_designated_port(selected_group, selected_province);
			} else if(keycode == sys::virtual_key::V) {
				state.toggle_defensive_position(selected_group, selected_province);
			} else if(keycode == sys::virtual_key::N) {
				switch_scene(state, scene_id::in_game_military_selector);
			}
		}
	}
}

void economy_screen_hotkeys(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod) {
	if(state.ui_state.select_states_legend->impl_on_key_down(state, keycode, mod) != ui::message_result::consumed) {
		state.map_state.on_key_down(keycode, mod);
		if(keycode == sys::virtual_key::ESCAPE) {
			state.iui_state.over_ui = false;
			switch_scene(state, scene_id::in_game_basic);
			state.ui_state.root->impl_on_update(state);
		}
	}
}

void production_screen_hotkeys(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod) {
	if(state.ui_state.select_states_legend->impl_on_key_down(state, keycode, mod) != ui::message_result::consumed) {
		state.map_state.on_key_down(keycode, mod);
		if(keycode == sys::virtual_key::ESCAPE) {
			switch_scene(state, scene_id::in_game_basic);
			state.ui_state.root->impl_on_update(state);
		}
	}
}

void handle_escape_basic(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod) {
	if(state.ui_state.console_window->is_visible()) {
		ui::console_window::show_toggle(state);
	} else if(!state.selected_armies.empty() || !state.selected_navies.empty()) {
		deselect_units(state);
		state.game_state_updated.store(true, std::memory_order::release);
	} else {
		alice_ui::display_at_front<alice_ui::make_main_menu_base>(state);
	}
}

void center_on_capital(sys::state& state, dcon::nation_id nation) {
	if(auto cap = state.world.nation_get_capital(nation); cap) {
		if(state.map_state.get_zoom() < map::zoom_very_close)
			state.map_state.zoom = map::zoom_very_close;
		state.map_state.center_map_on_province(state, cap);
	}
}

void in_game_hotkeys(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod) {
	if(ui::kit_key(state, keycode, mod))
		return;
	if(keycode == sys::virtual_key::ESCAPE && ui::war_overview::close(state))
		return;
	if(keycode == sys::virtual_key::ESCAPE && state.ui_state.topbar_subwindow && state.ui_state.topbar_subwindow->is_visible()) {
		// an open screen closes before any army behind it is let go
		if(state.ui_state.root->impl_on_key_down(state, keycode, mod) != ui::message_result::consumed)
			state.ui_state.topbar_subwindow->set_visible(state, false);
		return;
	}
	if(keycode == sys::virtual_key::F11) {
		ui::toggle_focus_tree(state);
		return;
	}
	if(front_hotkeys(state, keycode))
		return;
	if(state.ui_state.root->impl_on_key_down(state, keycode, mod) != ui::message_result::consumed) {
		uint32_t ctrl_group = 0;
		if(keycode == sys::virtual_key::ESCAPE) {
			handle_escape_basic(state, keycode, mod);
		} else if(keycode == sys::virtual_key::TILDA || keycode == sys::virtual_key::BACK_SLASH) {
			ui::console_window::show_toggle(state);
		} else if(keycode == sys::virtual_key::HOME) {
			center_on_capital(state, state.local_player_nation);
		} else if(keycode == sys::virtual_key::TAB) {
			state.current_scene.open_chat(state);
		} else if(keycode == sys::virtual_key::Z && state.ui_state.ctrl_held_down) {
			// Battleplanner scene hotkey
			switch_scene(state, scene_id::in_game_military);
		} else if(keycode == sys::virtual_key::N && state.ui_state.ctrl_held_down) {
			// Economy scene hotkey
			switch_scene(state, scene_id::in_game_economy_viewer);
		}else if(keycode == sys::virtual_key::M && state.ui_state.ctrl_held_down) {
			switch_scene(state, scene_id::in_game_production_view);
		} else if(keycode == sys::virtual_key::NUMPAD1 || keycode == sys::virtual_key::NUM_1) {
			ctrl_group = 1;
		} else if(keycode == sys::virtual_key::NUMPAD2 || keycode == sys::virtual_key::NUM_2) {
			ctrl_group = 2;
		} else if(keycode == sys::virtual_key::NUMPAD3 || keycode == sys::virtual_key::NUM_3) {
			ctrl_group = 3;
		} else if(keycode == sys::virtual_key::NUMPAD4 || keycode == sys::virtual_key::NUM_4) {
			ctrl_group = 4;
		} else if(keycode == sys::virtual_key::NUMPAD5 || keycode == sys::virtual_key::NUM_5) {
			ctrl_group = 5;
		} else if(keycode == sys::virtual_key::NUMPAD6 || keycode == sys::virtual_key::NUM_6) {
			ctrl_group = 6;
		} else if(keycode == sys::virtual_key::NUMPAD7 || keycode == sys::virtual_key::NUM_7) {
			ctrl_group = 7;
		} else if(keycode == sys::virtual_key::NUMPAD8 || keycode == sys::virtual_key::NUM_8) {
			ctrl_group = 8;
		} else if(keycode == sys::virtual_key::NUMPAD9 || keycode == sys::virtual_key::NUM_9) {
			ctrl_group = 9;
		}
		if(ctrl_group != 0) {
			if(mod == sys::key_modifiers::modifiers_ctrl) {
				for(const auto a : state.selected_armies) {
					auto& v = state.ctrl_armies[ctrl_group];
					auto it = std::find(v.begin(), v.end(), a);
					if(it != v.end()) {
						*it = v.back();
						v.pop_back();
					} else {
						v.push_back(a);
					}
				}
				for(const auto n : state.selected_navies) {
					auto& v = state.ctrl_navies[ctrl_group];
					auto it = std::find(v.begin(), v.end(), n);
					if(it != v.end()) {
						*it = v.back();
						v.pop_back();
					} else {
						v.push_back(n);
					}
				}
				state.game_state_updated.store(true, std::memory_order_release);
			} else { //shift to append
				for(const auto a : state.ctrl_armies[ctrl_group]) {
					state.select(a);
				}
				for(const auto n : state.ctrl_navies[ctrl_group]) {
					state.select(n);
				}
				state.game_state_updated.store(true, std::memory_order_release);
			}
		}

		if(!state.ui_state.topbar_subwindow->is_visible()) {
			state.map_state.on_key_down(keycode, mod);
		}

		if(keycode == sys::virtual_key::LEFT || keycode == sys::virtual_key::RIGHT || keycode == sys::virtual_key::UP || keycode == sys::virtual_key::DOWN) {
			if(state.ui_state.mouse_sensitive_target) {
				state.ui_state.mouse_sensitive_target->set_visible(state, false);
				state.ui_state.mouse_sensitive_target = nullptr;
			}
		}
	}
}

void in_game_hotkeys_key_up(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod) {
	if(sys::is_shift(keycode)) {
		if(!state.ui_state.pending_shift_selected_armies.empty()) {
			state.selected_armies.clear();
			for(auto army : state.ui_state.pending_shift_selected_armies) {
				state.select(army);
			}
			state.ui_state.pending_shift_selected_armies.clear();
		}
		else if(!state.ui_state.pending_shift_selected_navies.empty()) {
			state.selected_navies.clear();
			for(auto navy : state.ui_state.pending_shift_selected_navies) {
				state.select(navy);
			}
			state.ui_state.pending_shift_selected_navies.clear();
		}
	}
}

void do_nothing_hotkeys(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod) {
	return;
}


void on_key_down(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod) {
	if(state.ui_state.edit_target_internal && keycode != sys::virtual_key::ESCAPE) {
		state.ui_state.edit_target_internal->impl_on_key_down(state, keycode, mod);
	} else {
		keycode = replace_keycodes(state, keycode, mod);
		state.current_scene.handle_hotkeys_key_down(state, keycode, mod);
	}
}

void on_key_up(sys::state& state, sys::virtual_key keycode, sys::key_modifiers mod) {
	state.map_state.on_key_up(keycode, mod);
	// No need for on_key_up for regular up elements for now. If it becomes nessecary, add it here and in the base ui classes
	keycode = replace_keycodes(state, keycode, mod);
	state.current_scene.handle_hotkeys_key_up(state, keycode, mod);
	
}

void console_log_other(sys::state& state, std::string_view message) {
	auto msg = std::string(message);
	auto dt = state.current_date.to_ymd(state.start_date);
	auto dtstr = std::to_string(dt.year) + "." + std::to_string(dt.month) + "." + std::to_string(dt.day);
	msg = "" + std::string(state.network_state.nickname.to_string_view()) + "|" + dtstr + "| " + msg;
#ifndef NDEBUG
#ifdef _WIN32
	OutputDebugStringA(msg.c_str());
	OutputDebugStringA("\n");
#else
	std::clog << msg + "\n";
#endif
#else
	state.push_log_message(std::move(msg));
#endif
}


void render_units(sys::state& state) {
	if(state.ui_state.units_root) {
		state.ui_state.units_root->impl_render(state, 0, 0);
	}
	if(state.ui_state.colonization_icons_root) {
		state.ui_state.colonization_icons_root->impl_render(state, 0, 0);
	}

	auto counter = (static_cast<ui::unit_counter_window*>(state.ui_state.unit_counter_box.get()));
	counter->impl_render(state, 0, 0);
	if(state.ui_state.battle_bubbles)
		state.ui_state.battle_bubbles->impl_render(state, 0, 0);
}

void render_units_info_box(sys::state& state) {
	if(state.ui_state.unit_details_box && state.ui_state.unit_details_box->is_visible()) {
		state.ui_state.unit_details_box->impl_render(state, state.ui_state.unit_details_box->base_data.position.x, state.ui_state.unit_details_box->base_data.position.y);
	}
}

void render_ui_military(sys::state& state) {
	render_units(state);
}

void render_ui_selection_screen(sys::state& state) {
	render_units(state);
	render_units_info_box(state);
}

void render_ui_ingame(sys::state& state) {
	state.iui_state.frame_start(state);
	if(state.ui_state.tl_chat_list) {
		state.ui_state.root->move_child_to_back(state.ui_state.tl_chat_list);
	}
	bool show_units = state.map_state.get_zoom() > map::zoom_close;
	if(show_units || state.map_state.get_zoom() > ui::battle_bubble_cutoff) {
		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glUseProgram(state.open_gl.ui_shader_program);
		glUniform1i(state.open_gl.ui_shader_texture_sampler_uniform, 0);
		glUniform1i(state.open_gl.ui_shader_secondary_texture_sampler_uniform, 1);
		glUniform1f(state.open_gl.ui_shader_screen_width_uniform, float(state.x_size) / state.user_settings.ui_scale);
		glUniform1f(state.open_gl.ui_shader_screen_height_uniform, float(state.y_size) / state.user_settings.ui_scale);
		glUniform1f(state.open_gl.ui_shader_gamma_uniform, state.user_settings.gamma);
		glViewport(0, 0, state.x_size, state.y_size);
		glDepthRange(-1.0f, 1.0f);

		iui::rect label_rect{ 0.f, 0.f, state.iui_state.map_label.w * 2.f, state.iui_state.map_label.h * 1.5f };
		iui::rect label_text_rect = label_rect;
		iui::shrink(label_text_rect, 2.f);
		auto screen_size = glm::vec2(state.x_size, state.y_size) / state.user_settings.ui_scale;

		if(show_units && state.map_state.active_map_mode == map_mode::mode::admin) {
			state.world.for_each_nation([&](auto nid) {
				auto capital = state.world.nation_get_capital(nid);
				auto& midpoint = state.world.province_get_mid_point(capital);
				auto map_pos = state.map_state.normalize_map_coord(midpoint);
				screen_space::point_ui screen_pos{};
				if(!state.map_state.map_to_screen(map_pos, screen_size, state.user_settings.map_is_globe, screen_pos, { 200.f, 200.f })) {
					return;
				}
				screen_pos.data.y += 40.f;
				iui::move_to(
					label_rect,
					screen_pos.data.x - label_rect.w / 2.f, screen_pos.data.y - label_rect.h / 2.f
				);
				iui::move_to(
					label_text_rect,
					screen_pos.data.x - label_text_rect.w / 2.f, screen_pos.data.y - label_text_rect.h / 2.f + 2.f
				);
				state.iui_state.panel_textured(state, label_rect, state.iui_state.map_label.texture_handle);
				state.iui_state.localized_string(
					state, capital.id.index(),
					label_text_rect,
					text::produce_simple_string(state, state.world.province_get_name(capital))
				);
			});

			state.world.for_each_administration([&](auto aid) {
				auto capital = state.world.administration_get_capital(aid);
				auto& midpoint = state.world.province_get_mid_point(capital);
				auto map_pos = state.map_state.normalize_map_coord(midpoint);
				screen_space::point_ui screen_pos{};
				if(!state.map_state.map_to_screen(map_pos, screen_size, state.user_settings.map_is_globe, screen_pos, { 200.f, 200.f })) {
					return;
				}
				screen_pos.data.y += 40.f;
				iui::move_to(
					label_rect,
					screen_pos.data.x - label_rect.w / 2.f, screen_pos.data.y - label_rect.h / 2.f
				);
				iui::move_to(
					label_text_rect,
					screen_pos.data.x - label_text_rect.w / 2.f, screen_pos.data.y - label_text_rect.h / 2.f + 2.f
				);
				state.iui_state.panel_textured(state, label_rect, state.iui_state.map_label.texture_handle);
				state.iui_state.localized_string(
					state, capital.id.index(),
					label_text_rect,
					text::produce_simple_string(state, state.world.province_get_name(capital))
				);
			});
		}

		if(!state.ui_state.ctrl_held_down) {
			if(state.ui_state.rgos_root
			&& (state.map_state.active_map_mode == map_mode::mode::rgo_output
			|| state.map_state.active_map_mode == map_mode::mode::infrastructure
			|| state.map_state.active_map_mode == map_mode::mode::naval)) {
				if(show_units)
					state.ui_state.rgos_root->impl_render(state, 0, 0);
			} else if(show_units) {
				render_units(state);
				render_units_info_box(state);
			} else if(state.ui_state.battle_bubbles) {
				state.ui_state.battle_bubbles->impl_render(state, 0, 0);
			}
		} else if(state.map_state.get_zoom() >= ui::big_counter_cutoff && state.ui_state.province_details_root) {
			state.ui_state.province_details_root->impl_render(state, 0, 0);
		}
	}

	state.iui_state.frame_end();
}

void render_unitless_ui_ingame(sys::state& state) {
	if(state.ui_state.tl_chat_list) {
		state.ui_state.root->move_child_to_back(state.ui_state.tl_chat_list);
	}
	if(state.map_state.get_zoom() > map::zoom_close) {
		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glUseProgram(state.open_gl.ui_shader_program);
		glUniform1i(state.open_gl.ui_shader_texture_sampler_uniform, 0);
		glUniform1i(state.open_gl.ui_shader_secondary_texture_sampler_uniform, 1);
		glUniform1f(state.open_gl.ui_shader_screen_width_uniform, float(state.x_size) / state.user_settings.ui_scale);
		glUniform1f(state.open_gl.ui_shader_screen_height_uniform, float(state.y_size) / state.user_settings.ui_scale);
		glUniform1f(state.open_gl.ui_shader_gamma_uniform, state.user_settings.gamma);
		glViewport(0, 0, state.x_size, state.y_size);
		glDepthRange(-1.0f, 1.0f);

		auto screen_size = glm::vec2(state.x_size, state.y_size) / state.user_settings.ui_scale;

		if(state.ui_state.ctrl_held_down && (state.map_state.get_zoom() >= ui::big_counter_cutoff && state.ui_state.province_details_root)) {
			state.ui_state.province_details_root->impl_render(state, 0, 0);
		}
	}
}

ui::mouse_probe recalculate_mouse_probe_identity(sys::state& state, ui::mouse_probe mouse_probe, ui::mouse_probe tooltip_probe) {
	return mouse_probe;
}

ui::mouse_probe recalculate_mouse_probe_units_details(sys::state& state, ui::mouse_probe mouse_probe, ui::mouse_probe tooltip_probe) {
	float scaled_mouse_x = state.mouse_x_position / state.user_settings.ui_scale;
	float scaled_mouse_y = state.mouse_y_position / state.user_settings.ui_scale;
	float pos_x = state.ui_state.unit_details_box->base_data.position.x;
	float pos_y = state.ui_state.unit_details_box->base_data.position.y;

	return state.ui_state.unit_details_box->impl_probe_mouse(
			state,
			int32_t(scaled_mouse_x - pos_x),
			int32_t(scaled_mouse_y - pos_y),
			ui::mouse_probe_type::click
	);
}

ui::mouse_probe probe_battle_bubbles(sys::state& state, ui::mouse_probe_type type) {
	if(!state.ui_state.battle_bubbles)
		return ui::mouse_probe{ nullptr, ui::xy_pair{} };
	return state.ui_state.battle_bubbles->impl_probe_mouse(state, int32_t(state.mouse_x_position / state.user_settings.ui_scale),
		int32_t(state.mouse_y_position / state.user_settings.ui_scale), type);
}

ui::mouse_probe recalculate_mouse_probe_units(sys::state& state, ui::mouse_probe mouse_probe, ui::mouse_probe tooltip_probe) {
	float scaled_mouse_x = state.mouse_x_position / state.user_settings.ui_scale;
	float scaled_mouse_y = state.mouse_y_position / state.user_settings.ui_scale;

	if(!mouse_probe.under_mouse) {
		mouse_probe = probe_battle_bubbles(state, ui::mouse_probe_type::click);
	}
	if(!mouse_probe.under_mouse) {
		mouse_probe =  state.ui_state.unit_counter_box->impl_probe_mouse(
				state,
				int32_t(scaled_mouse_x),
				int32_t(scaled_mouse_y),
				ui::mouse_probe_type::click
		);
	}

	if(!mouse_probe.under_mouse && state.ui_state.units_root) {
		mouse_probe =  state.ui_state.units_root->impl_probe_mouse(
			state,
			int32_t(scaled_mouse_x),
			int32_t(scaled_mouse_y),
			ui::mouse_probe_type::click
		);
	}

	return mouse_probe;
}

ui::mouse_probe recalculate_mouse_probe_units_and_details(sys::state& state, ui::mouse_probe mouse_probe, ui::mouse_probe tooltip_probe) {
	if(state.ui_state.unit_details_box && state.ui_state.unit_details_box->is_visible()) {
		mouse_probe = recalculate_mouse_probe_units_details(state, mouse_probe, tooltip_probe);
	}
	if(!mouse_probe.under_mouse) {
		mouse_probe = recalculate_mouse_probe_units(state, mouse_probe, tooltip_probe);
	}

	return mouse_probe;
}

ui::mouse_probe recalculate_mouse_probe_unitless(sys::state& state, ui::mouse_probe mouse_probe, ui::mouse_probe tooltip_probe) {
	return mouse_probe;
}

ui::mouse_probe recalculate_mouse_probe_basic(sys::state& state, ui::mouse_probe mouse_probe, ui::mouse_probe tooltip_probe) {
	if(!state.ui_state.units_root || state.ui_state.ctrl_held_down) {
		return mouse_probe;
	}
	if(state.map_state.active_map_mode == map_mode::mode::rgo_output
	|| state.map_state.active_map_mode == map_mode::mode::infrastructure
	|| state.map_state.active_map_mode == map_mode::mode::naval) {
		// RGO doesn't need clicks... yet
		return mouse_probe;
	}
	if(state.map_state.get_zoom() <= map::zoom_close)
		return probe_battle_bubbles(state, ui::mouse_probe_type::click);
	return recalculate_mouse_probe_units_and_details(state, mouse_probe, tooltip_probe);
}

ui::mouse_probe recalculate_mouse_probe_military(sys::state& state, ui::mouse_probe mouse_probe, ui::mouse_probe tooltip_probe) {
	if(!state.ui_state.military_root) {
		return mouse_probe;
	}

	float scaled_mouse_x = state.mouse_x_position / state.user_settings.ui_scale;
	float scaled_mouse_y = state.mouse_y_position / state.user_settings.ui_scale;

	return state.ui_state.military_root->impl_probe_mouse(
		state,
		int32_t(scaled_mouse_x),
		int32_t(scaled_mouse_y),
		ui::mouse_probe_type::click
	);
}

ui::mouse_probe recalculate_tooltip_probe_unitless(sys::state& state, ui::mouse_probe mouse_probe, ui::mouse_probe tooltip_probe) {
	return tooltip_probe;
}


ui::mouse_probe recalculate_tooltip_probe_units_and_details(sys::state& state, ui::mouse_probe mouse_probe, ui::mouse_probe tooltip_probe) {
	float scaled_mouse_x = state.mouse_x_position / state.user_settings.ui_scale;
	float scaled_mouse_y = state.mouse_y_position / state.user_settings.ui_scale;
	
	if(state.ui_state.unit_details_box && state.ui_state.unit_details_box->is_visible()) {
		float pos_x = state.ui_state.unit_details_box->base_data.position.x;
		float pos_y = state.ui_state.unit_details_box->base_data.position.y;

		tooltip_probe = state.ui_state.unit_details_box->impl_probe_mouse(state,
			int32_t(scaled_mouse_x - pos_x),
			int32_t(scaled_mouse_y - pos_y),
			ui::mouse_probe_type::tooltip);
	}
	if(!tooltip_probe.under_mouse) {
		tooltip_probe = probe_battle_bubbles(state, ui::mouse_probe_type::tooltip);
	}
	if(!tooltip_probe.under_mouse) {
		tooltip_probe = state.ui_state.units_root->impl_probe_mouse(
			state,
			int32_t(scaled_mouse_x),
			int32_t(scaled_mouse_y),
			ui::mouse_probe_type::tooltip);
	}
	if(!tooltip_probe.under_mouse) {
		auto counter = (static_cast<ui::unit_counter_window*>(state.ui_state.unit_counter_box.get()));
		tooltip_probe = counter->impl_probe_mouse(
			state,
			int32_t(scaled_mouse_x),
			int32_t(scaled_mouse_y),
			ui::mouse_probe_type::tooltip);
		if(tooltip_probe.under_mouse) {
			return tooltip_probe;
		}
	}

	return tooltip_probe;
}

ui::mouse_probe recalculate_tooltip_probe_basic(sys::state& state, ui::mouse_probe mouse_probe, ui::mouse_probe tooltip_probe) {
	if(!state.ui_state.units_root || state.ui_state.ctrl_held_down) {
		return tooltip_probe;
	}
	if(state.map_state.active_map_mode == map_mode::mode::rgo_output
	|| state.map_state.active_map_mode == map_mode::mode::infrastructure
	|| state.map_state.active_map_mode == map_mode::mode::naval) {
		// RGO doesn't need clicks... yet
		return tooltip_probe;
	}
	if(tooltip_probe.under_mouse) {
		return tooltip_probe;
	}
	if(state.map_state.get_zoom() <= map::zoom_close)
		return probe_battle_bubbles(state, ui::mouse_probe_type::tooltip);
	return recalculate_tooltip_probe_units_and_details(state, mouse_probe, tooltip_probe);
}

void clean_up_selected_armies_and_navies(sys::state& state) {
	// Allow player to select single enemy army or enemy navy to view them
	if(state.selected_armies.size() == 1) {
		if(!state.world.army_is_valid(state.selected_armies[0])) {
			deselect_armies(state);
		}
	} else if(state.selected_navies.size() == 1) {
		if(!state.world.navy_is_valid(state.selected_navies[0])) {
			deselect_navies(state);
		}
	} else {
		for(auto i = state.selected_armies.size(); i-- > 0; ) {
			if(!state.world.army_is_valid(state.selected_armies[i]) || military::get_effective_unit_commander(state, state.selected_armies[i]) != state.local_player_nation) {
				state.selected_armies[i] = state.selected_armies.back();
				state.selected_armies.pop_back();
			}
		}
		for(auto i = state.ui_state.pending_shift_selected_armies.size(); i-- > 0; ) {
			if(!state.world.army_is_valid(state.ui_state.pending_shift_selected_armies[i]) || military::get_effective_unit_commander(state, state.ui_state.pending_shift_selected_armies[i]) != state.local_player_nation) {
				state.ui_state.pending_shift_selected_armies[i] = state.ui_state.pending_shift_selected_armies.back();
				state.ui_state.pending_shift_selected_armies.pop_back();
			}
		}
		for(auto i = state.selected_navies.size(); i-- > 0; ) {
			if(!state.world.navy_is_valid(state.selected_navies[i]) || military::get_effective_unit_commander(state, state.selected_navies[i]) != state.local_player_nation) {
				state.selected_navies[i] = state.selected_navies.back();
				state.selected_navies.pop_back();
			}
		}
		for(auto i = state.ui_state.pending_shift_selected_navies.size(); i-- > 0; ) {
			if(!state.world.navy_is_valid(state.ui_state.pending_shift_selected_navies[i]) || military::get_effective_unit_commander(state, state.ui_state.pending_shift_selected_navies[i]) != state.local_player_nation) {
				state.ui_state.pending_shift_selected_navies[i] = state.ui_state.pending_shift_selected_navies.back();
				state.ui_state.pending_shift_selected_navies.pop_back();
			}
		}
	}
}

void clean_up_basic_game_scene(sys::state& state) {
	if(state.ui_state.change_leader_window && state.ui_state.change_leader_window->is_visible()) {
		ui::leader_selection_window* win = static_cast<ui::leader_selection_window*>(state.ui_state.change_leader_window);
		if(state.ui_state.military_subwindow->is_visible() == false
			&& std::find(state.selected_armies.begin(), state.selected_armies.end(), win->a) == state.selected_armies.end()
			&& std::find(state.selected_navies.begin(), state.selected_navies.end(), win->v) == state.selected_navies.end()
		) {
			state.ui_state.change_leader_window->set_visible(state, false);
		}
	}
	clean_up_selected_armies_and_navies(state);
	// clear up control groups too
	for(auto& v : state.ctrl_armies) {
		for(auto i = v.size(); i-- > 0; ) {
			if(!state.world.army_is_valid(v[i]) || state.world.army_get_controller_from_army_control(v[i]) != state.local_player_nation) {
				v[i] = v.back();
				v.pop_back();
			}
		}
	}
	for(auto& v : state.ctrl_navies) {
		for(auto i = v.size(); i-- > 0; ) {
			if(!state.world.navy_is_valid(v[i]) || state.world.navy_get_controller_from_navy_control(v[i]) != state.local_player_nation) {
				v[i] = v.back();
				v.pop_back();
			}
		}
	}
}

void update_army_group_selection_ui(sys::state& state) {
	state.ui_state.army_group_window_land->set_visible(state, bool(state.selected_army_group));
}

void update_unit_selection_ui(sys::state& state) {
	// Change window visibility and pass unit ids down.
	if(state.current_scene.id == scene_id::in_game_basic && selected_by_card) { // a front selected through its card is run from the front bar
		state.ui_state.multi_unit_selection_window->set_visible(state, false);
		state.ui_state.army_status_window->set_visible(state, false);
		state.ui_state.navy_status_window->set_visible(state, false);
		return;
	}
	if(state.selected_armies.size() + state.selected_navies.size() > 1) {
		state.ui_state.multi_unit_selection_window->set_visible(state, true);
		state.ui_state.army_status_window->set_visible(state, false);
		state.ui_state.navy_status_window->set_visible(state, false);
	} else if(state.selected_armies.size() == 1) {
		state.ui_state.multi_unit_selection_window->set_visible(state, false);
		if(state.ui_state.army_status_window->is_visible() && state.ui_state.army_status_window->unit_id != state.selected_armies[0]) {
			state.ui_state.army_status_window->unit_id = state.selected_armies[0];
			state.ui_state.army_status_window->impl_on_update(state);
		} else {
			state.ui_state.army_status_window->unit_id = state.selected_armies[0];
			state.ui_state.army_status_window->set_visible(state, true);
		}
		state.ui_state.navy_status_window->set_visible(state, false);
	} else if(state.selected_navies.size() == 1) {
		state.ui_state.multi_unit_selection_window->set_visible(state, false);
		state.ui_state.army_status_window->set_visible(state, false);
		if(state.ui_state.navy_status_window->is_visible() && state.ui_state.navy_status_window->unit_id != state.selected_navies[0]) {
			state.ui_state.navy_status_window->unit_id = state.selected_navies[0];
			state.ui_state.navy_status_window->impl_on_update(state);
		} else {
			state.ui_state.navy_status_window->unit_id = state.selected_navies[0];
			state.ui_state.navy_status_window->set_visible(state, true);
		}
	} else {
		state.ui_state.multi_unit_selection_window->set_visible(state, false);
		state.ui_state.army_status_window->set_visible(state, false);
		state.ui_state.navy_status_window->set_visible(state, false);
	}
}

void update_ui_unit_details(sys::state& state) {
	if(state.ui_state.unit_details_box && state.ui_state.unit_details_box->is_visible()) {
		state.ui_state.unit_details_box->impl_on_update(state);
	}
	if(state.ui_state.units_root) {
		state.ui_state.units_root->impl_on_update(state);
		state.ui_state.colonization_icons_root->impl_on_update(state);
		state.ui_state.unit_counter_box->impl_on_update(state);
	}
	if(state.ui_state.battle_bubbles)
		state.ui_state.battle_bubbles->impl_on_update(state);
}

void update_ui_state_basic(sys::state& state) {
	map_mode::update_map_mode(state);
	ui::close_expired_event_windows(state);
	if(state.ui_state.rgos_root) {
		state.ui_state.rgos_root->impl_on_update(state);
	}
	update_ui_unit_details(state);
	
	if(state.ui_state.ctrl_held_down && state.map_state.get_zoom() >= ui::big_counter_cutoff && state.ui_state.province_details_root) {
		state.ui_state.province_details_root->impl_on_update(state);
	}	
}

void update_basic_game_scene(sys::state& state) {
	if(state.ui_state.army_combat_window && state.ui_state.army_combat_window->is_visible()) {
		ui::land_combat_window* win = static_cast<ui::land_combat_window*>(state.ui_state.army_combat_window);
		if(win->battle && !state.world.land_battle_is_valid(win->battle)) {
			state.ui_state.army_combat_window->set_visible(state, false);
		}
	}
	follow_unit_selection(state);
	update_unit_selection_ui(state);
	state.map_state.map_data.update_borders(state);
	if(state.selected_front || state.selected_marshal != 0)
		state.map_state.unhandled_province_selection = true; // the line moves by itself
}

void update_military_game_scene(sys::state& state) {
	update_army_group_selection_ui(state);
	state.map_state.map_data.update_borders(state);
}

void update_add_units_game_scene(sys::state& state) {
	update_unit_selection_ui(state);
	state.map_state.map_data.update_borders(state);
}

void generic_map_scene_update(sys::state& state) {
	state.map_state.map_data.update_borders(state);
}

void economy_scene_update(sys::state& state) {
	ui::close_expired_event_windows(state);
	economy_viewer::update(state);
}

void open_chat_during_game(sys::state& state) {
	ui::open_chat_during_game(state);
}
void open_chat_before_game(sys::state& state) {
	ui::open_chat_before_game(state);
}

void highlight_player_nation(sys::state& state, std::vector<uint32_t>& data, dcon::province_id selected_province) {
	for(const auto pc : state.world.nation_get_province_ownership_as_nation(state.local_player_nation)) {
		data[province::to_map_id(pc.get_province())] = 0x2B2B2B2B;
	}
}

void highlight_given_province(sys::state& state, std::vector<uint32_t>& data, dcon::province_id selected_province) {
	if(selected_province) {
		data[province::to_map_id(selected_province)] = 0x2B2B2B2B;
	}
}

void highlight_given_state(sys::state& state, std::vector<uint32_t>& data, dcon::province_id selected_province) {
	if(selected_province) {
		if(auto si = state.world.province_get_state_membership(selected_province); si) {
			province::for_each_province_in_state_instance(state, si, [&](dcon::province_id p) {
				data[province::to_map_id(p)] = 0x2B2B2B2B;
			});
		}
	}
}

void highlight_defensive_positions(sys::state& state, std::vector<uint32_t>& data, dcon::province_id selected_province) {
	if(state.selected_army_group) {

		for(auto position :	state.world.automated_army_group_get_provinces_defend(state.selected_army_group)) {
			data[province::to_map_id(position)] = 0x2B2B2B2B;
		}

		for(auto position : state.world.automated_army_group_get_provinces_ferry_origin(state.selected_army_group)) {
			data[province::to_map_id(position)] = 0x2B2B2B2B;
		}

		for(auto position : state.world.automated_army_group_get_provinces_enforce_control(state.selected_army_group)) {
			data[province::to_map_id(position)] = 0x2B2B2B2B;
		}
	}
}

ui::element_base* root_end_screen(sys::state& state){
	return state.ui_state.end_screen.get();
}

ui::element_base* root_pick_nation(sys::state& state) {
	return state.ui_state.nation_picker.get();
}

ui::element_base* root_game_basic(sys::state& state) {
	return state.ui_state.root.get();
}

ui::element_base* root_game_battleplanner(sys::state& state) {
	return state.ui_state.military_root.get();
}

ui::element_base* root_game_battleplanner_add_army(sys::state& state) {
	return state.ui_state.army_group_selector_root.get();
}

ui::element_base* root_game_battleplanner_unit_selection(sys::state& state) {
	return state.ui_state.army_group_selector_root.get();
}

ui::element_base* root_game_economy_viewer(sys::state& state) {
	return state.ui_state.economy_viewer_root.get();
}

ui::element_base* root_game_wargoal_state_selection(sys::state& state) {
	return state.ui_state.select_states_legend.get();
}

ui::element_base* root_game_national_identity_selection(sys::state& state) {
	return state.ui_state.select_national_identity_root.get();
}

}
