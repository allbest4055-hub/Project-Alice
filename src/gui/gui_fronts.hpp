#pragma once
#include "gui_element_types.hpp"

namespace ui {

// Front lines panel of the battle planner. Shown whenever no old-style army group is selected.
class front_control_window : public window_element_base {
public:
	void on_create(sys::state& state) noexcept override;
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override;
};

}
