#pragma once
#include "dcon_generated_ids.hpp"
#include "date_interface.hpp"
#include "system_state_forward.hpp"
#include <atomic>
#include <string>
#include <vector>

// National projects laid out as a tree. The rules are ordinary decisions and events whose names begin with foc_
// (written by tools/focus/focus_tool.py) and so part of the scenario; this only finds them, reads where the boxes
// go from the mod's focus/*_layout.txt, and works out what state every box is in for one country.
namespace focus_tree {

// Goes up whenever a saved game or a scenario is put into the state, so that what the windows remember of the last one can be forgotten
inline std::atomic<uint32_t> games_loaded{ 0 };

// early: its time has not come. expired: its time is over, and nobody minds. missed: its time is over, and we pay for it
enum class status : uint8_t { hidden, hinted, locked, waiting, available, running, done, settled, closed, early, expired, missed };
enum class penalty : uint8_t { none, trouble, setback, lasting };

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
	bool starts_event = false;
	int32_t era = -1;
	sys::date opens;                        // the first day it can begin
	sys::date closes;                       // the last day it can begin, or with a deadline the last day to be done
	penalty kind = penalty::none;           // of the deadline, none: no deadline
	std::string penalty_of;                 // the rival whose words are used for both

	dcon::decision_id start;
	dcon::decision_id settle;
	dcon::national_event_id finish;
	dcon::decision_id unless; // never taken: its first condition says when the deadline no longer counts
	dcon::national_flag_id run_flag, done_flag, settled_flag, lapsed_flag, missed_flag, late_flag, void_flag, forced_flag; // forced: done, but not by us
	std::vector<dcon::national_flag_id> reveal_flags, hint_flags;
	dcon::text_key name, description, result, hint_text, penalty_text, late_text;
	std::vector<std::pair<int32_t, dcon::text_key>> without; // another description while that project has not been done: <box>_desc_without_<project>
};
struct era {
	std::string key;
	sys::date from, until; // both days count
	dcon::text_key name;
	int32_t first_row = 0;
};
struct branch {
	std::string key;
	int32_t from = 0, to = 0; // columns
	dcon::text_key name;
};
// A question the country has to answer: how angry each side of it is, and what can be done about that between the projects
struct meter {
	std::string key;
	int32_t start = 0;
	int32_t breaks = 10; // here something happens
	dcon::national_variable_id variable; // begins at 0, the meter at its start
	dcon::text_key name, about, breaking;
	dcon::text_key words[6]; // from calm to broken
};
struct action {
	std::string key;
	dcon::decision_id decision;
	dcon::ideology_id ideology; // favours this faction
	dcon::text_key name, about;
};
// Who sits in the council. The seats are the upper house of the game itself, so whatever moves it is seen here too
struct faction {
	std::string key;
	dcon::ideology_id ideology;
	dcon::national_variable_id lasting; // what our acts have brought it, in seats of a hundred
	bool outside = false; // it has no seats: counted among the people
	char color = 'W'; // the letter of the text color
	dcon::text_key name, about;
};
// A decision or event of the mod below ours that touches the factions or the tree
struct tie {
	std::string key;
	dcon::national_flag_id flag; // set when it has happened
	std::vector<dcon::decision_id> decisions; // these show its line
	dcon::text_key line, in_short; // for the news; without its name
};
struct tree {
	std::string id;
	std::vector<box> boxes;
	std::vector<era> eras;
	std::vector<branch> branches;
	std::string question;
	dcon::text_key question_name, question_about;
	std::vector<meter> meters;
	std::vector<action> actions;
	dcon::text_key council_name, council_about;
	std::vector<faction> factions;
	std::vector<tie> ties;
	dcon::decision_id cancel;
	dcon::text_key opening_name, opening_text, opening_button; // for the first day, if the tree has the words
	int32_t goal = -1; // the box at the end of the question: the window shows what is still missing for it
	dcon::text_key name;
};

void load(sys::state& state); // when a game begins
bool is_focus(sys::state& state, dcon::decision_id d); // these stay out of the list of decisions

tree const* tree_of(sys::state& state, dcon::nation_id n); // the one this country can use now, or nothing
status status_of(sys::state& state, dcon::nation_id n, tree const& t, int32_t index);
int32_t value_of(sys::state& state, dcon::nation_id n, meter const& m);
float share_of(sys::state& state, dcon::nation_id n, faction const& f); // of a hundred: of the seats, or of the people
faction const* faction_of(sys::state& state, dcon::nation_id n, dcon::ideology_id i); // as its country calls it, or nothing
tie const* tie_of(sys::state& state, dcon::nation_id n, dcon::decision_id d);
int32_t level_of(meter const& m, int32_t value); // 0 to 5, for its words and its color
bool is_done(sys::state& state, dcon::nation_id n, box const& b);
int32_t running(sys::state& state, dcon::nation_id n, tree const& t); // -1: none
bool any_available(sys::state& state, dcon::nation_id n, tree const& t);
dcon::text_key description_of(sys::state& state, dcon::nation_id n, tree const& t, int32_t index);
int32_t era_now(sys::state& state, tree const& t); // -1: before the first, or there are none; the last one stays

// How the time stands for every box that is still to be done. A box that others wait for has to hurry for their sake.
constexpr int32_t no_hurry = 1000000;
struct timing {
	int32_t days = no_hurry; // until it has to begin, below zero: it will be late
	int32_t because_of = -1; // the box whose deadline that is, itself or one that waits for it
};
std::vector<timing> timings(sys::state& state, dcon::nation_id n, tree const& t, std::vector<status> const& states, int32_t busy_for); // busy_for: days that the running one still takes
constexpr int32_t soon = 365;
constexpr int32_t urgent = 90;

sys::date finish_date(sys::state& state, dcon::nation_id n, box const& b); // of the one that runs; keeps the last answer while the game is busy

} // namespace focus_tree
