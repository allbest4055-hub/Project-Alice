#pragma once
#include "gui_element_types.hpp"
#include "military.hpp"

namespace ui {

// One chip for each war of the player: main enemy and war score. A click opens the overview of that war.
class war_chips_window : public window_element_base {
	static constexpr int32_t chip_count = 8;
	std::vector<element_base*> chips;

public:
	void on_create(sys::state& state) noexcept override;
	void on_update(sys::state& state) noexcept override;
};

class war_overview_window : public window_element_base {
	static constexpr int32_t ally_flags = 8;
	static constexpr int32_t battle_rows = 4;
	static constexpr int32_t finished_rows = 5;
	static constexpr int32_t goal_rows = 10;
	std::vector<element_base*> battles;
	std::vector<element_base*> finished;
	std::vector<element_base*> goals;
	int32_t first_battle = 0;
	int32_t first_finished = 0;
	int32_t first_goal = 0;

public:
	void on_create(sys::state& state) noexcept override;
	void on_update(sys::state& state) noexcept override;
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override;
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::consumed; }
	message_result on_scroll(sys::state& state, int32_t x, int32_t y, float amount, sys::key_modifiers mods) noexcept override;
};

// They need the diplomacy window, whose headers only create_windows.cpp can include
void open_peace_offer(sys::state& state, dcon::nation_id target);
void open_war_diplomacy(sys::state& state, dcon::nation_id target);

namespace war_overview {
// the game forgets finished battles: these are kept as long as the program runs
void remember(sys::state& state, military::land_battle_report const& r);
void remember(sys::state& state, military::naval_battle_report const& r);
void open(sys::state& state, dcon::war_id w);
bool close(sys::state& state); // false if it was not open
}

}
