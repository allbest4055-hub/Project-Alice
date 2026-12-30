#include "gui_fronts.hpp"

#include "fronts.hpp"
#include "game_scene.hpp"
#include "gui_templates.hpp"
#include "opengl_wrapper.hpp"
#include "system_state.hpp"
#include "text.hpp"

namespace ui {

namespace {

// pictures in front_tools.png
enum front_icon : int32_t {
	icon_front = 0, icon_offensive = 2, icon_spearhead = 4, icon_fallback = 6, icon_execute = 8, icon_halt = 9,
	icon_withdraw = 10, icon_stance = 12, icon_add = 16, icon_release = 17, icon_delete = 18
};
constexpr int32_t card_width = 126;
constexpr int32_t card_height = 54;
constexpr int32_t card_step = 130;

bool front_selected(sys::state& state) {
	return military::fronts::is_ours(state, state.selected_front);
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

std::string front_status(sys::state& state, dcon::battle_front_id f) {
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
		else
			return "alice_front_fallback_tt";
	}
	void button_action(sys::state& state) noexcept override {
		game_scene::pick_front_tool(state, order);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = order != sys::army_group_order::front_create && !front_selected(state);
		frame = int32_t(icon) + (state.selected_army_group_order == order ? 1 : 0);
	}
};

class front_execute_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_execute_tt"; }
	void button_action(sys::state& state) noexcept override {
		military::fronts::toggle_execute(state, state.selected_front);
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = !front_selected(state) || !military::fronts::can_execute(state, state.selected_front);
		frame = !disabled && state.world.battle_front_get_executing(state.selected_front) ? icon_halt : icon_execute;
	}
};

class front_withdraw_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_fall_back_tt"; }
	void button_action(sys::state& state) noexcept override {
		military::fronts::toggle_fall_back(state, state.selected_front);
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = !front_selected(state) || state.world.battle_front_get_fallback_line(state.selected_front).size() == 0;
		frame = icon_withdraw + (!disabled && state.world.battle_front_get_falling_back(state.selected_front) ? 1 : 0);
	}
};

class front_stance_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_stance_tt"; }
	void button_action(sys::state& state) noexcept override {
		military::fronts::cycle_stance(state, state.selected_front);
		refresh(state);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = !front_selected(state);
		frame = icon_stance + int32_t(disabled ? military::fronts::stance::balanced : military::fronts::get_stance(state, state.selected_front));
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		if(front_selected(state))
			text::add_line(state, contents, stance_key(military::fronts::get_stance(state, state.selected_front)));
		text::add_line(state, contents, explanation(state));
	}
};

class front_gather_button : public front_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_front_add_tt"; }
	void button_action(sys::state& state) noexcept override {
		military::fronts::gather_nearby(state, state.selected_front);
		game_scene::select_front(state, state.selected_front);
	}
	void on_update(sys::state& state) noexcept override {
		disabled = !front_selected(state);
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
		// first the plans, then the front itself
		auto f = state.selected_front;
		if(state.world.battle_front_get_offensive_targets(f).size() > 0 || state.world.battle_front_get_fallback_line(f).size() > 0) {
			military::fronts::clear_plans(state, f);
			refresh(state);
		} else {
			military::fronts::delete_front(state, f);
			game_scene::select_front(state, dcon::battle_front_id{});
		}
	}
	void on_update(sys::state& state) noexcept override {
		disabled = !front_selected(state);
		frame = icon_delete;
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
		default: break;
		}
		if(!key.empty())
			set_text(state, text::produce_simple_string(state, key));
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
		auto s = military::fronts::summarize(state, f);
		text::add_line(state, contents, "alice_front_info_strength", text::variable_type::x, text::fp_one_place{ s.own_strength }, text::variable_type::y, text::fp_one_place{ s.enemy_strength });
		text::add_line(state, contents, "alice_front_info_battles", text::variable_type::x, int64_t(s.armies_in_battle));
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
		if(has_recruits_for(state, f) && state.selected_front != f && !military::fronts::is_ours(state, state.selected_front)) {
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
		if(has_recruits_for(state, f) && !military::fronts::is_ours(state, state.selected_front))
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
		frame = !front_selected(state) && state.selected_army_group_order == sys::army_group_order::front_create ? 1 : 0;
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
}

std::unique_ptr<element_base> front_bar_window::make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept {
	if(name == "alice_front_toolbar") {
		auto ptr = make_element_by_type<front_toolbar>(state, id);
		toolbar = ptr.get();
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
		|| state.selected_army_group_order == sys::army_group_order::front_create || !military::fronts::list_fronts(state).empty();
}

// The number of cards per row follows from the room between the province window and the minimap
void front_bar_window::on_update(sys::state& state) noexcept {
	auto fronts = military::fronts::list_fronts(state);
	bool show = wanted(state);
	bool tools = show && (front_selected(state) || !state.selected_armies.empty() || state.selected_army_group_order == sys::army_group_order::front_create);

	auto screen_width = int32_t(float(state.x_size) / state.user_settings.ui_scale);
	auto per_row = std::clamp((screen_width - 820) / card_step, 3, 8);
	auto shown = std::min(int32_t(fronts.size()), card_count);
	auto slots = shown + 1; // the last one starts a new front
	auto rows = (slots + per_row - 1) / per_row;
	for(int32_t i = 0; i < card_count; ++i) {
		auto card = static_cast<front_card*>(cards[i]);
		card->front = i < shown ? fronts[i] : dcon::battle_front_id{};
		card->set_visible(state, show && i < shown);
	}
	new_card->set_visible(state, show);
	for(int32_t i = 0; i < slots; ++i) {
		auto row = i / per_row; // the first row is the lowest
		auto in_row = std::min(per_row, slots - row * per_row);
		auto left = (base_data.size.x - in_row * card_step) / 2;
		auto* e = i < shown ? cards[i] : new_card;
		e->base_data.position.x = int16_t(left + (i % per_row) * card_step);
		e->base_data.position.y = int16_t(base_data.size.y - (row + 1) * (card_height + 4));
	}
	auto top = base_data.size.y - rows * (card_height + 4);
	toolbar->set_visible(state, tools);
	toolbar->base_data.position.x = int16_t((base_data.size.x - toolbar->base_data.size.x) / 2);
	toolbar->base_data.position.y = int16_t(top - toolbar->base_data.size.y - 4);
	hint->set_visible(state, tools);
	hint->base_data.position.x = int16_t((base_data.size.x - hint->base_data.size.x) / 2);
	hint->base_data.position.y = int16_t(toolbar->base_data.position.y - hint->base_data.size.y - 4);
}

}
