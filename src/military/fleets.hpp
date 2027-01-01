#pragma once
#include <cstdint>
#include <vector>
#include "dcon_generated_ids.hpp"
#include "system_state_forward.hpp"

// Simple orders for the player's fleets: patrol, blockade, escort, return to port.
//
// Like the front lines they are local to this player and act only through ordinary commands. They are kept in memory by navy id.
namespace military::fleets {

enum class order : uint8_t { none, patrol, blockade, escort, port };

enum class activity : uint8_t {
	waiting,     // nothing to do, or no way there
	sailing,     // to its station
	on_station,
	engaging,    // after enemies it can beat
	fighting,
	retreating,
	to_port,     // for repairs
	repairing,
	sheltering,  // in port, or on the way there: the enemy outside is too strong
	following,   // the ships it protects
	by_hand,     // moved by the player, left alone for a few days
	carrying,    // has troops aboard, and is left alone
	invading     // needed by a naval invasion
};

struct fleet_state {
	order kind = order::none;
	activity doing = activity::waiting;
	dcon::province_id place; // where it is going, or what it lies in
};

fleet_state get_state(sys::state const& state, dcon::navy_id n);
bool has_order(sys::state const& state, dcon::navy_id n);
bool any_orders(); // safe to ask from any thread

// These return false if the order makes no sense there. Navies that are not ours to command are skipped.
bool set_patrol(sys::state& state, std::vector<dcon::navy_id> const& navies, std::vector<dcon::province_id> const& provinces);
bool set_blockade(sys::state& state, std::vector<dcon::navy_id> const& navies, std::vector<dcon::province_id> const& provinces);
bool set_escort(sys::state& state, std::vector<dcon::navy_id> const& navies);
bool set_return(sys::state& state, std::vector<dcon::navy_id> const& navies);
void stop(sys::state& state, std::vector<dcon::navy_id> const& navies);
bool can_command(sys::state const& state, dcon::navy_id n);

// the points of a patrol, or the sea provinces to blockade, the most important first
std::vector<dcon::province_id> stations(sys::state& state, dcon::navy_id n);
std::vector<dcon::province_id> blockade_stations(sys::state& state, dcon::nation_id owner, dcon::province_id coast);

// Saves: the orders are a record of their own at the end of a single player save, which versions that do not know it skip. In multiplayer they stay
// on this computer and are not saved.
std::vector<uint8_t> write(sys::state const& state); // empty: no orders
void forget(); // before anything is loaded
bool read(sys::state const& state, uint8_t const* from, uint8_t const* end); // after the world has been loaded

// Once a day, from fronts::update_all, which holds the lock. The navies given serve an invasion and are left alone.
void update(sys::state& state, std::vector<dcon::navy_id> const& invasion_navies);

}
