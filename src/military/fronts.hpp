#pragma once
#include <vector>
#include "dcon_generated_ids.hpp"
#include "system_state_forward.hpp"

// HOI4-style front lines.
//
// A battle_front is a purely local (per player) object: it never touches the shared game state directly and only acts by
// sending ordinary army movement commands, exactly as if the player had clicked them. That keeps it safe in multiplayer.
// The planning bonus, on the other hand, is a real rule: it lives on the army, is saved, and applies to every nation.
namespace military::fronts {

enum class stance : uint8_t {
	hold = 0,       // man the line, never attack
	cautious = 1,   // attack only with a clear advantage and full planning
	balanced = 2,   // attack with an advantage
	aggressive = 3, // attack at even odds or slightly worse
	count = 4
};

// what an offensive is going to take, and from where
struct offensive_plan {
	std::vector<dcon::province_id> area;   // hostile provinces between the line and the objectives, objectives included
	std::vector<dcon::province_id> route;  // the shortest ways through that area
	std::vector<dcon::province_id> starts; // our provinces the attack sets out from
	bool empty() const { return area.empty(); }
};

struct front_summary {
	int32_t armies = 0;
	int32_t line_length = 0;
	int32_t armies_in_battle = 0;
	float average_planning = 0.0f; // 0..1
	float own_strength = 0.0f;     // in regiments
	float enemy_strength = 0.0f;   // visible only, in regiments
};

// order handling (called from the ui thread)
dcon::battle_front_id create_front(sys::state& state, dcon::province_id clicked);
void delete_front(sys::state& state, dcon::battle_front_id f);
void add_army(sys::state& state, dcon::battle_front_id f, dcon::army_id a);
void remove_army(sys::state& state, dcon::army_id a);
void remove_all_armies(sys::state& state, dcon::battle_front_id f);
// every free army of ours near the line joins the front; returns how many did
int32_t gather_nearby(sys::state& state, dcon::battle_front_id f);
// our armies in the province join the front, or leave it if they are all in it already; false if there are none
bool toggle_armies_in(sys::state& state, dcon::battle_front_id f, dcon::province_id p);
bool is_enemy_province(sys::state& state, dcon::province_id p);
// drawn orders replace the previous one. Provinces that make no sense for the order are skipped; false if none is left.
bool set_offensive(sys::state& state, dcon::battle_front_id f, std::vector<dcon::province_id> const& provinces, bool spearhead);
bool set_fallback(sys::state& state, dcon::battle_front_id f, std::vector<dcon::province_id> const& provinces);
void clear_plans(sys::state& state, dcon::battle_front_id f);
void set_stance(sys::state& state, dcon::battle_front_id f, stance s);
stance get_stance(sys::state const& state, dcon::battle_front_id f);
bool is_spearhead(sys::state const& state, dcon::battle_front_id f);
void cycle_stance(sys::state& state, dcon::battle_front_id f);
bool can_execute(sys::state& state, dcon::battle_front_id f); // only in a war against the front's target
void toggle_execute(sys::state& state, dcon::battle_front_id f);
void toggle_fall_back(sys::state& state, dcon::battle_front_id f);

// queries
bool is_hostile_for_front(sys::state& state, dcon::battle_front_id f, dcon::nation_id controller);
std::vector<dcon::province_id> compute_front_line(sys::state& state, dcon::battle_front_id f);
offensive_plan compute_offensive(sys::state& state, dcon::battle_front_id f, std::vector<dcon::province_id> const& line);
bool is_ours(sys::state const& state, dcon::battle_front_id f); // valid and commanded by the local player
std::vector<dcon::battle_front_id> list_fronts(sys::state& state); // of the local player, oldest first
std::vector<dcon::army_id> list_armies(sys::state& state, dcon::battle_front_id f);
dcon::battle_front_id front_of(sys::state const& state, dcon::army_id a);
constexpr int32_t color_count = 8;
int32_t color_index(dcon::battle_front_id f);
uint32_t color_rgb(int32_t index); // 0xRRGGBB
front_summary summarize(sys::state& state, dcon::battle_front_id f);

// acts at most once per game day, does nothing if the game thread is busy
void update_all(sys::state& state);
void update_front(sys::state& state, dcon::battle_front_id f);

// game rule, runs in the daily tick for every army of every nation
void update_planning(sys::state& state);
int32_t planning_cap(sys::state const& state);
}
