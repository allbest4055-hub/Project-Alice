#include "fleets.hpp"
#include "fronts.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <mutex>
#include <unordered_map>

#include "commands.hpp"
#include "dcon_generated.hpp"
#include "military.hpp"
#include "province.hpp"
#include "system_state.hpp"

namespace military::fleets {

namespace {

constexpr float engage_odds = 1.25f;    // attack only with this advantage
constexpr float avoid_odds = 1.25f;     // the enemy has to be this much stronger to be run from
constexpr float worn_strength = 0.6f;   // averages over the ships of a fleet
constexpr float worn_org = 0.3f;
constexpr float beaten_strength = 0.45f; // in battle
constexpr float beaten_org = 0.15f;
constexpr int32_t days_by_hand = 3;

struct fleet_record {
	order kind = order::none;
	activity doing = activity::waiting;
	dcon::province_id place;
	std::vector<dcon::province_id> points; // of a patrol; for a blockade the enemy coast that was clicked
	size_t next_point = 0;
	bool forward = true;
	bool in_repair = false;
	float best_health = 0.0f;
	int32_t days_without_progress = 0;
	std::vector<dcon::ship_id> ships; // navy ids are used again: this must still be the same fleet
	dcon::province_id latest;
	dcon::province_id previous; // the latest order may still be on its way to the game thread
	sys::date hands_off_until;
};
std::unordered_map<int32_t, fleet_record> fleet_book;
uint32_t book_seed = 0;
sys::date book_date;
std::atomic<bool> orders_exist{ false };

bool is_sea(sys::state const& state, dcon::province_id p) {
	return p && p.index() >= state.province_definitions.first_sea_province.index();
}
bool holds(std::vector<dcon::province_id> const& v, dcon::province_id p) {
	return std::find(v.begin(), v.end(), p) != v.end();
}
dcon::province_id place_of(sys::state const& state, dcon::navy_id n) {
	return state.world.navy_get_location_from_navy_location(n);
}
dcon::province_id heading(sys::state const& state, dcon::navy_id n) {
	auto path = state.world.navy_get_path(n);
	return path.size() > 0 ? path[0] : place_of(state, n);
}
std::vector<dcon::ship_id> ships_of(sys::state const& state, dcon::navy_id n) {
	std::vector<dcon::ship_id> result;
	for(auto m : state.world.navy_get_navy_membership(n))
		result.push_back(m.get_ship());
	return result;
}

// null if the navy has no order, or the id belongs to another fleet by now
fleet_record* find_record(sys::state const& state, dcon::navy_id n) {
	if(!n || book_seed != state.game_seed || state.current_date < book_date)
		return nullptr;
	auto it = fleet_book.find(n.index());
	if(it == fleet_book.end() || !can_command(state, n))
		return nullptr;
	for(auto m : state.world.navy_get_navy_membership(n)) {
		if(std::find(it->second.ships.begin(), it->second.ships.end(), m.get_ship().id) != it->second.ships.end())
			return &it->second;
	}
	return nullptr;
}

void remember_game(sys::state const& state) {
	if(book_seed != state.game_seed || state.current_date < book_date)
		fleet_book.clear();
	book_seed = state.game_seed;
	book_date = state.current_date;
}

float mean_strength(sys::state const& state, dcon::navy_id n) {
	float total = 0.0f;
	int32_t count = 0;
	for(auto m : state.world.navy_get_navy_membership(n)) {
		total += m.get_ship().get_strength();
		++count;
	}
	return count > 0 ? total / float(count) : 0.0f;
}
float mean_org(sys::state const& state, dcon::navy_id n) {
	float total = 0.0f;
	int32_t count = 0;
	for(auto m : state.world.navy_get_navy_membership(n)) {
		total += m.get_ship().get_org();
		++count;
	}
	return count > 0 ? total / float(count) : 0.0f;
}

// the score that the game itself weighs battles with; it includes guns, hull and strength, but not the morale
float fighting_value(sys::state& state, dcon::navy_id n) {
	float total = 0.0f;
	for(auto m : state.world.navy_get_navy_membership(n))
		total += military::get_ship_combat_score(state, m.get_ship()) * (0.4f + 0.6f * m.get_ship().get_org());
	return total;
}

bool in_sight(sys::state const& state, dcon::province_id p) {
	return fronts::can_see(state, p);
}

struct waters {
	std::unordered_map<int32_t, float> enemies; // by sea province, as far as we can see
	std::unordered_map<int32_t, float> friends; // ours and those of allies
	static float at(std::unordered_map<int32_t, float> const& m, dcon::province_id p) {
		auto it = m.find(p.index());
		return it != m.end() ? it->second : 0.0f;
	}
	float enemy(dcon::province_id p) const { return at(enemies, p); }
	float ours(dcon::province_id p) const { return at(friends, p); }
};
waters survey(sys::state& state, dcon::nation_id owner) {
	waters result;
	for(auto n : state.world.in_navy) {
		if(!n.is_valid() || n.get_is_retreating())
			continue;
		auto p = n.get_location_from_navy_location().id;
		if(!p)
			continue;
		auto c = n.get_controller_from_navy_control();
		if(c == owner || (military::are_on_same_side_in_common_war(state, c, owner) && !military::are_at_war(state, c, owner)))
			result.friends[p.index()] += fighting_value(state, n);
		else if(is_sea(state, p) && military::are_at_war(state, c, owner) && in_sight(state, p))
			result.enemies[p.index()] += fighting_value(state, n);
	}
	return result;
}

template<typename F>
void for_each_sea_neighbor(sys::state const& state, dcon::province_id p, F&& func) {
	for(auto adj : state.world.province_get_province_adjacency_as_connected_provinces(p)) {
		if((adj.get_type() & province::border::impassible_bit) != 0)
			continue;
		auto other = adj.get_connected_provinces(adj.get_connected_provinces(0) == p ? 1 : 0);
		if(is_sea(state, other))
			func(other.id);
	}
}

// the strongest enemy fleet in these waters or next to them; for a port, off the port
float danger_at(sys::state const& state, waters const& w, dcon::province_id p) {
	auto sea = is_sea(state, p) ? p : state.world.province_get_port_to(p);
	if(!sea)
		return 0.0f;
	auto worst = w.enemy(sea);
	for_each_sea_neighbor(state, sea, [&](dcon::province_id o) { worst = std::max(worst, w.enemy(o)); });
	return worst;
}

bool sail_to(sys::state& state, dcon::navy_id n, fleet_record& r, dcon::province_id to) {
	auto owner = state.local_player_nation;
	if(heading(state, n) != to) {
		if(command::can_move_navy(state, owner, n, to, true).empty())
			return false;
		command::move_navy(state, owner, n, to, true);
	}
	r.previous = r.latest;
	r.latest = to;
	r.place = to;
	return true;
}

bool moved_by_hand(sys::state& state, dcon::navy_id n, fleet_record& r) {
	auto path = state.world.navy_get_path(n);
	if(path.size() > 0) {
		if(path[0] == r.latest || path[0] == r.previous)
			return false;
		r.hands_off_until = state.current_date + days_by_hand;
		return true;
	}
	return r.hands_off_until && state.current_date < r.hands_off_until;
}

bool is_our_port(sys::state const& state, dcon::province_id p) {
	return p && !is_sea(state, p) && state.world.province_get_is_coast(p) && state.world.province_get_port_to(p)
		&& state.world.province_get_nation_from_province_control(p) == state.local_player_nation;
}
bool has_dock(sys::state const& state, dcon::province_id p) { // ships are repaired nowhere else
	return state.world.province_get_building_level(p, uint8_t(economy::province_building_type::naval_base)) > 0;
}

// Sails to the nearest port, for repairs only to one with a naval base unless there is none. True if the fleet is there or on its way.
bool go_to_port(sys::state& state, waters const& w, dcon::navy_id n, fleet_record& r, bool for_repairs) {
	auto here = place_of(state, n);
	auto to = heading(state, n);
	if(is_our_port(state, to) && (!for_repairs || has_dock(state, to)) && (to == here || to == r.latest)) {
		sail_to(state, n, r, to);
		return true;
	}
	auto strength = fighting_value(state, n);
	std::vector<std::pair<float, dcon::province_id>> ports;
	for(auto pc : state.world.nation_get_province_control(state.local_player_nation)) {
		auto p = pc.get_province().id;
		if(!is_our_port(state, p))
			continue;
		auto distance = p == here ? 0.0f : province::direct_distance_km(state, here, p);
		if(!has_dock(state, p))
			distance += for_repairs ? 100000.0f : 300.0f;
		if(w.enemy(state.world.province_get_port_to(p)) > strength)
			distance += 5000.0f; // blockaded
		ports.emplace_back(distance, p);
	}
	std::sort(ports.begin(), ports.end(), [](auto const& a, auto const& b) { return a.first != b.first ? a.first < b.first : a.second.index() < b.second.index(); });
	for(size_t i = 0; i < ports.size() && i < 5; ++i) {
		if(sail_to(state, n, r, ports[i].second))
			return true;
	}
	return false;
}

// Keeps a damaged fleet in port until it is ready again. True while it has to stay.
bool under_repair(sys::state& state, waters const& w, dcon::navy_id n, fleet_record& r) {
	auto strength = mean_strength(state, n);
	auto org = mean_org(state, n);
	if(!r.in_repair) {
		if(strength >= worn_strength && org >= worn_org)
			return false;
		r.in_repair = true;
		r.best_health = 0.0f;
		r.days_without_progress = 0;
	}
	auto here = place_of(state, n);
	if(!go_to_port(state, w, n, r, true)) {
		r.in_repair = false; // no port left: better at sea than nowhere
		return false;
	}
	if(heading(state, n) != here || r.latest != here) {
		r.doing = activity::to_port;
		return true;
	}
	r.doing = activity::repairing;
	auto health = strength + org;
	if(health > r.best_health + 0.005f) {
		r.best_health = health;
		r.days_without_progress = 0;
	} else {
		++r.days_without_progress;
	}
	// how far morale and repairs go depends on the supplies, so a fleet that gets no better leaves too, if it can fight
	bool ready = strength >= 0.95f && org >= 0.75f;
	bool as_good_as_it_gets = r.days_without_progress >= 15 && strength >= worn_strength + 0.1f && org >= worn_org + 0.1f;
	if(!ready && !as_good_as_it_gets)
		return true;
	r.in_repair = false;
	return false;
}

// Goes after the nearest enemies it can beat around the given provinces. True if there are any.
bool engage(sys::state& state, waters const& w, dcon::navy_id n, fleet_record& r, std::vector<dcon::province_id> const& around) {
	auto here = place_of(state, n);
	auto strength = fighting_value(state, n);
	dcon::province_id best;
	float nearest = std::numeric_limits<float>::max();
	for(auto& [index, enemy] : w.enemies) {
		dcon::province_id p{ dcon::province_id::value_base_t(index) };
		if(!holds(around, p) || strength + (p == here ? 0.0f : w.ours(p)) < enemy * engage_odds)
			continue;
		auto distance = p == here ? 0.0f : province::direct_distance_km(state, here, p);
		if(distance < nearest) {
			nearest = distance;
			best = p;
		}
	}
	if(!best || !sail_to(state, n, r, best))
		return false;
	r.doing = activity::engaging;
	return true;
}

// Stays out of the way of a stronger enemy. True if it has to.
bool take_shelter(sys::state& state, waters const& w, dcon::navy_id n, fleet_record& r) {
	auto here = place_of(state, n);
	auto strength = fighting_value(state, n);
	if(is_sea(state, here))
		strength = std::max(strength, w.ours(here));
	if(danger_at(state, w, here) <= strength * avoid_odds)
		return false;
	if(!go_to_port(state, w, n, r, false))
		return false;
	r.doing = activity::sheltering;
	return true;
}

void patrol(sys::state& state, waters const& w, dcon::navy_id n, fleet_record& r) {
	auto around = r.points;
	for(auto p : r.points)
		for_each_sea_neighbor(state, p, [&](dcon::province_id o) { around.push_back(o); });
	if(engage(state, w, n, r, around))
		return;
	auto here = place_of(state, n);
	auto count = r.points.size();
	auto advance = [&]() { // to the end and back again
		if(count < 2)
			return;
		if(r.forward && r.next_point + 1 >= count)
			r.forward = false;
		else if(!r.forward && r.next_point == 0)
			r.forward = true;
		r.next_point += r.forward ? size_t(1) : size_t(-1);
	};
	r.next_point = std::min(r.next_point, count - 1);
	if(here == r.points[r.next_point] && state.world.navy_get_path(n).size() == 0)
		advance();
	auto strength = fighting_value(state, n);
	for(size_t tries = 0; tries < count * 2; ++tries) {
		auto to = r.points[r.next_point];
		if(w.enemy(to) <= strength * avoid_odds && sail_to(state, n, r, to)) {
			r.doing = holds(r.points, here) ? activity::on_station : activity::sailing;
			return;
		}
		advance();
	}
	if(go_to_port(state, w, n, r, false))
		r.doing = activity::sheltering;
	else
		r.doing = activity::waiting;
}

void escort(sys::state& state, waters const& w, dcon::navy_id n, fleet_record& r, std::vector<dcon::navy_id> const& invasion_navies) {
	auto here = place_of(state, n);
	std::vector<dcon::navy_id> wards = invasion_navies;
	for(auto nc : state.world.nation_get_navy_control(state.local_player_nation)) {
		auto passengers = nc.get_navy().get_army_transport();
		if(passengers.begin() != passengers.end() && std::find(wards.begin(), wards.end(), nc.get_navy().id) == wards.end())
			wards.push_back(nc.get_navy());
	}
	dcon::navy_id ward;
	float nearest = std::numeric_limits<float>::max();
	for(auto v : wards) {
		if(v == n || !state.world.navy_is_valid(v))
			continue;
		auto at = place_of(state, v);
		auto distance = at == here ? 0.0f : province::direct_distance_km(state, here, at);
		if(!is_sea(state, at))
			distance += 2000.0f; // those at sea need it most
		if(distance < nearest) {
			nearest = distance;
			ward = v;
		}
	}
	if(!ward) {
		if(is_sea(state, here) || state.world.navy_get_path(n).size() > 0)
			go_to_port(state, w, n, r, false);
		r.doing = activity::waiting;
		r.place = heading(state, n);
		return;
	}
	// where they will be next, so as to arrive with them and not behind them
	auto path = state.world.navy_get_path(ward);
	auto to = path.size() > 0 ? path[path.size() - 1] : place_of(state, ward);
	if(!sail_to(state, n, r, to)) {
		auto off = is_sea(state, to) ? dcon::province_id{} : state.world.province_get_port_to(to);
		if(!off || !sail_to(state, n, r, off)) {
			r.doing = activity::waiting;
			return;
		}
	}
	r.doing = activity::following;
}

std::vector<dcon::navy_id> ours_among(sys::state const& state, std::vector<dcon::navy_id> const& navies) {
	auto result = navies;
	std::erase_if(result, [&](dcon::navy_id n) { return !can_command(state, n); });
	return result;
}

void give(sys::state& state, std::vector<dcon::navy_id> const& navies, order kind, std::vector<dcon::province_id> const& points) {
	for(auto n : navies) { // the older army groups would send the ships elsewhere
		if(auto m = state.world.navy_get_automated_army_group_membership_navy(n); m)
			state.remove_navy_from_army_group(state.world.automated_army_group_membership_navy_get_army(m), n);
	}
	remember_game(state);
	for(size_t i = 0; i < navies.size(); ++i) {
		auto n = navies[i];
		auto old = find_record(state, n);
		fleet_record r;
		r.kind = kind;
		r.points = points;
		r.next_point = points.empty() ? 0 : points.size() * i / navies.size(); // several fleets share the route
		r.in_repair = old && old->in_repair && kind != order::port;
		r.ships = ships_of(state, n);
		r.latest = heading(state, n); // whatever it was doing until now is over
		r.place = r.latest;
		fleet_book[n.index()] = std::move(r);
	}
	orders_exist.store(!fleet_book.empty(), std::memory_order::release);
}

} // namespace

bool can_command(sys::state const& state, dcon::navy_id n) {
	return n && state.local_player_nation && state.world.navy_is_valid(n) && military::get_effective_unit_commander(state, n) == state.local_player_nation;
}
bool any_orders() {
	return orders_exist.load(std::memory_order::acquire);
}
bool has_order(sys::state const& state, dcon::navy_id n) {
	std::lock_guard plans{ fronts::plan_lock() };
	return find_record(state, n) != nullptr;
}
fleet_state get_state(sys::state const& state, dcon::navy_id n) {
	std::lock_guard plans{ fronts::plan_lock() };
	auto r = find_record(state, n);
	return r ? fleet_state{ r->kind, r->doing, r->place } : fleet_state{};
}

bool set_patrol(sys::state& state, std::vector<dcon::navy_id> const& navies, std::vector<dcon::province_id> const& provinces) {
	std::lock_guard plans{ fronts::plan_lock() };
	auto fleets = ours_among(state, navies);
	std::vector<dcon::province_id> points;
	for(auto p : provinces) {
		if(is_sea(state, p) && !holds(points, p))
			points.push_back(p);
	}
	if(points.empty() || fleets.empty())
		return false;
	give(state, fleets, order::patrol, points);
	return true;
}

std::vector<dcon::province_id> blockade_stations(sys::state& state, dcon::nation_id owner, dcon::province_id coast) {
	std::lock_guard plans{ fronts::plan_lock() };
	constexpr float coast_length_km = 900.0f;
	std::vector<std::pair<float, dcon::province_id>> found;
	if(!coast)
		return {};
	for(int32_t i = 0; i < state.province_definitions.first_sea_province.index(); ++i) {
		dcon::province_id p{ dcon::province_id::value_base_t(i) };
		auto sea = state.world.province_get_port_to(p);
		auto controller = state.world.province_get_nation_from_province_control(p);
		if(!sea || !controller || !military::are_at_war(state, controller, owner))
			continue;
		auto distance = p == coast ? 0.0f : province::direct_distance_km(state, coast, p);
		if(distance > coast_length_km)
			continue;
		float worth = 1.0f + float(state.world.province_get_building_level(p, uint8_t(economy::province_building_type::naval_base)))
			+ (p == state.world.nation_get_capital(controller) ? 2.0f : 0.0f);
		worth *= 1.0f - 0.7f * distance / coast_length_km;
		if(p == coast)
			worth += 1000.0f; // the one that was clicked comes first
		auto same = std::find_if(found.begin(), found.end(), [&](auto const& f) { return f.second == sea; });
		if(same != found.end())
			same->first += worth;
		else
			found.emplace_back(worth, sea);
	}
	std::sort(found.begin(), found.end(), [](auto const& a, auto const& b) { return a.first != b.first ? a.first > b.first : a.second.index() < b.second.index(); });
	std::vector<dcon::province_id> result;
	for(size_t i = 0; i < found.size() && i < 10; ++i)
		result.push_back(found[i].second);
	return result;
}

bool set_blockade(sys::state& state, std::vector<dcon::navy_id> const& navies, std::vector<dcon::province_id> const& provinces) {
	std::lock_guard plans{ fronts::plan_lock() };
	auto fleets = ours_among(state, navies);
	auto owner = state.local_player_nation;
	auto hostile_coast = [&](dcon::province_id p) {
		auto c = state.world.province_get_nation_from_province_control(p);
		return !is_sea(state, p) && state.world.province_get_port_to(p) && c && military::are_at_war(state, c, owner);
	};
	dcon::province_id coast;
	for(auto p : provinces) {
		if(!coast && hostile_coast(p))
			coast = p;
	}
	for(auto p : provinces) { // the sea in front of it will do as well
		if(coast || !is_sea(state, p))
			continue;
		for(auto adj : state.world.province_get_province_adjacency_as_connected_provinces(p)) {
			auto o = adj.get_connected_provinces(adj.get_connected_provinces(0) == p ? 1 : 0).id;
			if(!coast && hostile_coast(o) && state.world.province_get_port_to(o) == p)
				coast = o;
		}
	}
	if(!coast || fleets.empty())
		return false;
	give(state, fleets, order::blockade, { coast });
	return true;
}

bool set_escort(sys::state& state, std::vector<dcon::navy_id> const& navies) {
	std::lock_guard plans{ fronts::plan_lock() };
	auto fleets = ours_among(state, navies);
	give(state, fleets, order::escort, {});
	return !fleets.empty();
}
bool set_return(sys::state& state, std::vector<dcon::navy_id> const& navies) {
	std::lock_guard plans{ fronts::plan_lock() };
	auto fleets = ours_among(state, navies);
	give(state, fleets, order::port, {});
	return !fleets.empty();
}
void stop(sys::state& state, std::vector<dcon::navy_id> const& navies) {
	std::lock_guard plans{ fronts::plan_lock() };
	for(auto n : ours_among(state, navies)) {
		fleet_book.erase(n.index());
		if(command::can_stop_navy_movement(state, state.local_player_nation, n))
			command::stop_navy_movement(state, state.local_player_nation, n);
	}
	orders_exist.store(!fleet_book.empty(), std::memory_order::release);
}

std::vector<dcon::province_id> stations(sys::state& state, dcon::navy_id n) {
	std::lock_guard plans{ fronts::plan_lock() };
	auto r = find_record(state, n);
	if(!r || r->points.empty())
		return {};
	return r->kind == order::blockade ? blockade_stations(state, state.local_player_nation, r->points[0]) : r->points;
}

void update(sys::state& state, std::vector<dcon::navy_id> const& invasion_navies) {
	std::lock_guard plans{ fronts::plan_lock() };
	remember_game(state);
	std::vector<dcon::navy_id> fleets;
	std::vector<int32_t> gone;
	for(auto& [index, r] : fleet_book) {
		dcon::navy_id n{ dcon::navy_id::value_base_t(index) };
		if(find_record(state, n)) {
			r.ships = ships_of(state, n);
			fleets.push_back(n);
		} else {
			gone.push_back(index);
		}
	}
	for(auto index : gone)
		fleet_book.erase(index);
	orders_exist.store(!fleet_book.empty(), std::memory_order::release);
	if(fleets.empty())
		return;
	std::sort(fleets.begin(), fleets.end(), [](dcon::navy_id a, dcon::navy_id b) { return a.index() < b.index(); });
	auto owner = state.local_player_nation;
	auto w = survey(state, owner);

	std::vector<dcon::navy_id> blockaders; // those that are free to take a station
	for(auto n : fleets) {
		auto& r = fleet_book[n.index()];
		auto here = place_of(state, n);
		if(state.world.navy_get_is_retreating(n)) {
			r.doing = activity::retreating;
			r.place = heading(state, n);
			r.latest = r.place; // where the retreat leads is not the player's doing
			continue;
		}
		if(state.world.navy_get_battle_from_navy_battle_participation(n)) {
			r.doing = activity::fighting;
			r.place = here;
			if((mean_strength(state, n) < beaten_strength || mean_org(state, n) < beaten_org)
					&& !command::can_retreat_from_naval_battle(state, owner, n, military::retreat_type::manual).empty()) {
				command::retreat_from_naval_battle(state, owner, n);
				r.doing = activity::retreating;
			}
			continue;
		}
		if(std::find(invasion_navies.begin(), invasion_navies.end(), n) != invasion_navies.end()) {
			r.doing = activity::invading;
			r.latest = heading(state, n);
			continue;
		}
		auto passengers = state.world.navy_get_army_transport(n);
		if(passengers.begin() != passengers.end() && r.kind != order::port) { // nobody wants them to end up in a sea battle
			r.doing = activity::carrying;
			r.latest = heading(state, n);
			r.place = here;
			continue;
		}
		if(moved_by_hand(state, n, r)) {
			r.doing = activity::by_hand;
			r.place = heading(state, n);
			continue;
		}
		if(r.kind == order::port) {
			if(is_our_port(state, here) && state.world.navy_get_path(n).size() == 0 && (r.latest == here))
				gone.push_back(n.index()); // arrived
			else
				r.doing = go_to_port(state, w, n, r, false) ? activity::to_port : activity::waiting;
			continue;
		}
		if(under_repair(state, w, n, r))
			continue;
		if(r.kind == order::escort) {
			escort(state, w, n, r, invasion_navies);
			continue;
		}
		if(take_shelter(state, w, n, r))
			continue;
		if(r.kind == order::patrol)
			patrol(state, w, n, r);
		else
			blockaders.push_back(n);
	}

	// Fleets that blockade the same stretch of coast share it out: whoever is at a station already keeps it
	while(!blockaders.empty()) {
		auto coast = fleet_book[blockaders[0].index()].points[0];
		auto open = blockade_stations(state, owner, coast);
		std::vector<dcon::navy_id> group;
		std::erase_if(blockaders, [&](dcon::navy_id n) {
			auto theirs = fleet_book[n.index()].points[0];
			bool same = theirs == coast || (!open.empty() && holds(open, state.world.province_get_port_to(theirs)));
			if(same)
				group.push_back(n);
			return same;
		});
		if(open.empty()) { // peace, or the coast has fallen
			for(auto n : group) {
				auto& r = fleet_book[n.index()];
				r.kind = order::port;
				r.doing = go_to_port(state, w, n, r, false) ? activity::to_port : activity::waiting;
			}
			continue;
		}
		if(open.size() > group.size())
			open.resize(group.size());
		auto wanted = open;
		auto man = [&](dcon::navy_id n, dcon::province_id station) {
			auto& r = fleet_book[n.index()];
			auto here = place_of(state, n);
			if(w.enemy(station) > 0.0f && engage(state, w, n, r, { station }))
				return true;
			if(w.enemy(station) > fighting_value(state, n) * avoid_odds) {
				r.doing = go_to_port(state, w, n, r, false) ? activity::sheltering : activity::waiting;
				return true;
			}
			if(!sail_to(state, n, r, station))
				return false;
			r.doing = here == station ? activity::on_station : activity::sailing;
			return true;
		};
		std::erase_if(group, [&](dcon::navy_id n) {
			auto to = heading(state, n);
			if(!holds(open, to) || !man(n, to))
				return false;
			std::erase(open, to);
			return true;
		});
		while(!group.empty()) {
			if(open.empty())
				open = wanted; // more fleets than stations: double up
			auto station = open.front();
			open.erase(open.begin());
			auto n = *std::min_element(group.begin(), group.end(), [&](dcon::navy_id a, dcon::navy_id b) {
				auto da = place_of(state, a) == station ? 0.0f : province::direct_distance_km(state, place_of(state, a), station);
				auto db = place_of(state, b) == station ? 0.0f : province::direct_distance_km(state, place_of(state, b), station);
				return da != db ? da < db : a.index() < b.index();
			});
			std::erase(group, n);
			if(!man(n, station))
				fleet_book[n.index()].doing = activity::waiting;
		}
	}
	for(auto index : gone)
		fleet_book.erase(index);
	orders_exist.store(!fleet_book.empty(), std::memory_order::release);
}

namespace {
constexpr uint32_t format = 1;
template<typename T>
void put(std::vector<uint8_t>& to, T const& v) {
	auto p = reinterpret_cast<uint8_t const*>(&v);
	to.insert(to.end(), p, p + sizeof(T));
}
struct reader {
	uint8_t const* at;
	uint8_t const* end;
	bool good = true;
	template<typename T>
	T get() {
		T v{};
		if(size_t(end - at) < sizeof(T)) {
			good = false;
			at = end;
			return v;
		}
		std::memcpy(&v, at, sizeof(T));
		at += sizeof(T);
		return v;
	}
	int32_t index(int32_t below) { // -1: none
		auto i = get<int32_t>();
		if(i < -1 || i >= below)
			good = false;
		return good ? i : -1;
	}
};
dcon::province_id province_at(int32_t i) {
	return i < 0 ? dcon::province_id{} : dcon::province_id{ dcon::province_id::value_base_t(i) };
}
} // namespace

std::vector<uint8_t> write(sys::state const& state) {
	std::lock_guard plans{ fronts::plan_lock() };
	std::vector<uint8_t> r;
	if(fleet_book.empty() || book_seed != state.game_seed)
		return r;
	put(r, format);
	put(r, uint32_t(fleet_book.size()));
	std::vector<int32_t> navies; // in the same order every time
	for(auto& entry : fleet_book)
		navies.push_back(entry.first);
	std::sort(navies.begin(), navies.end());
	for(auto navy : navies) {
		auto& f = fleet_book[navy];
		put(r, navy);
		put(r, uint8_t(f.kind));
		put(r, uint8_t(f.doing));
		put(r, int32_t(f.place.index()));
		put(r, uint32_t(f.points.size()));
		for(auto p : f.points)
			put(r, int32_t(p.index()));
		put(r, uint32_t(f.next_point));
		put(r, uint8_t((f.forward ? 1 : 0) | (f.in_repair ? 2 : 0)));
		put(r, f.best_health);
		put(r, f.days_without_progress);
		put(r, uint32_t(f.ships.size()));
		for(auto s : f.ships)
			put(r, int32_t(s.index()));
		put(r, int32_t(f.latest.index()));
		put(r, int32_t(f.previous.index()));
		put(r, f.hands_off_until.value);
	}
	return r;
}
void forget() {
	std::lock_guard plans{ fronts::plan_lock() };
	fleet_book.clear();
	orders_exist.store(false, std::memory_order::release);
}
bool read(sys::state const& state, uint8_t const* from, uint8_t const* end) {
	reader in{ from, end };
	if(in.get<uint32_t>() != format)
		return false;
	auto provinces = int32_t(state.world.province_size());
	std::unordered_map<int32_t, fleet_record> found;
	auto n = in.get<uint32_t>();
	for(uint32_t i = 0; i < n && in.good; ++i) {
		auto navy = in.index(int32_t(state.world.navy_size()));
		fleet_record f;
		auto kind = in.get<uint8_t>();
		auto doing = in.get<uint8_t>();
		in.good = in.good && kind <= uint8_t(order::port) && doing <= uint8_t(activity::invading);
		f.kind = order(kind);
		f.doing = activity(doing);
		f.place = province_at(in.index(provinces));
		auto points = in.get<uint32_t>();
		for(uint32_t k = 0; k < points && in.good; ++k)
			f.points.push_back(province_at(in.index(provinces)));
		f.next_point = in.get<uint32_t>();
		if(f.next_point >= std::max<size_t>(1, f.points.size()))
			in.good = false;
		auto bits = in.get<uint8_t>();
		f.forward = (bits & 1) != 0;
		f.in_repair = (bits & 2) != 0;
		f.best_health = in.get<float>();
		f.days_without_progress = in.get<int32_t>();
		auto ships = in.get<uint32_t>();
		for(uint32_t k = 0; k < ships && in.good; ++k) {
			if(auto s = in.index(int32_t(state.world.ship_size())); s >= 0)
				f.ships.push_back(dcon::ship_id{ dcon::ship_id::value_base_t(s) });
		}
		f.latest = province_at(in.index(provinces));
		f.previous = province_at(in.index(provinces));
		f.hands_off_until.value = in.get<uint16_t>();
		if(navy >= 0)
			found[navy] = std::move(f);
	}
	if(!in.good)
		return false;
	std::lock_guard plans{ fronts::plan_lock() };
	fleet_book = std::move(found);
	book_seed = state.game_seed;
	book_date = state.current_date;
	orders_exist.store(!fleet_book.empty(), std::memory_order::release);
	return true;
}

}
