#pragma once
#include "gui_element_types.hpp"
#include <memory>

namespace ui {

std::unique_ptr<element_base> make_focus_tree_window(sys::state& state);
std::unique_ptr<element_base> make_focus_opening(sys::state& state); // who holds power, what cannot wait, what can go wrong: on the first day
std::unique_ptr<element_base> make_focus_panel(sys::state& state); // on the main screen: what runs now, click to open the tree
void toggle_focus_tree(sys::state& state); // does nothing for a country without one
bool focus_deadlines_near(sys::state& state); // something has to begin within a year or we pay for it
void describe_focus_deadlines(sys::state& state, text::layout_base& contents);

} // namespace ui
