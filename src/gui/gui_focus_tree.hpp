#pragma once
#include "gui_element_types.hpp"
#include <memory>

namespace ui {

std::unique_ptr<element_base> make_focus_tree_window(sys::state& state);
std::unique_ptr<element_base> make_focus_panel(sys::state& state); // on the main screen: what runs now, click to open the tree
void toggle_focus_tree(sys::state& state); // does nothing for a country without one

} // namespace ui
