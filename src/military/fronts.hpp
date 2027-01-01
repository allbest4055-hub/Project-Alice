#pragma once
#include <mutex>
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

// how far a naval invasion has come
enum class invasion_phase : uint8_t {
	gathering,  // armies or ships are still on their way to the port
	no_ships,   // not even all our transports together could lift the smallest waiting army
	awaiting_ships, // the armies are there, the transports are not
	ready,      // everything is in place, waiting for the order to go
	boarding,
	at_sea,
	landing,    // ashore, but the beach is not ours yet
	called_off  // the target is no longer hostile
};
struct invasion_state {
	invasion_phase phase = invasion_phase::gathering;
	int32_t armies = 0;
	int32_t in_place = 0;           // at the port, at sea or ashore
	int32_t transports = 0;         // of the whole navy
	int32_t transports_needed = 0;  // for the largest army
	bool outgunned = false;         // the enemy has the stronger navy
};

// how an army with a garrison order is doing
struct garrison_state {
	int32_t fighting = 0;  // units in battle
	int32_t hunting = 0;   // on their way against rebels, or to a province held by them
	int32_t retaking = 0;  // the same against the enemy
	int32_t provinces = 0; // in the area
	int32_t posts = 0;     // provinces that should have a guard, one for each free unit
	int32_t held = 0;      // of those, the ones where the guard has arrived
	float enemy_strength = 0.0f; // visible, in regiments, rebels included
};

// An army is made of units and may have orders: a front line, a naval invasion, or the garrison of an area. Without a target it has none
// and stays where it is.
dcon::battle_front_id create_army(sys::state& state, std::vector<dcon::army_id> const& units);
bool has_line(sys::state const& state, dcon::battle_front_id f); // or an invasion, or a garrison
bool set_front_line(sys::state& state, dcon::battle_front_id f, dcon::province_id clicked); // false if there is no common border
void clear_line(sys::state& state, dcon::battle_front_id f); // the units stay together
std::vector<dcon::army_id> list_free_armies(sys::state& state); // units that belong to no army
struct line_preview {
	dcon::nation_id target;
	std::vector<dcon::province_id> line;
};
line_preview preview_line(sys::state& state, dcon::province_id clicked); // what set_front_line would choose
bool faces(sys::state& state, line_preview const& preview, dcon::nation_id controller); // whether the line would run along this nation's land
float average_strength(sys::state const& state, dcon::army_id a); // 0..1
float average_org(sys::state const& state, dcon::army_id a);
bool under_manual_orders(sys::state& state, dcon::army_id a);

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
// Clicked: the coast to land on, optionally preceded by the port of our own to sail from. The armies given take part, or without any,
// as many free ones near the port as the transports can lift in one trip.
dcon::battle_front_id create_invasion(sys::state& state, std::vector<dcon::province_id> const& clicked, std::vector<dcon::army_id> const& armies, dcon::battle_front_id existing = {});
bool is_invasion(sys::state const& state, dcon::battle_front_id f);
invasion_state get_invasion_state(sys::state& state, dcon::battle_front_id f);
std::vector<dcon::province_id> invasion_route(sys::state& state, dcon::battle_front_id f); // port, sea provinces, beach

// Garrisons guard whole states: ours, or occupied ones. The units spread over the places worth most, retake what is lost and go after
// rebels, by themselves. Stored without fields of their own: the target is the owner himself, the fallback line holds one province of
// every state, and the bits of the stance are the options below.
constexpr uint8_t garrison_coasts = 0x01;
constexpr uint8_t garrison_borders = 0x02;
constexpr uint8_t garrison_rebels = 0x04;
bool is_garrison(sys::state const& state, dcon::battle_front_id f);
bool set_garrison(sys::state& state, dcon::battle_front_id f, std::vector<dcon::province_id> const& provinces); // false if none is ours
bool can_garrison(sys::state const& state, dcon::nation_id owner, dcon::province_id p); // ours, or occupied by us
std::vector<dcon::province_id> garrison_area(sys::state& state, dcon::battle_front_id f);
std::vector<dcon::province_id> garrison_preview(sys::state& state, std::vector<dcon::province_id> const& provinces); // the area these would give
std::vector<dcon::province_id> garrison_posts(dcon::battle_front_id f); // as of the last day planned
garrison_state get_garrison_state(sys::state& state, dcon::battle_front_id f);
bool garrison_option(sys::state const& state, dcon::battle_front_id f, uint8_t option);
void toggle_garrison_option(sys::state& state, dcon::battle_front_id f, uint8_t option);

// Raising troops for a front. They are recruited from the soldiers nearest to it, walk to a province behind the line, form up there and
// join. Counted in regiments, by class; the best unit type we have of each class is used.
struct troops {
	int32_t infantry = 0;
	int32_t artillery = 0;
	int32_t cavalry = 0;
	int32_t total() const { return infantry + artillery + cavalry; }
};
struct recruit_outlook {
	int32_t soldiers = 0; // regiments that the soldiers within reach can still fill
	float cost = 0.0f;
	int32_t days = 0;     // to train, if no goods are missing
	dcon::unit_type_id infantry;
	dcon::unit_type_id artillery;
	dcon::unit_type_id cavalry;
};
recruit_outlook get_recruit_outlook(sys::state& state, dcon::battle_front_id f, troops const& order);
int32_t raise_troops(sys::state& state, dcon::battle_front_id f, troops const& order); // returns how many regiments were ordered
troops troops_in_front(sys::state& state, dcon::battle_front_id f);
troops recruits_for(sys::state& state, dcon::battle_front_id f); // in training, on the march or forming up
void toggle_replace_losses(sys::state& state, dcon::battle_front_id f); // destroyed regiments are raised again by themselves

// Field marshals command several fronts against the same enemy: the border is divided between their armies, and orders go to all of them.
constexpr int32_t max_marshals = 7;
constexpr int32_t max_armies_per_marshal = 5;
int32_t marshal_of(sys::state const& state, dcon::battle_front_id f); // 0 = none
std::vector<int32_t> list_marshals(sys::state& state);
std::vector<dcon::battle_front_id> fronts_of_marshal(sys::state& state, int32_t marshal);
dcon::leader_id marshal_leader(sys::state& state, int32_t marshal); // the most prestigious general in the group, if there is one
bool can_have_marshal(sys::state& state, dcon::battle_front_id f);
// joins the marshal already facing this enemy, or appoints one over all fronts there; a lone front is divided into several
int32_t appoint_marshal(sys::state& state, dcon::battle_front_id f);
void leave_marshal(sys::state& state, dcon::battle_front_id f);
void dismiss_marshal(sys::state& state, int32_t marshal);
bool set_marshal_offensive(sys::state& state, int32_t marshal, std::vector<dcon::province_id> const& provinces, bool spearhead);
bool set_marshal_fallback(sys::state& state, int32_t marshal, std::vector<dcon::province_id> const& provinces);
int32_t gather_for_marshal(sys::state& state, int32_t marshal);

bool has_fallback(sys::state const& state, dcon::battle_front_id f); // a line to withdraw to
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

// The staff of the player: gives the orders of a day to fronts, garrisons and fleets, once for every day and never again for the same one.
// It runs on the thread that runs the game, after a day is complete and before the next one begins. Nothing is drawn for it, so that a slow,
// hidden or missing window changes no order.
//   Plans (fronts, fleets and what the staff remembers) are read and written under plan_lock. Who needs the game's own lock too takes it second.
//   The shared world is changed by commands only, and every command is checked again when it is carried out.
//   An order that the player gives meanwhile waits in the queue of the interface and is carried out after those of the staff, so it wins.
void update_all(sys::state& state);
sys::date planned_day(); // the last day for which the staff has looked at everything, also if there was nothing to order
std::recursive_mutex& plan_lock();
bool can_see(sys::state const& state, dcon::province_id p); // what the staff knows today: the same rules as the map, but not taken from the map
void update_front(sys::state& state, dcon::battle_front_id f);

// game rule, runs in the daily tick for every army of every nation
void update_planning(sys::state& state);
int32_t planning_cap(sys::state const& state);
}
