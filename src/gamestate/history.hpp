#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "dcon_generated_ids.hpp"
#include "date_interface.hpp"
#include "system_state_forward.hpp"

// What the country looked like, day by day: for charts, for explanations ("what changed since?") and for whatever else wants to look back.
//
//   Who      the country of this player, and those he has played before in the same campaign. Never another one: its books are its own secret.
//   When     once for every day of the game, when the day is complete, on the thread that runs the game. Nothing depends on open windows, and a
//            pause, a reload or a second call on the same day adds nothing.
//   What     every day for the last year, and the last day of every month for the whole campaign. These are states (a balance, a share), so the last
//            day of a month stands for it and nothing is added up or averaged.
//   Saves    a record of its own at the end of a single player save. Versions that do not know it skip it. Saves without it load as before, and the
//            history begins on that day.
//   Size     6 bytes a point. With 16 series: 35 KB for the year of days and 1.2 KB for every year of months, for each country played.
//            At most 8 countries and 200 years of months are kept.
//
// How to add a metric: one entry in list_metrics (history.cpp) with a stable key, its unit and the function that reads it, and the texts
// alice_history_<key> and alice_history_<key>_about. It is then recorded, saved, listed in the history window and can be opened from anywhere with
// ui::show_history(state, "<key>"). See docs/history_and_explanations.md.
namespace history {

enum class unit : uint8_t {
	money,   // pounds
	percent, // 0 to 100. Changes are told in points, not in percent of the percentage
	whole    // whole numbers: people, prestige
};
struct metric {
	std::string key; // stable: saves and links use it. "treasury", "council:<ideology>"
	unit kind = unit::money;
	dcon::text_key name;
	dcon::text_key about;
	dcon::ideology_id ideology; // of a share of the council
	float (*read)(sys::state& state, dcon::nation_id n, dcon::ideology_id i) = nullptr;
};
struct point {
	uint16_t day = 0; // sys::date::value
	float value = 0.0f;
};
enum class mark_kind : uint8_t { government, party, reform, project };
struct mark { // something happened, in the words of that day. Near a change is not the same as its cause
	uint16_t day = 0;
	mark_kind kind = mark_kind::government;
	std::string words;
};
enum class span : uint8_t { month, year, five_years, campaign };
struct view {
	std::vector<point> points;
	bool monthly = false;     // otherwise daily. The last point is always the last recorded day
	uint16_t begins = 0;      // the first day anything was recorded for this country, 0: nothing yet
	std::vector<mark> marks;
	bool gap_after(size_t i) const; // days are missing between this point and the next: they must not be joined
};

std::vector<metric> list_metrics(sys::state& state); // what can be recorded in this game
std::optional<metric> find_metric(sys::state& state, std::string_view key);
float value_now(sys::state& state, dcon::nation_id n, metric const& m); // from the same source as the records

void record_day(sys::state& state); // for the player's country
view look(sys::state& state, dcon::nation_id n, std::string_view key, span s);
std::optional<point> last_change(sys::state& state, dcon::nation_id n, std::string_view key, float* before); // the last recorded day on which it was different from the day before

// saves
size_t size_in_save();
uint8_t* write(uint8_t* to);
void forget();                                      // before anything is loaded
bool read(uint8_t const* from, uint8_t const* end); // false: damaged or from the future, and the history begins anew
size_t points_kept(); // for tests

} // namespace history
