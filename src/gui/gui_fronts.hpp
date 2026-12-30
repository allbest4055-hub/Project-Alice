#pragma once
#include "gui_element_types.hpp"

namespace ui {

// army cards along the bottom of the map, with the order buttons above them
class front_bar_window : public window_element_base {
	static constexpr int32_t card_count = 16;
	element_base* toolbar = nullptr;
	element_base* hint = nullptr;
	element_base* recruits = nullptr;
	element_base* new_card = nullptr;
	std::vector<element_base*> cards;
	std::vector<element_base*> marshal_cards;

public:
	void on_create(sys::state& state) noexcept override;
	void on_update(sys::state& state) noexcept override;
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override;
	bool wanted(sys::state& state) noexcept;
};

}
