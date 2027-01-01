#pragma once
#include <chrono>
#include <string>
#include <vector>
#include "focus_tree.hpp"
#include "gui_kit.hpp"

// Explanations that can be followed: a card opens beside whatever it explains, can be kept, and leads on to the next.
//
// A subject is a stable name, looked up anew whenever a card is drawn up, so that nothing old is kept in a card:
//   metric:<key>         a value from the campaign history, see history.hpp
//   council              who sits in it
//   faction:<ideology>   one of them
//   box:<key>            a project of the tree
//   need:<key>:<n>       one of its requirements, in the order of requirements_of
// A subject that no longer exists closes its card.
namespace ui {

// One condition of a project, judged by the very function that decides whether it may begin
struct requirement {
	std::string subject;                // of the explanation
	std::string name, now, rule, verdict;
	std::string sentence;               // the rule in words
	std::string metric;                 // the history behind it, or empty
	bool met = false;
	bool plain = false;                 // only words: what is asked for has no number
	std::function<void(text::endless_layout&)> words; // of a plain one
};
std::vector<requirement> requirements_of(sys::state& state, focus_tree::tree const& t, int32_t box);

namespace explain {
constexpr int32_t deepest = 4; // cards at once

std::unique_ptr<element_base> make_card(sys::state& state, int32_t level);
bool exists(sys::state& state, std::string const& subject);
void open(sys::state& state, kit::surface& from, int32_t level, std::string const& subject, bool pinned); // beside it. Level of the card it is opened from, -1: none
void open(sys::state& state, element_base& from, int32_t level, std::string const& subject, bool pinned); // above or below it: for bars and numbers
void watch(sys::state& state, kit::surface& s, std::chrono::steady_clock::time_point since); // every surface, in every picture: cards that open and close by themselves
bool key(sys::state& state, sys::virtual_key k, sys::key_modifiers mods); // true: used
void close_all(sys::state& state);
bool any_open();
uint32_t raised(); // of the card that came last, see kit::window
} // namespace explain

std::unique_ptr<element_base> make_history_window(sys::state& state);
void show_history(sys::state& state, std::string const& metric); // "treasury", "council:<ideology>", ...
bool history_is_open();
bool kit_key(sys::state& state, sys::virtual_key k, sys::key_modifiers mods); // from the hotkeys of the game. True: used
void show_project(sys::state& state, std::string const& box); // in gui_focus_tree.cpp: opens the tree where it was, with this one chosen
kit::surface* project_surface(); // the page beside the tree, if it is open

} // namespace ui
