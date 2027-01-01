#pragma once
#include "gui_element_types.hpp"
#include "gui_event.hpp"
#include "military.hpp"
#include "notifications.hpp"

namespace ui {

// News waits here as one icon per kind until the player looks at it, instead of a window for every message.
// Left click opens it, right click throws it away.
class feed_window : public window_element_base {
	element_base* latest = nullptr;

public:
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override;
	void on_update(sys::state& state) noexcept override;
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};

// What needs the player's attention, one icon each. Clicking goes there.
struct alert_flag {
	bool shown = false;
};
class alert_window : public window_element_base {
	struct entry {
		element_base* icon = nullptr;
		alert_flag* flag = nullptr;
		int32_t picture = 0; // the most urgent have the lowest
	};
	std::vector<entry> entries;
	bool sorted = false;
	template<typename T>
	std::unique_ptr<element_base> alert(sys::state& state, dcon::gui_def_id id, int32_t picture);

public:
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override;
	void on_update(sys::state& state) noexcept override;
	void impl_on_update(sys::state& state) noexcept override { on_update(state); } // which has updated every icon, hidden ones too
	message_result get(sys::state& state, Cyto::Any& payload) noexcept override;
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};

void open_budget_screen(sys::state& state);
void describe_balance(sys::state& state, text::layout_base& contents); // income, spending and how long the treasury lasts

namespace feed {
// each of them returns false if the news should open a window at once, as it did before there was a feed
bool take_message(sys::state& state, notification::message const& m, bool pauses);
bool take_event(sys::state& state, event_data_wrapper const& e); // only events that leave nothing to decide
bool take_battle(sys::state& state, military::land_battle_report const& r);
bool take_battle(sys::state& state, military::naval_battle_report const& r);
}

}
