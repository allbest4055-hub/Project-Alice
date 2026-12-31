#pragma once
#include "dcon_generated_ids.hpp"
#include "date_interface.hpp"
#include "system_state_forward.hpp"
#include <string>
#include <vector>

// National projects laid out as a tree. The rules are ordinary decisions and events whose names begin with foc_
// (written by tools/focus/focus_tool.py) and so part of the scenario; this only finds them, reads where the boxes
// go from the mod's focus/*_layout.txt, and works out what state every box is in for one country.
namespace focus_tree {

enum class status : uint8_t { hidden, hinted, locked, waiting, available, running, done, settled, closed };

struct box {
	std::string key; // foc_<tree>_<name>
	int32_t x = 0;
	int32_t y = 0;
	int32_t icon = 0;
	int32_t days = 0;
	std::vector<int32_t> after;             // all of them
	std::vector<std::vector<int32_t>> any;  // one of each group
	std::vector<int32_t> excludes;
	std::vector<std::string> reveal;        // flags that make a hidden box a normal one
	std::vector<std::string> hint;          // flags that show it as a question mark
	int32_t review_every = 0;
	int32_t review_times = 0;
	int32_t review_needed = 0;
	bool settles = false;

	dcon::decision_id start;
	dcon::decision_id settle;
	dcon::national_event_id finish;
	dcon::national_flag_id run_flag, done_flag, settled_flag, lapsed_flag;
	std::vector<dcon::national_flag_id> reveal_flags, hint_flags;
	dcon::text_key name, description, result, hint_text;
};
struct tree {
	std::string id;
	std::vector<box> boxes;
	dcon::decision_id cancel;
	dcon::text_key name;
};

void load(sys::state& state); // when a game begins
bool is_focus(sys::state& state, dcon::decision_id d); // these stay out of the list of decisions

tree const* tree_of(sys::state& state, dcon::nation_id n); // the one this country can use now, or nothing
status status_of(sys::state& state, dcon::nation_id n, tree const& t, int32_t index);
bool is_done(sys::state& state, dcon::nation_id n, box const& b);
int32_t running(sys::state& state, dcon::nation_id n, tree const& t); // -1: none
bool any_available(sys::state& state, dcon::nation_id n, tree const& t);
sys::date finish_date(sys::state& state, dcon::nation_id n, box const& b); // of the one that runs; keeps the last answer while the game is busy

} // namespace focus_tree
