#pragma once
#include "gui_element_types.hpp"

namespace ui {

// The orders for the selected fleets. It takes the place of the army toolbar, so the army bar owns and places it.
// Null if the files that describe the window are missing.
std::unique_ptr<element_base> make_fleet_toolbar(sys::state& state);
bool fleet_toolbar_wanted(sys::state& state); // fleets of ours are selected, and no armies
bool fleet_hotkeys(sys::state& state, sys::virtual_key keycode); // true if the key was meant for the fleets

}
