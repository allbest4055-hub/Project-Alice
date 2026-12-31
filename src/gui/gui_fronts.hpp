#pragma once
#include "gui_element_types.hpp"

namespace ui {

// The army bar along the bottom of the map: a card for every army and field marshal, with the order buttons of the selected one above them
class front_bar_window : public window_element_base {
	static constexpr int32_t card_count = 16;
	element_base* toolbar = nullptr;
	element_base* recruits = nullptr;
	element_base* stances = nullptr;
	element_base* new_card = nullptr;
	element_base* fleets = nullptr;    // takes the place of the toolbar while fleets are selected
	element_base* garrisons = nullptr; // the options of a garrison
	std::vector<element_base*> cards;
	std::vector<element_base*> marshal_cards;

public:
	void on_create(sys::state& state) noexcept override;
	void on_update(sys::state& state) noexcept override;
	void render(sys::state& state, int32_t x, int32_t y) noexcept override;
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override;
	bool wanted(sys::state& state) noexcept;
};

// The units of the selected army, on the left. Opened and closed by the bar.
class army_list_window : public window_element_base {
	static constexpr int32_t row_count = 12;
	static constexpr int32_t header_height = 80;
	std::vector<element_base*> rows;
	int32_t first = 0;

public:
	void on_create(sys::state& state) noexcept override;
	void on_update(sys::state& state) noexcept override;
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override;
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override;
	message_result on_scroll(sys::state& state, int32_t x, int32_t y, float amount, sys::key_modifiers mods) noexcept override;
};

// also reached through the keyboard
void toggle_front_withdrawal(sys::state& state);
void release_front_units(sys::state& state);
void delete_front_orders(sys::state& state);

}
