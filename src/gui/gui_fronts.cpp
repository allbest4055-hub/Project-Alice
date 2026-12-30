#include "gui_fronts.hpp"

#include "fronts.hpp"
#include "gui_listbox_templates.hpp"
#include "gui_templates.hpp"
#include "system_state.hpp"
#include "text.hpp"

namespace ui {

namespace {

bool front_selected(sys::state& state) {
	return state.selected_front && state.world.battle_front_is_valid(state.selected_front);
}

void refresh(sys::state& state) {
	state.map_state.unhandled_province_selection = true;
	state.game_state_updated.store(true, std::memory_order_release);
}

std::string_view stance_key(uint8_t s) {
	switch(military::fronts::stance(s)) {
	case military::fronts::stance::hold: return "alice_front_stance_hold";
	case military::fronts::stance::cautious: return "alice_front_stance_cautious";
	case military::fronts::stance::balanced: return "alice_front_stance_balanced";
	default: return "alice_front_stance_aggressive";
	}
}

// a button that only explains itself
class front_button_base : public button_element_base {
public:
	virtual std::string_view explanation() noexcept = 0;
	tooltip_behavior has_tooltip(sys::state& state) noexcept override {
		return tooltip_behavior::tooltip;
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		text::add_line(state, contents, explanation());
	}
};

// buttons that change what the next click on the map does
template<sys::army_group_order order>
class front_order_button : public front_button_base {
public:
	std::string_view explanation() noexcept override {
		if constexpr(order == sys::army_group_order::front_create)
			return "alice_front_new_tt";
		else if constexpr(order == sys::army_group_order::front_offensive)
			return "alice_front_offensive_tt";
		else
			return "alice_front_fallback_tt";
	}
	static constexpr std::string_view label_key() {
		if constexpr(order == sys::army_group_order::front_create)
			return "alice_front_new";
		else if constexpr(order == sys::army_group_order::front_offensive)
			return "alice_front_offensive";
		else
			return "alice_front_fallback";
	}
	void button_action(sys::state& state) noexcept override {
		state.selected_army_group_order = state.selected_army_group_order == order ? sys::army_group_order::none : order;
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = order != sys::army_group_order::front_create && !front_selected(state);
		auto label = text::produce_simple_string(state, label_key());
		if(state.selected_army_group_order == order)
			label = "> " + label + " <";
		set_button_text(state, label);
	}
};

class front_delete_button : public front_button_base {
public:
	std::string_view explanation() noexcept override { return "alice_front_delete_tt"; }
	void button_action(sys::state& state) noexcept override {
		military::fronts::delete_front(state, state.selected_front);
		state.selected_front = dcon::battle_front_id{};
		state.selected_army_group_order = sys::army_group_order::none;
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override { disabled = !front_selected(state); }
};

class front_add_armies_button : public front_button_base {
public:
	std::string_view explanation() noexcept override { return "alice_front_add_tt"; }
	void button_action(sys::state& state) noexcept override {
		if(state.selected_armies.empty()) {
			military::fronts::gather_nearby(state, state.selected_front);
		} else {
			for(auto a : state.selected_armies)
				military::fronts::add_army(state, state.selected_front, a);
			state.selected_armies.clear();
		}
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override { disabled = !front_selected(state); }
};

class front_remove_armies_button : public front_button_base {
public:
	std::string_view explanation() noexcept override { return "alice_front_remove_tt"; }
	void button_action(sys::state& state) noexcept override {
		military::fronts::remove_all_armies(state, state.selected_front);
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override { disabled = !front_selected(state); }
};

class front_stance_button : public front_button_base {
public:
	std::string_view explanation() noexcept override { return "alice_front_stance_tt"; }
	void button_action(sys::state& state) noexcept override {
		military::fronts::cycle_stance(state, state.selected_front);
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = !front_selected(state);
		set_button_text(state, text::produce_simple_string(state,
			disabled ? std::string_view("alice_front_stance_balanced") : stance_key(state.world.battle_front_get_stance(state.selected_front))));
	}
};

class front_execute_button : public front_button_base {
public:
	std::string_view explanation() noexcept override { return "alice_front_execute_tt"; }
	void button_action(sys::state& state) noexcept override {
		military::fronts::toggle_execute(state, state.selected_front);
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = !front_selected(state);
		bool running = !disabled && state.world.battle_front_get_executing(state.selected_front);
		set_button_text(state, text::produce_simple_string(state, running ? "alice_front_halt" : "alice_front_execute"));
	}
};

class front_fall_back_button : public front_button_base {
public:
	std::string_view explanation() noexcept override { return "alice_front_fall_back_tt"; }
	void button_action(sys::state& state) noexcept override {
		military::fronts::toggle_fall_back(state, state.selected_front);
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = !front_selected(state) || state.world.battle_front_get_fallback_line(state.selected_front).size() == 0;
		bool running = !disabled && state.world.battle_front_get_falling_back(state.selected_front);
		set_button_text(state, text::produce_simple_string(state, running ? "alice_front_return" : "alice_front_fall_back"));
	}
};

class front_entry_button : public button_element_base {
public:
	void button_action(sys::state& state) noexcept override {
		auto f = retrieve<dcon::battle_front_id>(state, parent);
		state.selected_front = state.selected_front == f ? dcon::battle_front_id{} : f;
		state.selected_army_group_order = sys::army_group_order::none;
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		frame = state.selected_front == retrieve<dcon::battle_front_id>(state, parent) ? 1 : 0;
	}
	tooltip_behavior has_tooltip(sys::state& state) noexcept override { return tooltip_behavior::variable_tooltip; }
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		auto f = retrieve<dcon::battle_front_id>(state, parent);
		auto s = military::fronts::summarize(state, f);
		text::add_line(state, contents, "alice_front_info_strength", text::variable_type::x, text::fp_one_place{ s.own_strength }, text::variable_type::y, text::fp_one_place{ s.enemy_strength });
		text::add_line(state, contents, "alice_front_info_battles", text::variable_type::x, int64_t(s.armies_in_battle));
		text::add_line(state, contents, "alice_front_info_planning", text::variable_type::x, text::fp_percentage{ s.average_planning });
		if(s.line_length == 0)
			text::add_line(state, contents, "alice_front_info_no_border");
	}
};

class front_entry_name : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		auto f = retrieve<dcon::battle_front_id>(state, parent);
		if(!f || !state.world.battle_front_is_valid(f))
			return;
		set_text(state, text::get_name_as_string(state, state.world.battle_front_get_target(f)) + " - "
			+ text::get_name_as_string(state, dcon::fatten(state.world, state.world.battle_front_get_anchor(f))));
	}
};

class front_entry_status : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		auto f = retrieve<dcon::battle_front_id>(state, parent);
		if(!f || !state.world.battle_front_is_valid(f))
			return;
		auto s = military::fronts::summarize(state, f);
		std::string_view key = state.world.battle_front_get_falling_back(f) ? "alice_front_status_falling_back"
			: (state.world.battle_front_get_executing(f) ? "alice_front_status_attacking" : "alice_front_status_holding");
		text::substitution_map sub{};
		text::add_to_substitution_map(sub, text::variable_type::x, int64_t(s.armies));
		text::add_to_substitution_map(sub, text::variable_type::y, text::fp_percentage{ s.average_planning });
		set_text(state, text::resolve_string_substitution(state, key, sub));
	}
};

class front_entry : public listbox_row_element_base<dcon::battle_front_id> {
public:
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override {
		if(name == "alice_front_entry_button")
			return make_element_by_type<front_entry_button>(state, id);
		if(name == "alice_front_entry_name")
			return make_element_by_type<front_entry_name>(state, id);
		if(name == "alice_front_entry_status")
			return make_element_by_type<front_entry_status>(state, id);
		return nullptr;
	}
};

// how to use it, shown until there is a front
template<int32_t line>
class front_hint : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		bool any = false;
		state.world.for_each_battle_front([&](dcon::battle_front_id f) {
			any = any || state.world.battle_front_get_owner(f) == state.local_player_nation;
		});
		static constexpr std::string_view keys[] = { "alice_front_hint_1", "alice_front_hint_2", "alice_front_hint_3", "alice_front_hint_4" };
		set_text(state, any ? std::string{} : text::produce_simple_string(state, keys[line]));
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type t) noexcept override {
		return message_result::unseen; // never in the way of the list
	}
};

class fronts_list : public listbox_element_base<front_entry, dcon::battle_front_id> {
public:
	std::string_view get_row_element_name() override {
		return "alice_front_entry";
	}
	void on_update(sys::state& state) noexcept override {
		row_contents.clear();
		state.world.for_each_battle_front([&](dcon::battle_front_id f) {
			if(state.world.battle_front_get_owner(f) == state.local_player_nation)
				row_contents.push_back(f);
		});
		update(state);
	}
};

} // namespace

void front_control_window::on_create(sys::state& state) noexcept {
	window_element_base::on_create(state);
}

std::unique_ptr<element_base> front_control_window::make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept {
	if(name == "alice_front_new_button")
		return make_element_by_type<front_order_button<sys::army_group_order::front_create>>(state, id);
	if(name == "alice_front_delete_button")
		return make_element_by_type<front_delete_button>(state, id);
	if(name == "alice_front_add_button")
		return make_element_by_type<front_add_armies_button>(state, id);
	if(name == "alice_front_remove_button")
		return make_element_by_type<front_remove_armies_button>(state, id);
	if(name == "alice_front_offensive_button")
		return make_element_by_type<front_order_button<sys::army_group_order::front_offensive>>(state, id);
	if(name == "alice_front_fallback_button")
		return make_element_by_type<front_order_button<sys::army_group_order::front_fallback>>(state, id);
	if(name == "alice_front_stance_button")
		return make_element_by_type<front_stance_button>(state, id);
	if(name == "alice_front_execute_button")
		return make_element_by_type<front_execute_button>(state, id);
	if(name == "alice_front_fall_back_button")
		return make_element_by_type<front_fall_back_button>(state, id);
	if(name == "alice_front_hint_1")
		return make_element_by_type<front_hint<0>>(state, id);
	if(name == "alice_front_hint_2")
		return make_element_by_type<front_hint<1>>(state, id);
	if(name == "alice_front_hint_3")
		return make_element_by_type<front_hint<2>>(state, id);
	if(name == "alice_front_hint_4")
		return make_element_by_type<front_hint<3>>(state, id);
	if(name == "alice_front_listbox")
		return make_element_by_type<fronts_list>(state, id);
	return nullptr;
}

}
