#include "map.hpp"
#include "focus_tree.hpp"
#include "fronts.hpp"
#include "fleets.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <mutex>
#include <thread>
#include <tuple>
#include <unordered_map>

#include "ai.hpp"
#include "ai_campaign_values.hpp"
#include "commands.hpp"
#include "constants.hpp"
#include "dcon_generated.hpp"
#include "demographics.hpp"
#include "military.hpp"
#include "province.hpp"
#include "system_state.hpp"

namespace military::fronts {

static void forget_strength(sys::state& state, dcon::battle_front_id f);
static void update_garrison(sys::state& state, dcon::battle_front_id f);
static void end_garrison(sys::state& state, dcon::battle_front_id f);
static std::unordered_map<int32_t, std::vector<dcon::province_id>> posts_of_garrison; // as of the last day planned, by front

namespace {

constexpr float minimum_org_to_attack = 0.5f;
constexpr float minimum_strength_to_attack = 0.4f; // average regiment strength
constexpr uint8_t stance_mask = 0x07;
constexpr uint8_t spearhead_bit = 0x08; // these share the byte with the stance
constexpr uint8_t invasion_bit = 0x10;
constexpr int32_t marshal_shift = 5; // the three highest bits
constexpr int32_t manual_rest_days = 5;

// What we told each army last. An army on its way to anywhere else was sent there by the player, and the plan leaves it alone until it
// has arrived and had a few days there. Not saved: after loading, armies on the march simply finish their march first.
struct order_record {
	dcon::province_id latest;
	dcon::province_id previous; // the latest order may still be on its way to the game thread
	sys::date hands_off_until;
};
std::unordered_map<int32_t, order_record> order_book;
std::unordered_map<int32_t, order_record> navy_order_book;
std::vector<dcon::navy_id> navies_in_use; // by the invasions updated so far today

// Finding the front line walks over every province, and it is asked for many times a day
struct cached_line {
	std::vector<dcon::province_id> provinces;
	sys::date date;
	uint32_t seed = 0;
	uint32_t revision = 0;
	std::chrono::steady_clock::time_point time{};
};
std::unordered_map<int32_t, cached_line> whole_line_cache;
std::unordered_map<int32_t, cached_line> line_cache;
uint32_t plan_revision = 1;
bool is_fresh(sys::state const& state, cached_line const& c) {
	return c.date == state.current_date && c.seed == state.game_seed && c.revision == plan_revision
		&& std::chrono::steady_clock::now() - c.time < std::chrono::milliseconds(400);
}
void remember(sys::state const& state, cached_line& c, std::vector<dcon::province_id> const& provinces) {
	c = cached_line{ provinces, state.current_date, state.game_seed, plan_revision, std::chrono::steady_clock::now() };
}

template<typename F>
void for_each_land_neighbor(sys::state const& state, dcon::province_id p, F&& func) {
	for(auto adj : state.world.province_get_province_adjacency_as_connected_provinces(p)) {
		if((adj.get_type() & (province::border::impassible_bit | province::border::coastal_bit)) != 0)
			continue;
		auto other = adj.get_connected_provinces(adj.get_connected_provinces(0) == p ? 1 : 0);
		if(other.id.index() < state.province_definitions.first_sea_province.index())
			func(other.id);
	}
}

bool is_land(sys::state const& state, dcon::province_id p) {
	return p && p.index() < state.province_definitions.first_sea_province.index();
}

// a province our armies may stand in to hold the line
bool is_friendly(sys::state const& state, dcon::nation_id owner, dcon::province_id p) {
	auto controller = state.world.province_get_nation_from_province_control(p);
	if(!controller)
		return false;
	if(controller == owner)
		return true;
	return military::are_on_same_side_in_common_war(state, controller, owner) && !military::are_at_war(state, controller, owner);
}

} // namespace
float average_strength(sys::state const& state, dcon::army_id a) {
	float total = 0.0f;
	int32_t count = 0;
	for(auto r : state.world.army_get_army_membership(a)) {
		total += r.get_regiment().get_strength();
		++count;
	}
	return count > 0 ? total / float(count) : 0.0f;
}

float average_org(sys::state const& state, dcon::army_id a) {
	float total = 0.0f;
	int32_t count = 0;
	for(auto r : state.world.army_get_army_membership(a)) {
		total += r.get_regiment().get_org();
		++count;
	}
	return count > 0 ? total / float(count) : 0.0f;
}
namespace {

float regiments_equivalent(sys::state const& state, dcon::army_id a) {
	float total = 0.0f;
	for(auto r : state.world.army_get_army_membership(a))
		total += r.get_regiment().get_strength();
	return total;
}

float regiment_count(sys::state const& state, dcon::army_id a) {
	auto m = state.world.army_get_army_membership(a);
	return float(m.end() - m.begin());
}

// Fighting value: the AI's own estimates, so that technology, generals and composition all count. These estimates return 0 when
// the AI is disabled by cheat, in which case we fall back to the plain number of men.
float attack_value(sys::state& state, dcon::army_id a) {
	auto v = ai::estimate_army_offensive_strength(state, a);
	if(v <= 0.0f)
		v = regiments_equivalent(state, a);
	return v * (1.0f + 0.05f * float(state.world.army_get_planning(a)));
}
float defense_value(sys::state& state, dcon::army_id a) {
	auto v = ai::estimate_army_defensive_strength(state, a);
	return v > 0.0f ? v : regiments_equivalent(state, a);
}

// The provinces in sight on the day of the plan. The map keeps such a list as well, but only as new as the last picture that was drawn, and none
// at all while nothing is drawn
struct {
	std::vector<bool> provinces; // empty: everything
	sys::date day;
	uint32_t seed = 0;
	uint32_t load = 0;
	dcon::nation_id nation;
} sight;
void look_around(sys::state const& state) {
	auto us = state.local_player_nation;
	if(sight.day == state.current_date && sight.seed == state.game_seed && sight.load == focus_tree::games_loaded.load() && sight.nation == us)
		return;
	sight.day = state.current_date;
	sight.seed = state.game_seed;
	sight.load = focus_tree::games_loaded.load();
	sight.nation = us;
	sight.provinces = map::provinces_in_sight(state, us);
}
bool is_visible(sys::state const& state, dcon::province_id p) {
	look_around(state);
	auto idx = province::to_map_id(p);
	return idx >= sight.provinces.size() || sight.provinces[idx];
}

float hostile_value_in(sys::state& state, dcon::nation_id owner, dcon::province_id p) {
	if(!is_visible(state, p))
		return 0.0f;
	float total = 0.0f;
	for(auto al : state.world.province_get_army_location(p)) {
		auto c = al.get_army().get_controller_from_army_control();
		if((!c || military::are_at_war(state, c, owner)) && !al.get_army().get_is_retreating())
			total += defense_value(state, al.get_army());
	}
	return total;
}

bool can_receive_orders(sys::state const& state, dcon::army_id a) {
	return !state.world.army_get_battle_from_army_battle_participation(a)
		&& !state.world.army_get_navy_from_army_transport(a)
		&& !state.world.army_get_is_retreating(a)
		&& !state.world.army_get_black_flag(a);
}

bool is_moving(sys::state const& state, dcon::army_id a) {
	return state.world.army_get_path(a).size() > 0;
}

dcon::province_id destination(sys::state const& state, dcon::army_id a) {
	auto path = state.world.army_get_path(a);
	return path.size() > 0 ? path[0] : state.world.army_get_location_from_army_location(a);
}

bool order_move(sys::state& state, dcon::nation_id owner, dcon::army_id a, dcon::province_id to) {
	if(destination(state, a) == to) {
		auto& record = order_book[a.index()];
		record.previous = record.latest;
		record.latest = to;
		return true;
	}
	if(command::can_move_army(state, owner, a, to, true).empty())
		return false;
	command::move_army(state, owner, a, to, true);
	auto& record = order_book[a.index()];
	record.previous = record.latest;
	record.latest = to;
	return true;
}

} // namespace
bool under_manual_orders(sys::state& state, dcon::army_id a) {
	std::lock_guard plans{ plan_lock() };
	auto it = order_book.find(a.index());
	if(is_moving(state, a)) {
		auto to = destination(state, a);
		if(it != order_book.end() && (it->second.latest == to || it->second.previous == to))
			return false;
		order_book[a.index()].hands_off_until = state.current_date + manual_rest_days;
		return true;
	}
	return it != order_book.end() && it->second.hands_off_until && state.current_date < it->second.hands_off_until;
}
namespace {

bool contains(std::vector<dcon::province_id> const& v, dcon::province_id p) {
	return std::find(v.begin(), v.end(), p) != v.end();
}

struct position {
	dcon::province_id province;
	float weight = 1.0f;
	float desired = 0.0f; // regiments
	float assigned = 0.0f;
	float capacity = 0.0f;
};

// Spreads armies over the given positions. Armies that already hold a position they are needed at do not move, otherwise the line
// would shuffle around every day and nobody would ever dig in.
void man_positions(sys::state& state, dcon::nation_id owner, std::vector<dcon::army_id>& armies, std::vector<position>& positions) {
	if(positions.empty() || armies.empty())
		return;

	float total_regiments = 0.0f;
	for(auto a : armies)
		total_regiments += regiment_count(state, a);
	float total_weight = 0.0f;
	for(auto& p : positions)
		total_weight += p.weight;
	for(auto& p : positions)
		p.desired = std::max(1.0f, std::min(total_regiments * p.weight / total_weight, p.capacity));

	auto find_position = [&](dcon::province_id p) -> position* {
		for(auto& pos : positions) {
			if(pos.province == p)
				return &pos;
		}
		return nullptr;
	};

	std::sort(armies.begin(), armies.end(), [&](dcon::army_id a, dcon::army_id b) {
		auto ra = regiment_count(state, a);
		auto rb = regiment_count(state, b);
		return ra != rb ? ra > rb : a.index() < b.index();
	});

	std::vector<dcon::army_id> unassigned;
	for(auto a : armies) {
		auto count = regiment_count(state, a);
		auto pos = find_position(destination(state, a));
		// keep it if it is the first one here, or if at least half of it is still wanted
		if(pos && (pos->assigned == 0.0f || pos->assigned + count * 0.5f <= pos->desired))
			pos->assigned += count;
		else
			unassigned.push_back(a);
	}

	for(auto a : unassigned) {
		auto from = state.world.army_get_location_from_army_location(a);
		auto count = regiment_count(state, a);
		std::vector<std::pair<float, size_t>> options;
		options.reserve(positions.size());
		for(size_t i = 0; i < positions.size(); ++i) {
			auto& p = positions[i];
			float need = (p.desired - p.assigned) / p.desired; // 1 = empty, 0 = satisfied, below 0 = crowded
			float distance = province::direct_distance_km(state, from, p.province);
			options.emplace_back(need - distance / 1500.0f, i);
		}
		std::sort(options.begin(), options.end(), [](auto const& l, auto const& r) { return l.first > r.first; });
		// path finding is the expensive part, so only try the best few
		for(size_t i = 0; i < options.size() && i < 6; ++i) {
			auto& p = positions[options[i].second];
			if(order_move(state, owner, a, p.province)) {
				p.assigned += count;
				break;
			}
		}
	}
}

float odds_required(stance s) {
	switch(s) {
	case stance::cautious: return 2.0f;
	case stance::balanced: return 1.3f;
	case stance::aggressive: return 0.8f;
	default: return std::numeric_limits<float>::max();
	}
}

void clean_up(sys::state& state, dcon::battle_front_id f) {
	auto owner = state.world.battle_front_get_owner(f);
	std::vector<dcon::army_id> gone;
	for(auto m : state.world.battle_front_get_battle_front_membership(f)) {
		if(military::get_effective_unit_commander(state, m.get_army()) != owner || m.get_army().get_is_ai_controlled())
			gone.push_back(m.get_army());
	}
	for(auto a : gone)
		state.world.delete_battle_front_membership(state.world.army_get_battle_front_membership(a));

	// objectives that have been taken are finished
	auto targets = state.world.battle_front_get_offensive_targets(f);
	std::vector<dcon::province_id> done;
	for(auto p : targets) {
		auto controller = state.world.province_get_nation_from_province_control(p);
		if(controller && !is_hostile_for_front(state, f, controller)) // without a controller it is in rebel hands and still to be taken
			done.push_back(p);
	}
	for(auto p : done)
		targets.remove_unique(p);
	if(!done.empty() && targets.size() == 0) { // the plan is complete: hold what was won
		state.world.battle_front_set_executing(f, false);
		state.world.battle_front_set_stance(f, uint8_t(state.world.battle_front_get_stance(f) & ~spearhead_bit));
	}
}

} // namespace

static bool is_hostile(sys::state& state, dcon::nation_id owner, dcon::nation_id target, dcon::nation_id controller) {
	if(!controller || !target || target == owner) // a garrison has no enemy of its own
		return false;
	if(controller == target)
		return true;
	// once the shooting starts, the target's co-belligerents and subjects are part of the same front
	if(target && military::are_at_war(state, owner, target)) {
		return military::are_at_war(state, owner, controller)
			&& (military::are_on_same_side_in_common_war(state, controller, target)
				|| state.world.overlord_get_ruler(state.world.nation_get_overlord_as_subject(controller)) == target);
	}
	return false;
}

// the stretch of border a front faces, before a marshal divides it
bool is_hostile_for_front(sys::state& state, dcon::battle_front_id f, dcon::nation_id controller) {
	return is_hostile(state, state.world.battle_front_get_owner(f), state.world.battle_front_get_target(f), controller);
}

// the whole stretch of the border with the target that lies nearest to the anchor
static std::vector<dcon::province_id> compute_whole_line(sys::state& state, dcon::nation_id owner, dcon::nation_id target, dcon::province_id anchor) {
	if(!target || target == owner) // an army without orders, or a garrison
		return {};

	std::vector<dcon::province_id> border;
	std::vector<std::vector<dcon::province_id>> facing;
	for(int32_t i = 0; i < state.province_definitions.first_sea_province.index(); ++i) {
		dcon::province_id p{ dcon::province_id::value_base_t(i) };
		if(!is_friendly(state, owner, p))
			continue;
		std::vector<dcon::province_id> enemies;
		for_each_land_neighbor(state, p, [&](dcon::province_id o) {
			if(is_hostile(state, owner, target, state.world.province_get_nation_from_province_control(o)))
				enemies.push_back(o);
		});
		if(!enemies.empty()) {
			border.push_back(p);
			facing.push_back(std::move(enemies));
		}
	}
	if(border.empty())
		return border;

	// Split the border into connected sections: provinces belong together if they touch, or face the same enemy province.
	std::vector<int32_t> section(border.size(), -1);
	int32_t sections = 0;
	for(size_t i = 0; i < border.size(); ++i) {
		if(section[i] != -1)
			continue;
		std::vector<size_t> queue{ i };
		section[i] = sections;
		while(!queue.empty()) {
			auto c = queue.back();
			queue.pop_back();
			for(size_t j = 0; j < border.size(); ++j) {
				if(section[j] != -1)
					continue;
				bool linked = false;
				for_each_land_neighbor(state, border[c], [&](dcon::province_id o) { linked = linked || o == border[j]; });
				for(auto e : facing[c])
					linked = linked || contains(facing[j], e);
				if(linked) {
					section[j] = sections;
					queue.push_back(j);
				}
			}
		}
		++sections;
	}

	// Pick the section nearest to where the front was last seen, so that a front follows its own stretch of the border.
	size_t best = 0;
	float best_distance = std::numeric_limits<float>::max();
	for(size_t i = 0; i < border.size(); ++i) {
		float d = anchor ? province::direct_distance_km(state, anchor, border[i]) : 0.0f;
		for(auto e : facing[i])
			d = anchor == e ? 0.0f : d;
		if(d < best_distance) {
			best_distance = d;
			best = i;
		}
	}
	std::vector<dcon::province_id> result;
	for(size_t i = 0; i < border.size(); ++i) {
		if(section[i] == section[best])
			result.push_back(border[i]);
	}
	return result;
}

static std::vector<dcon::province_id> compute_whole_line(sys::state& state, dcon::battle_front_id f) {
	return compute_whole_line(state, state.world.battle_front_get_owner(f), state.world.battle_front_get_target(f), state.world.battle_front_get_anchor(f));
}
static std::vector<dcon::province_id> whole_line(sys::state& state, dcon::battle_front_id f) {
	auto& cache = whole_line_cache[f.index()];
	if(!is_fresh(state, cache))
		remember(state, cache, compute_whole_line(state, f));
	return cache.provinces;
}

// where a province lies along a line whose ends are the two provinces furthest apart
struct line_axis {
	glm::vec3 origin{ 0.0f };
	glm::vec3 direction{ 1.0f, 0.0f, 0.0f };
	line_axis(sys::state const& state, std::vector<dcon::province_id> const& line) {
		if(line.empty())
			return;
		auto at = [&](dcon::province_id p) { return state.world.province_get_mid_point_b(p); };
		auto furthest_from = [&](dcon::province_id p) {
			return *std::min_element(line.begin(), line.end(), [&](dcon::province_id a, dcon::province_id b) { return glm::dot(at(a), at(p)) < glm::dot(at(b), at(p)); });
		};
		auto one = furthest_from(line[0]);
		auto two = furthest_from(one);
		if(two.index() < one.index()) // the same way round every day
			std::swap(one, two);
		origin = at(one);
		if(one != two)
			direction = at(two) - at(one);
	}
	float operator()(sys::state const& state, dcon::province_id p) const {
		return glm::dot(state.world.province_get_mid_point_b(p) - origin, direction);
	}
};

// Under a marshal every army holds a sector of its own, as long as its share of the regiments
std::vector<dcon::province_id> compute_front_line(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	if(is_invasion(state, f) || is_garrison(state, f))
		return {};
	auto marshal = marshal_of(state, f);
	if(marshal == 0)
		return whole_line(state, f);
	auto& cache = line_cache[f.index()];
	if(is_fresh(state, cache))
		return cache.provinces;

	auto line = whole_line(state, f);
	std::vector<dcon::battle_front_id> here;
	for(auto o : fronts_of_marshal(state, marshal)) {
		if(o == f || (!line.empty() && contains(whole_line(state, o), line[0])))
			here.push_back(o);
	}
	if(here.size() > 1 && line.size() > 1) {
		line_axis axis(state, line);
		std::sort(line.begin(), line.end(), [&](dcon::province_id a, dcon::province_id b) { return axis(state, a) < axis(state, b); });
		std::sort(here.begin(), here.end(), [&](dcon::battle_front_id a, dcon::battle_front_id b) {
			auto pa = axis(state, state.world.battle_front_get_anchor(a));
			auto pb = axis(state, state.world.battle_front_get_anchor(b));
			return pa != pb ? pa < pb : a.index() < b.index();
		});
		std::vector<float> share;
		float total = 0.0f;
		for(auto o : here) {
			float regiments = 1.0f;
			for(auto m : state.world.battle_front_get_battle_front_membership(o))
				regiments += regiment_count(state, m.get_army());
			share.push_back(regiments);
			total += regiments;
		}
		float before = 0.0f;
		size_t mine = 0;
		for(size_t i = 0; here[i] != f; ++i)
			before += share[++mine - 1];
		auto count = float(line.size());
		auto first = std::min(size_t(before / total * count + 0.5f), line.size() - 1);
		auto last = std::clamp(size_t((before + share[mine]) / total * count + 0.5f), first + 1, line.size());
		line = std::vector<dcon::province_id>(line.begin() + first, line.begin() + last);
	}
	remember(state, cache, line);
	return line;
}

offensive_plan compute_offensive(sys::state& state, dcon::battle_front_id f, std::vector<dcon::province_id> const& line) {
	std::lock_guard plans{ plan_lock() };
	offensive_plan plan;
	auto targets = state.world.battle_front_get_offensive_targets(f);
	if(targets.size() == 0 || line.empty())
		return plan;

	// breadth first from the whole line, through hostile land only
	std::vector<dcon::province_id> queue(line.begin(), line.end());
	std::vector<dcon::province_id> came_from(state.world.province_size());
	std::vector<int32_t> steps(state.world.province_size(), -1);
	for(auto p : line)
		steps[p.index()] = 0;
	for(size_t i = 0; i < queue.size(); ++i) {
		for_each_land_neighbor(state, queue[i], [&](dcon::province_id o) {
			if(steps[o.index()] != -1 || !is_hostile_for_front(state, f, state.world.province_get_nation_from_province_control(o)))
				return;
			steps[o.index()] = steps[queue[i].index()] + 1;
			came_from[o.index()] = queue[i];
			queue.push_back(o);
		});
	}

	std::vector<bool> in_area(state.world.province_size(), false);
	auto add = [&](dcon::province_id p) {
		if(!in_area[p.index()]) {
			in_area[p.index()] = true;
			plan.area.push_back(p);
		}
	};
	int32_t depth = 0;
	for(auto t : targets) {
		if(steps[t.index()] <= 0)
			continue; // no way there over land
		depth = std::max(depth, steps[t.index()]);
		auto p = t;
		while(steps[p.index()] > 0) {
			add(p);
			p = came_from[p.index()];
		}
		if(!contains(plan.starts, p))
			plan.starts.push_back(p);
	}
	plan.route = plan.area;
	if(plan.area.empty() || is_spearhead(state, f))
		return plan;

	// A line is advanced to on its whole width: take in what lies between the routes. A single objective gets some elbow room.
	bool single = targets.size() == 1;
	for(int32_t pass = 0; pass < 3; ++pass) {
		std::vector<dcon::province_id> more;
		for(auto p : queue) {
			if(steps[p.index()] <= 0 || steps[p.index()] > depth || in_area[p.index()])
				continue;
			int32_t touching = 0;
			for_each_land_neighbor(state, p, [&](dcon::province_id o) { touching += in_area[o.index()] ? 1 : 0; });
			if(touching >= 2 || (single && pass == 0 && touching >= 1 && steps[p.index()] == 1))
				more.push_back(p);
		}
		if(more.empty() || (single && pass > 0))
			break;
		for(auto p : more)
			add(p);
	}
	return plan;
}

static int32_t armies_in(sys::state& state, dcon::battle_front_id f) {
	int32_t count = 0;
	for([[maybe_unused]] auto m : state.world.battle_front_get_battle_front_membership(f))
		++count;
	return count;
}

// ---------------------------------------------------------------- naval invasions

static dcon::province_id sea_off(sys::state const& state, dcon::province_id coast) {
	return state.world.province_get_port_to(coast);
}
static dcon::province_id location_of(sys::state const& state, dcon::army_id a) {
	return state.world.army_get_location_from_army_location(a);
}
static dcon::province_id location_of(sys::state const& state, dcon::navy_id n) {
	return state.world.navy_get_location_from_navy_location(n);
}

static bool navy_under_manual_orders(sys::state& state, dcon::navy_id n) {
	auto path = state.world.navy_get_path(n);
	auto it = navy_order_book.find(n.index());
	if(path.size() > 0) {
		if(it != navy_order_book.end() && (it->second.latest == path[0] || it->second.previous == path[0]))
			return false;
		navy_order_book[n.index()].hands_off_until = state.current_date + manual_rest_days;
		return true;
	}
	return it != navy_order_book.end() && it->second.hands_off_until && state.current_date < it->second.hands_off_until;
}
static bool navy_can_serve(sys::state& state, dcon::nation_id owner, dcon::navy_id n) {
	return military::get_effective_unit_commander(state, n) == owner && !state.world.navy_get_battle_from_navy_battle_participation(n)
		&& !state.world.navy_get_is_retreating(n) && military::transport_capacity(state, n) > 0;
}
static bool order_sail(sys::state& state, dcon::nation_id owner, dcon::navy_id n, dcon::province_id to) {
	auto path = state.world.navy_get_path(n);
	auto& record = navy_order_book[n.index()];
	if((path.size() > 0 ? path[0] : location_of(state, n)) != to) {
		if(command::can_move_navy(state, owner, n, to, true).empty())
			return false;
		command::move_navy(state, owner, n, to, true);
	}
	record.previous = record.latest;
	record.latest = to;
	return true;
}

static std::vector<dcon::navy_id> transport_navies(sys::state& state, dcon::nation_id owner) {
	std::vector<dcon::navy_id> result;
	for(auto n : state.world.in_navy) {
		if(!n.is_valid() || !navy_can_serve(state, owner, n))
			continue;
		auto passengers = n.get_army_transport();
		if(passengers.begin() != passengers.end() || !fleets::has_order(state, n)) // a fleet with orders of its own has other things to do
			result.push_back(n);
	}
	return result;
}

static float sea_distance(sys::state const& state, std::vector<dcon::province_id> const& path, dcon::province_id from) {
	float total = 0.0f;
	for(size_t i = path.size(); i-- > 0;) { // the destination comes first
		total += province::direct_distance_km(state, from, path[i]);
		from = path[i];
	}
	return total;
}

bool is_invasion(sys::state const& state, dcon::battle_front_id f) {
	return (state.world.battle_front_get_stance(f) & invasion_bit) != 0;
}

std::vector<dcon::province_id> invasion_route(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	auto targets = state.world.battle_front_get_offensive_targets(f);
	auto port = state.world.battle_front_get_anchor(f);
	if(targets.size() == 0 || !port)
		return {};
	auto beach = targets[0];
	std::vector<dcon::province_id> route{ port };
	auto path = province::make_naval_unit_path(state, port, sea_off(state, beach), state.world.battle_front_get_owner(f));
	route.insert(route.end(), path.rbegin(), path.rend());
	route.push_back(beach);
	return route;
}

invasion_state get_invasion_state(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	invasion_state result;
	if(!f || !state.world.battle_front_is_valid(f))
		return result;
	auto owner = state.world.battle_front_get_owner(f);
	auto port = state.world.battle_front_get_anchor(f);
	auto targets = state.world.battle_front_get_offensive_targets(f);
	auto beach = targets.size() > 0 ? targets[0] : dcon::province_id{};
	int32_t room_at_port = 0;
	for(auto n : transport_navies(state, owner)) {
		result.transports += military::transport_capacity(state, n);
		if(location_of(state, n) == port)
			room_at_port += military::free_transport_capacity(state, n);
	}
	auto target = state.world.battle_front_get_target(f);
	result.outgunned = target && ai::estimate_naval_strength(state, target) > ai::estimate_naval_strength(state, owner);
	int32_t smallest = std::numeric_limits<int32_t>::max();
	int32_t aboard = 0, ashore = 0, sailing = 0;
	for(auto m : state.world.battle_front_get_battle_front_membership(f)) {
		auto a = m.get_army().id;
		auto size = int32_t(regiment_count(state, a));
		++result.armies;
		result.transports_needed = std::max(result.transports_needed, size);
		if(auto ship = state.world.army_get_navy_from_army_transport(a); ship) {
			++aboard;
			++result.in_place;
			if(location_of(state, ship) != port)
				++sailing;
		} else if(beach && location_of(state, a) == beach) {
			++ashore;
			++result.in_place;
		} else {
			smallest = std::min(smallest, size);
			if(location_of(state, a) == port)
				++result.in_place;
		}
	}
	if(!beach)
		result.phase = invasion_phase::called_off;
	else if(ashore > 0)
		result.phase = invasion_phase::landing;
	else if(sailing > 0)
		result.phase = invasion_phase::at_sea;
	else if(aboard > 0)
		result.phase = invasion_phase::boarding;
	else if(result.armies > 0 && smallest > result.transports)
		result.phase = invasion_phase::no_ships;
	else if(result.armies > 0 && result.in_place == result.armies)
		result.phase = room_at_port < smallest ? invasion_phase::awaiting_ships
			: (state.world.battle_front_get_executing(f) ? invasion_phase::boarding : invasion_phase::ready);
	return result;
}

// The quickest way may lead through the enemy. Then the army goes by a safe one if there is any, step by step.
static std::vector<dcon::province_id> safe_way(sys::state& state, dcon::nation_id owner, dcon::army_id a, dcon::province_id to) {
	auto way = command::can_move_army(state, owner, a, to, true);
	if(std::any_of(way.begin(), way.end(), [&](dcon::province_id p) { return is_enemy_province(state, p); }))
		way = province::make_safe_land_path(state, location_of(state, a), to, owner);
	return way;
}
static bool order_safe_move(sys::state& state, dcon::nation_id owner, dcon::army_id a, dcon::province_id to) {
	if(is_moving(state, a))
		return true; // on a leg of its way already
	auto quick = command::can_move_army(state, owner, a, to, true);
	auto way = safe_way(state, owner, a, to);
	if(way.empty())
		return false;
	return order_move(state, owner, a, way == quick ? to : way.back());
}

static std::atomic<uint8_t>& settling(dcon::battle_front_id f);
// Looks only at where everybody is today, so it carries on by itself after a battle, a loaded game or a change of plan.
static void update_invasion(sys::state& state, dcon::battle_front_id f) {
	auto owner = state.world.battle_front_get_owner(f);
	auto target = state.world.battle_front_get_target(f);
	auto port = state.world.battle_front_get_anchor(f);
	auto targets = state.world.battle_front_get_offensive_targets(f);
	auto beach = targets.size() > 0 ? targets[0] : dcon::province_id{};

	std::vector<dcon::army_id> gone;
	std::vector<dcon::army_id> waiting; // on our side of the sea
	std::vector<dcon::army_id> aboard;
	std::vector<dcon::army_id> ashore;
	for(auto m : state.world.battle_front_get_battle_front_membership(f)) {
		auto a = m.get_army().id;
		if(military::get_effective_unit_commander(state, a) != owner || state.world.army_get_is_ai_controlled(a))
			gone.push_back(a);
		else if(state.world.army_get_navy_from_army_transport(a))
			aboard.push_back(a);
		else if(beach && location_of(state, a) == beach)
			ashore.push_back(a);
		else if(can_receive_orders(state, a))
			waiting.push_back(a);
	}
	for(auto a : gone)
		state.world.delete_battle_front_membership(state.world.army_get_battle_front_membership(a));

	auto holder = beach ? state.world.province_get_nation_from_province_control(beach) : dcon::nation_id{};
	bool beach_is_ours = beach && is_friendly(state, owner, beach);
	if(beach && holder && !beach_is_ours && !is_hostile_for_front(state, f, holder)) { // peace, or somebody else took it
		targets.clear();
		beach = dcon::province_id{};
	}
	bool at_war = military::are_at_war(state, owner, target);
	if(!at_war)
		state.world.battle_front_set_executing(f, false);
	bool go = beach && at_war && state.world.battle_front_get_executing(f);

	if(beach_is_ours && !ashore.empty()) { // the bridgehead becomes an ordinary front, and later waves join it
		dcon::battle_front_id inland;
		for(auto o : list_fronts(state)) {
			if(!is_invasion(state, o) && state.world.battle_front_get_target(o) == target && contains(whole_line(state, o), beach))
				inland = o;
		}
		size_t members = 0;
		for([[maybe_unused]] auto m : state.world.battle_front_get_battle_front_membership(f))
			++members;
		if(!inland && members == ashore.size()) { // everybody is across: the army carries on from here
			targets.clear();
			state.world.battle_front_set_anchor(f, beach);
			state.world.battle_front_set_stance(f, uint8_t(state.world.battle_front_get_stance(f) & ~invasion_bit));
			state.world.battle_front_set_executing(f, false);
			if(compute_whole_line(state, f).empty()) { // an island, taken whole
				state.world.battle_front_set_target(f, dcon::nation_id{});
				state.world.battle_front_set_anchor(f, dcon::province_id{});
			}
			forget_strength(state, f);
			++plan_revision;
			return;
		}
		if(!inland) {
			inland = state.world.create_battle_front();
			state.world.battle_front_set_owner(inland, owner);
			state.world.battle_front_set_target(inland, target);
			state.world.battle_front_set_anchor(inland, beach);
			state.world.battle_front_set_stance(inland, uint8_t(get_stance(state, f)));
			++plan_revision;
			if(compute_whole_line(state, inland).empty()) { // an island, taken whole
				state.world.delete_battle_front(inland);
				inland = dcon::battle_front_id{};
			}
		}
		forget_strength(state, f);
		for(auto a : ashore) {
			state.world.delete_battle_front_membership(state.world.army_get_battle_front_membership(a));
			if(inland)
				state.world.force_create_battle_front_membership(a, inland);
		}
		ashore.clear();
		++plan_revision;
	}

	bool more_coming = recruits_for(state, f).total() > 0 || settling(f) > 0;
	if(waiting.empty() && aboard.empty() && ashore.empty()) {
		bool fighting = false;
		for([[maybe_unused]] auto m : state.world.battle_front_get_battle_front_membership(f))
			fighting = true;
		if(!fighting && !more_coming && (beach_is_ours || !beach)) {
			state.world.delete_battle_front(f);
			++plan_revision;
			return;
		}
	}
	if((!beach && aboard.empty()) || (armies_in(state, f) == 0 && go && !more_coming)) { // called off with everybody on dry land, or nobody left
		state.world.delete_battle_front(f);
		++plan_revision;
		return;
	}
	if(!is_friendly(state, owner, port)) { // the port was lost; whoever is at sea carries on
		if(!go)
			return;
		waiting.clear();
	}

	auto off_beach = beach ? sea_off(state, beach) : dcon::province_id{};

	// 1. armies come to the port
	int32_t lift_needed = 0;
	int32_t largest = 0;
	std::vector<dcon::army_id> at_port;
	std::vector<int32_t> pending; // sizes of those still to board
	for(auto a : waiting) {
		if(under_manual_orders(state, a))
			continue;
		if(beach && !is_friendly(state, owner, location_of(state, a))) { // thrown off the beach, but still in enemy land
			order_move(state, owner, a, beach);
			continue;
		}
		if(location_of(state, a) != port) {
			if(!order_safe_move(state, owner, a, port))
				continue; // no way there
			pending.push_back(int32_t(regiment_count(state, a)));
		} else if(!is_moving(state, a)) {
			at_port.push_back(a);
		} else {
			order_move(state, owner, a, port);
		}
		auto size = int32_t(regiment_count(state, a));
		lift_needed += size;
		largest = std::max(largest, size);
	}

	// 2. ships: those with our men on board first, then the nearest until everybody fits
	std::vector<dcon::navy_id> loaded;
	for(auto a : aboard) {
		auto n = state.world.army_get_navy_from_army_transport(a);
		if(std::find(loaded.begin(), loaded.end(), n) == loaded.end())
			loaded.push_back(n);
	}
	std::vector<std::pair<float, dcon::navy_id>> idle;
	for(auto n : transport_navies(state, owner)) {
		if(std::find(loaded.begin(), loaded.end(), n) != loaded.end() || std::find(navies_in_use.begin(), navies_in_use.end(), n) != navies_in_use.end())
			continue;
		auto passengers = state.world.navy_get_army_transport(n);
		if(passengers.begin() != passengers.end() || navy_under_manual_orders(state, n))
			continue;
		idle.emplace_back(location_of(state, n) == port ? -1.0f : province::direct_distance_km(state, location_of(state, n), port), n);
	}
	std::sort(idle.begin(), idle.end(), [](auto const& a, auto const& b) { return a.first != b.first ? a.first < b.first : a.second.index() < b.second.index(); });
	int32_t lift = 0;
	int32_t most_room = 0; // in one fleet that is in the port, or on its way to it
	std::vector<dcon::navy_id> docked;
	for(auto n : loaded) {
		navies_in_use.push_back(n);
		if(location_of(state, n) == port) {
			lift += military::free_transport_capacity(state, n);
			most_room = std::max(most_room, military::free_transport_capacity(state, n));
		}
	}
	for(auto& [distance, n] : idle) {
		if(lift >= lift_needed)
			break;
		if(location_of(state, n) == port) {
			auto path = state.world.navy_get_path(n);
			if(path.size() > 0)
				order_sail(state, owner, n, port);
			else
				docked.push_back(n);
		} else if(!order_sail(state, owner, n, port)) {
			continue;
		}
		lift += military::transport_capacity(state, n);
		most_room = std::max(most_room, military::transport_capacity(state, n));
		navies_in_use.push_back(n);
	}

	// 3. an army that is too big for each fleet alone may still fit all of them together
	if(docked.size() > 1) {
		int32_t biggest_fleet = 0;
		for(auto n : docked)
			biggest_fleet = std::max(biggest_fleet, military::transport_capacity(state, n));
		if(biggest_fleet < largest && command::can_merge_navies(state, owner, docked[0], docked[1])) {
			command::merge_navies(state, owner, docked[0], docked[1]);
			return; // go on tomorrow with what that gives
		}
	}

	if(!go) { // not yet, or not any more: bring everybody back ashore
		for(auto n : loaded) {
			if(!navy_can_serve(state, owner, n) || navy_under_manual_orders(state, n))
				continue;
			if(location_of(state, n) != port)
				order_sail(state, owner, n, port);
		}
		for(auto a : aboard) {
			auto n = state.world.army_get_navy_from_army_transport(a);
			if(location_of(state, n) == port && state.world.navy_get_path(n).size() == 0 && command::can_embark_army(state, owner, a))
				command::embark_army(state, owner, a); // the same command takes them off again
		}
		return;
	}

	// 4. boarding, the biggest first
	std::sort(at_port.begin(), at_port.end(), [&](dcon::army_id a, dcon::army_id b) {
		auto ra = regiment_count(state, a);
		auto rb = regiment_count(state, b);
		return ra != rb ? ra > rb : a.index() < b.index();
	});
	std::vector<int32_t> room;
	std::vector<dcon::navy_id> in_dock = docked;
	for(auto n : loaded) {
		if(location_of(state, n) == port && state.world.navy_get_path(n).size() == 0)
			in_dock.push_back(n);
	}
	for(auto n : in_dock)
		room.push_back(military::free_transport_capacity(state, n));
	bool boarding = false;
	for(auto a : at_port) {
		auto size = int32_t(regiment_count(state, a));
		bool found_ship = false;
		for(size_t i = 0; i < in_dock.size(); ++i) {
			if(room[i] >= size && command::can_embark_army(state, owner, a)) {
				command::embark_army(state, owner, a);
				room[i] -= size;
				boarding = true;
				found_ship = true;
				break;
			}
		}
		if(!found_ship)
			pending.push_back(size);
	}

	// 5. sailing, all fleets together, once nobody else can come along on this trip
	bool hold = boarding;
	for(auto size : pending)
		hold = hold || size <= most_room;
	for(auto n : loaded) {
		if(!navy_can_serve(state, owner, n) || navy_under_manual_orders(state, n))
			continue;
		auto here = location_of(state, n);
		if(here == off_beach && state.world.navy_get_path(n).size() == 0) {
			for(auto a : aboard) {
				// Straight onto the beach: added to an empty path, an adjacent province is reached directly. The ordinary search for the
				// quickest way may prefer another landing place and a march overland.
				if(state.world.army_get_navy_from_army_transport(a) == n && !is_moving(state, a) && !command::can_move_army(state, owner, a, beach, false).empty()) {
					command::move_army(state, owner, a, beach, false);
					auto& record = order_book[a.index()];
					record.previous = record.latest;
					record.latest = beach;
				}
			}
		} else if(here == port && hold) {
			// wait for them
		} else {
			order_sail(state, owner, n, off_beach);
		}
	}
}

dcon::battle_front_id create_invasion(sys::state& state, std::vector<dcon::province_id> const& clicked, std::vector<dcon::army_id> const& armies, dcon::battle_front_id existing) {
	std::lock_guard plans{ plan_lock() };
	auto owner = state.local_player_nation;
	if(!owner)
		return dcon::battle_front_id{};
	auto good_port = [&](dcon::province_id p) {
		return is_land(state, p) && state.world.province_get_is_coast(p) && sea_off(state, p) && state.world.province_get_nation_from_province_control(p) == owner
			&& province::has_naval_access_to_province(state, owner, p);
	};
	dcon::province_id port;
	dcon::province_id beach;
	for(auto p : clicked) {
		if(!is_land(state, p))
			continue;
		auto controller = state.world.province_get_nation_from_province_control(p);
		if(good_port(p) && !port)
			port = p;
		else if(controller && !is_friendly(state, owner, p) && state.world.province_get_is_coast(p) && sea_off(state, p))
			beach = p;
	}
	if(!beach)
		return dcon::battle_front_id{};
	auto target = state.world.province_get_nation_from_province_control(beach);
	auto off_beach = sea_off(state, beach);

	int32_t whole_lift = 0;
	for(auto n : transport_navies(state, owner))
		whole_lift += military::transport_capacity(state, n);
	auto is_free = [&](dcon::army_id a) {
		return military::get_effective_unit_commander(state, a) == owner && !state.world.army_get_is_ai_controlled(a) && !state.world.army_get_is_rebel_hunter(a)
			&& !front_of(state, a) && can_receive_orders(state, a) && is_land(state, location_of(state, a));
	};
	// the nearest free armies that can reach the port, as many as fit aboard
	auto assemble = [&](dcon::province_id at) {
		int32_t lift = whole_lift;
		std::vector<std::pair<float, dcon::army_id>> free;
		for(auto a : state.world.in_army) {
			if(!a.is_valid() || !is_free(a))
				continue;
			auto from = a.get_location_from_army_location();
			auto distance = from == at ? 0.0f : province::direct_distance_km(state, from, at);
			if(distance <= 1500.0f && (from == at || !safe_way(state, owner, a, at).empty()))
				free.emplace_back(distance, a.id);
		}
		std::sort(free.begin(), free.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
		std::vector<dcon::army_id> force;
		for(auto& [distance, a] : free) {
			auto size = int32_t(regiment_count(state, a));
			if(size <= lift) {
				force.push_back(a);
				lift -= size;
			}
		}
		if(force.empty() && !free.empty()) // too big for the ships: the card then tells how many more it takes
			force.push_back(free[0].second);
		return force;
	};
	if(!port) { // the port with the shortest crossing that the armies can walk to
		std::unordered_map<uint16_t, float> regiments_in; // by landmass
		if(!armies.empty()) {
			for(auto a : armies) {
				if(is_land(state, location_of(state, a)))
					regiments_in[state.world.province_get_connected_region_id(location_of(state, a))] += regiment_count(state, a);
			}
		} else {
			for(auto a : state.world.in_army) {
				if(a.is_valid() && is_free(a))
					regiments_in[state.world.province_get_connected_region_id(location_of(state, a))] += regiment_count(state, a);
			}
		}
		float most = 1.0f;
		for(auto& [region, regiments] : regiments_in)
			most = std::max(most, regiments);
		auto enough = std::min(most * 0.5f, std::max(1.0f, float(whole_lift))); // a small garrison on a nearby island is no invasion force
		std::vector<std::pair<float, dcon::province_id>> ports;
		for(auto pc : state.world.nation_get_province_control(owner)) {
			auto p = pc.get_province().id;
			auto it = regiments_in.find(state.world.province_get_connected_region_id(p));
			if(good_port(p) && it != regiments_in.end() && it->second >= enough)
				ports.emplace_back(province::direct_distance_km(state, p, beach), p);
		}
		std::sort(ports.begin(), ports.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
		if(ports.size() > 12)
			ports.resize(12);
		std::vector<std::tuple<float, dcon::province_id, float>> choices; // length of the crossing, port, regiments that can get there
		float best_force = 0.0f;
		for(auto& [distance, p] : ports) {
			auto path = province::make_naval_unit_path(state, p, off_beach, owner);
			if(path.empty())
				continue;
			float force = 1.0f;
			if(armies.empty()) {
				force = 0.0f;
				for(auto a : assemble(p))
					force += regiment_count(state, a);
			}
			best_force = std::max(best_force, force);
			choices.emplace_back(sea_distance(state, path, p), p, force);
		}
		float shortest = std::numeric_limits<float>::max();
		for(auto& [length, p, force] : choices) {
			if(force >= best_force * 0.5f && length < shortest) {
				shortest = length;
				port = p;
			}
		}
	}
	if(!port || (sea_off(state, port) != off_beach && province::make_naval_unit_path(state, port, off_beach, owner).empty()))
		return dcon::battle_front_id{};

	if(existing) {
		leave_marshal(state, existing);
		clear_plans(state, existing);
	}
	dcon::battle_front_id f = existing;
	{
		std::lock_guard l{ state.ugly_ui_game_interaction_hack };
		if(!f)
			f = state.world.create_battle_front();
		state.world.battle_front_set_owner(f, owner);
		state.world.battle_front_set_target(f, target);
		state.world.battle_front_set_anchor(f, port);
		state.world.battle_front_set_stance(f, uint8_t(uint8_t(stance::balanced) | invasion_bit));
		state.world.battle_front_get_offensive_targets(f).push_back(beach);
		++plan_revision;
	}
	auto force = armies.empty() ? assemble(port) : armies;
	for(auto a : force)
		add_army(state, f, a);
	return f;
}

// ---------------------------------------------------------------- recruits

static void count_type(sys::state const& state, troops& t, dcon::unit_type_id type) {
	switch(state.military_definitions.unit_base_definitions[type].type) {
	case military::unit_type::support:
	case military::unit_type::special: ++t.artillery; break;
	case military::unit_type::cavalry: ++t.cavalry; break;
	default: ++t.infantry; break;
	}
}
static void count_army(sys::state& state, troops& t, dcon::army_id a) {
	for(auto r : state.world.army_get_army_membership(a))
		count_type(state, t, r.get_regiment().get_type());
}
troops troops_in_front(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	troops result;
	for(auto m : state.world.battle_front_get_battle_front_membership(f))
		count_army(state, result, m.get_army());
	return result;
}

struct recruits_by_stage {
	troops training;
	troops marching;
	troops formed_up;
	std::vector<dcon::army_id> at_muster;
};
static recruits_by_stage find_recruits(sys::state& state, dcon::battle_front_id f) {
	recruits_by_stage result;
	auto muster = state.world.battle_front_get_muster(f);
	if(!muster)
		return result;
	auto owner = state.world.battle_front_get_owner(f);
	for(auto c : state.world.nation_get_province_land_construction(owner)) {
		if(c.get_template_province() == muster)
			count_type(state, result.training, c.get_type());
	}
	for(auto ac : state.world.nation_get_army_control(owner)) {
		auto a = ac.get_army();
		if(a.get_battle_front_membership().get_front() || a.get_navy_from_army_transport())
			continue;
		auto path = a.get_path();
		if(a.get_moving_to_merge() && path.size() > 0 && path[0] == muster) {
			count_army(state, result.marching, a);
		} else if(a.get_location_from_army_location() == muster && path.size() == 0) {
			count_army(state, result.formed_up, a);
			result.at_muster.push_back(a);
		}
	}
	return result;
}
troops recruits_for(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	auto r = find_recruits(state, f);
	return troops{ r.training.infantry + r.marching.infantry + r.formed_up.infantry, r.training.artillery + r.marching.artillery + r.formed_up.artillery,
		r.training.cavalry + r.marching.cavalry + r.formed_up.cavalry };
}

static bool good_muster(sys::state& state, dcon::battle_front_id f, dcon::province_id p) {
	auto owner = state.world.battle_front_get_owner(f);
	return p && state.world.province_get_nation_from_province_control(p) == owner && state.world.province_get_nation_from_province_ownership(p) == owner
		&& !military::province_is_under_siege(state, p);
}
// A quiet province of our own a little behind the line, where no other army stands: the game merges recruits into any army they meet.
static dcon::province_id find_muster(sys::state& state, dcon::battle_front_id f) {
	auto owner = state.world.battle_front_get_owner(f);
	auto taken = [&](dcon::province_id p) {
		for(auto o : list_fronts(state)) {
			if(o != f && state.world.battle_front_get_muster(o) == p)
				return true;
		}
		for(auto al : state.world.province_get_army_location(p)) {
			if(al.get_army().get_controller_from_army_control() == owner)
				return true;
		}
		return false;
	};
	auto queue = is_invasion(state, f) ? std::vector<dcon::province_id>{ state.world.battle_front_get_anchor(f) } : (is_garrison(state, f) ? garrison_area(state, f) : compute_front_line(state, f));
	if(is_garrison(state, f)) // forms up inside the area, next to one of the posts
		std::erase_if(queue, [&](dcon::province_id p) { return !is_friendly(state, owner, p) || (!garrison_posts(f).empty() && !contains(garrison_posts(f), p)); });
	if(queue.empty()) { // no orders yet: near the army, or for a new one near the capital
		for(auto m : state.world.battle_front_get_battle_front_membership(f)) {
			if(auto p = location_of(state, m.get_army()); is_land(state, p) && !contains(queue, p))
				queue.push_back(p);
		}
		if(queue.empty() && state.world.nation_get_capital(owner))
			queue.push_back(state.world.nation_get_capital(owner));
	}
	std::vector<int32_t> steps(state.world.province_size(), -1);
	for(auto p : queue)
		steps[p.index()] = 0;
	dcon::province_id nearest;
	for(size_t i = 0; i < queue.size(); ++i) {
		auto p = queue[i];
		if(good_muster(state, f, p)) {
			if(steps[p.index()] >= 2 && !taken(p))
				return p;
			if(!nearest && steps[p.index()] >= 1 && !taken(p))
				nearest = p;
		}
		if(steps[p.index()] >= 12)
			break;
		for_each_land_neighbor(state, p, [&](dcon::province_id o) {
			if(steps[o.index()] == -1 && is_friendly(state, owner, o)) {
				steps[o.index()] = steps[p.index()] + 1;
				queue.push_back(o);
			}
		});
	}
	if(!nearest && !queue.empty() && good_muster(state, f, queue[0]))
		nearest = queue[0];
	return nearest;
}
static dcon::province_id muster_for(sys::state& state, dcon::battle_front_id f) {
	auto muster = state.world.battle_front_get_muster(f);
	return good_muster(state, f, muster) ? muster : find_muster(state, f);
}

struct recruiting_ground {
	dcon::province_id province;
	dcon::culture_id culture;
	bool accepted = false; // some unit types only take soldiers of our own or accepted cultures
	int32_t regiments = 0; // still possible
	float distance = 0.0f;
};
static std::vector<recruiting_ground> recruiting_grounds(sys::state& state, dcon::nation_id owner, dcon::province_id muster) {
	std::vector<recruiting_ground> result;
	if(!muster)
		return result;
	auto region = state.world.province_get_connected_region_id(muster);
	for(auto po : state.world.nation_get_province_ownership(owner)) {
		auto p = po.get_province();
		if(p.get_nation_from_province_control() != owner || p.get_connected_region_id() != region || military::province_is_under_siege(state, p))
			continue;
		float divisor = state.defines.pop_size_per_regiment;
		if(p.get_is_colonial())
			divisor *= state.defines.pop_min_size_for_regiment_colony_multiplier;
		else if(!p.get_is_owner_core())
			divisor *= state.defines.pop_min_size_for_regiment_noncore_multiplier;
		for(auto pl : p.get_pop_location()) {
			auto pop = pl.get_pop();
			if(pop.get_poptype() != state.culture_definitions.soldiers || pop.get_size() < state.defines.pop_min_size_for_regiment)
				continue;
			auto regiments = pop.get_regiment_source();
			auto in_training = pop.get_province_land_construction();
			auto left = int32_t(pop.get_size() / divisor + 1) - int32_t((regiments.end() - regiments.begin()) + (in_training.end() - in_training.begin()));
			if(left <= 0)
				continue;
			auto same = std::find_if(result.begin(), result.end(), [&](recruiting_ground const& g) { return g.province == p.id && g.culture == pop.get_culture().id; });
			if(same != result.end())
				same->regiments += left;
			else
				result.push_back(recruiting_ground{ p.id, pop.get_culture().id, pop.get_is_primary_or_accepted_culture(), left, p.id == muster ? 0.0f : province::direct_distance_km(state, p, muster) });
		}
	}
	std::sort(result.begin(), result.end(), [](recruiting_ground const& a, recruiting_ground const& b) {
		return a.distance != b.distance ? a.distance < b.distance : (a.province.index() != b.province.index() ? a.province.index() < b.province.index() : a.culture.index() < b.culture.index());
	});
	return result;
}

recruit_outlook get_recruit_outlook(sys::state& state, dcon::battle_front_id f, troops const& order) {
	std::lock_guard plans{ plan_lock() };
	recruit_outlook result;
	if(!f || !state.world.battle_front_is_valid(f))
		return result;
	auto owner = state.world.battle_front_get_owner(f);
	for(auto& g : recruiting_grounds(state, owner, muster_for(state, f)))
		result.soldiers += g.regiments;
	result.infantry = military::get_best_infantry(state, owner);
	result.artillery = military::get_best_artillery(state, owner);
	result.cavalry = military::get_best_cavalry(state, owner);
	auto add = [&](dcon::unit_type_id type, int32_t count) {
		if(!type || count <= 0)
			return;
		auto& def = state.military_definitions.unit_base_definitions[type];
		for(uint32_t i = 0; i < economy::commodity_set::set_size && def.build_cost.commodity_type[i]; ++i)
			result.cost += float(count) * def.build_cost.commodity_amounts[i] * state.world.commodity_get_cost(def.build_cost.commodity_type[i]);
		result.days = std::max(result.days, int32_t(def.build_time));
	};
	add(result.infantry, order.infantry);
	add(result.artillery, order.artillery);
	add(result.cavalry, order.cavalry);
	return result;
}

// Recruiting orders wait in the command queue for a moment. Until they have been carried out they can not be counted,
// so for a few days the gathering place is kept and nothing more is ordered. Only a precaution, so it is not saved.
constexpr uint8_t settling_days = 3;
static std::array<std::atomic<uint8_t>, 256> orders_settling{};
static std::atomic<uint8_t>& settling(dcon::battle_front_id f) {
	return orders_settling[size_t(f.index()) % orders_settling.size()];
}

int32_t raise_troops(sys::state& state, dcon::battle_front_id f, troops const& order) {
	std::lock_guard plans{ plan_lock() };
	if(!f || !state.world.battle_front_is_valid(f) || order.total() <= 0)
		return 0;
	auto owner = state.world.battle_front_get_owner(f);
	auto muster = muster_for(state, f);
	if(!muster)
		return 0;
	settling(f) = settling_days; // before the place is set, as the days may be passing meanwhile
	if(muster != state.world.battle_front_get_muster(f))
		state.world.battle_front_set_muster(f, muster);
	auto grounds = recruiting_grounds(state, owner, muster);
	int32_t raised = 0;
	auto recruit = [&](dcon::unit_type_id type, int32_t count) {
		if(!type)
			return;
		bool choosy = state.military_definitions.unit_base_definitions[type].primary_culture;
		for(auto& g : grounds) {
			while(count > 0 && g.regiments > 0 && (g.accepted || !choosy) && command::can_start_land_unit_construction<false>(state, owner, g.province, g.culture, type, muster)) {
				command::start_land_unit_construction(state, owner, g.province, g.culture, type, muster);
				--g.regiments;
				--count;
				++raised;
			}
		}
	};
	// the choosy ones first, while their soldiers are still free
	recruit(military::get_best_artillery(state, owner), order.artillery);
	recruit(military::get_best_cavalry(state, owner), order.cavalry);
	recruit(military::get_best_infantry(state, owner), order.infantry);
	return raised;
}

void toggle_replace_losses(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	if(!f || !state.world.battle_front_is_valid(f))
		return;
	state.world.battle_front_set_replace_losses(f, !state.world.battle_front_get_replace_losses(f));
	forget_strength(state, f); // counted from today
}

static void appoint_general(sys::state& state, dcon::nation_id owner, dcon::army_id a) {
	if(state.world.army_get_general_from_army_leadership(a))
		return;
	dcon::leader_id best;
	for(auto ll : state.world.nation_get_leader_loyalty(owner)) {
		auto l = ll.get_leader();
		if(l.get_is_admiral() || l.get_army_from_army_leadership())
			continue;
		if(!best || l.get_prestige() > state.world.leader_get_prestige(best))
			best = l;
	}
	if(best && command::can_change_general(state, owner, a, best))
		command::change_general(state, owner, a, best);
}

// small groups of recruits that have just joined an army; only these are merged into its other units
static std::vector<dcon::army_id> replacements;

static void update_recruits(sys::state& state, dcon::battle_front_id f) {
	auto owner = state.world.battle_front_get_owner(f);
	auto muster = state.world.battle_front_get_muster(f);
	auto recruits = find_recruits(state, f);
	auto on_the_way = recruits.training.total() + recruits.marching.total();
	bool settled = settling(f) == 0;
	if(!settled)
		--settling(f);

	if(muster && !good_muster(state, f, muster)) { // the enemy has come too close: form up somewhere else
		auto other = find_muster(state, f);
		if(other) {
			// Fronts exist on this computer only, so this may not touch the shared world: in multiplayer those already ordered keep their place
			if(state.network_mode == sys::network_mode_type::single_player) {
				for(auto c : state.world.nation_get_province_land_construction(owner)) {
					if(c.get_template_province() == muster)
						c.set_template_province(other);
				}
			}
			state.world.battle_front_set_muster(f, other);
		}
		return;
	}

	// once most of them are there the army leaves for the front, and stragglers follow as another
	if(auto here = recruits.formed_up.total(); here > 0 && (on_the_way == 0 || here >= (here + on_the_way) * 3 / 4)) {
		for(auto a : recruits.at_muster) {
			state.world.force_create_battle_front_membership(a, f);
			if(regiment_count(state, a) <= 3.0f && std::find(replacements.begin(), replacements.end(), a) == replacements.end())
				replacements.push_back(a);
			else
				appoint_general(state, owner, a);
		}
		recruits.at_muster.clear();
		++plan_revision;
	} else if(here == 0 && on_the_way == 0 && muster && settled) {
		state.world.battle_front_set_muster(f, dcon::province_id{}); // next time a better place may be free
	}

	// a few replacements do not make an army: they fill up the smallest one they stand next to
	auto idle = [&](dcon::army_id a) {
		return can_receive_orders(state, a) && !is_moving(state, a);
	};
	for(auto a : list_armies(state, f)) {
		if(std::find(replacements.begin(), replacements.end(), a) == replacements.end() || regiment_count(state, a) > 3.0f || !idle(a) || under_manual_orders(state, a))
			continue;
		dcon::army_id host;
		for(auto al : state.world.province_get_army_location(state.world.army_get_location_from_army_location(a))) {
			auto o = al.get_army().id;
			if(o != a && front_of(state, o) == f && idle(o) && regiment_count(state, o) > 3.0f && (!host || regiment_count(state, o) < regiment_count(state, host)))
				host = o;
		}
		if(host && command::can_merge_armies(state, owner, host, a)) {
			command::merge_armies(state, owner, host, a);
			std::erase(replacements, a);
			break; // one a day, so that both sides of the next merge still exist
		}
	}

	if(!state.world.battle_front_get_replace_losses(f))
		return;
	auto have = troops_in_front(state, f);
	auto want = troops{ state.world.battle_front_get_wanted_infantry(f), state.world.battle_front_get_wanted_artillery(f), state.world.battle_front_get_wanted_cavalry(f) };
	if(want.total() == 0 && have.total() == 0)
		return;
	want = troops{ std::max(want.infantry, have.infantry), std::max(want.artillery, have.artillery), std::max(want.cavalry, have.cavalry) };
	state.world.battle_front_set_wanted_infantry(f, uint16_t(want.infantry));
	state.world.battle_front_set_wanted_artillery(f, uint16_t(want.artillery));
	state.world.battle_front_set_wanted_cavalry(f, uint16_t(want.cavalry));
	if(!settled)
		return;
	auto coming = recruits_for(state, f);
	raise_troops(state, f, troops{ std::max(0, want.infantry - have.infantry - coming.infantry), std::max(0, want.artillery - have.artillery - coming.artillery),
		std::max(0, want.cavalry - have.cavalry - coming.cavalry) });
}

// ---------------------------------------------------------------- field marshals

int32_t marshal_of(sys::state const& state, dcon::battle_front_id f) {
	return f ? state.world.battle_front_get_stance(f) >> marshal_shift : 0;
}
static void put_under_marshal(sys::state& state, dcon::battle_front_id f, int32_t marshal) {
	auto others = state.world.battle_front_get_stance(f) & ((1 << marshal_shift) - 1);
	state.world.battle_front_set_stance(f, uint8_t(others | (marshal << marshal_shift)));
	++plan_revision;
}
std::vector<dcon::battle_front_id> fronts_of_marshal(sys::state& state, int32_t marshal) {
	std::lock_guard plans{ plan_lock() };
	std::vector<dcon::battle_front_id> result;
	if(marshal != 0) {
		for(auto f : list_fronts(state)) {
			if(marshal_of(state, f) == marshal)
				result.push_back(f);
		}
	}
	return result;
}
std::vector<int32_t> list_marshals(sys::state& state) {
	std::lock_guard plans{ plan_lock() };
	std::vector<int32_t> result;
	for(int32_t m = 1; m <= max_marshals; ++m) {
		if(!fronts_of_marshal(state, m).empty())
			result.push_back(m);
	}
	return result;
}
dcon::leader_id marshal_leader(sys::state& state, int32_t marshal) {
	dcon::leader_id best;
	for(auto f : fronts_of_marshal(state, marshal)) {
		for(auto m : state.world.battle_front_get_battle_front_membership(f)) {
			auto l = m.get_army().get_general_from_army_leadership();
			if(l && (!best || l.get_prestige() > state.world.leader_get_prestige(best)
					|| (l.get_prestige() == state.world.leader_get_prestige(best) && l.id.index() < best.index())))
				best = l;
		}
	}
	return best;
}

static std::vector<dcon::battle_front_id> fronts_against_same_enemy(sys::state& state, dcon::battle_front_id f) {
	std::vector<dcon::battle_front_id> result;
	for(auto o : list_fronts(state)) {
		if(!is_invasion(state, o) && !is_garrison(state, o) && (o == f || is_hostile_for_front(state, f, state.world.battle_front_get_target(o))))
			result.push_back(o);
	}
	return result;
}
constexpr int32_t armies_to_divide_a_front = 4;

bool can_have_marshal(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	if(!is_ours(state, f) || is_invasion(state, f) || is_garrison(state, f))
		return false;
	return marshal_of(state, f) != 0 || fronts_against_same_enemy(state, f).size() > 1 || (armies_in(state, f) >= armies_to_divide_a_front && whole_line(state, f).size() > 1);
}

// spreads the armies of one front over several, from one end of the border to the other
static void divide_front(sys::state& state, dcon::battle_front_id f) {
	auto line = whole_line(state, f);
	auto armies = list_armies(state, f);
	auto parts = std::min(std::clamp(int32_t(armies.size()) / 3, 2, max_armies_per_marshal), int32_t(line.size()));
	if(parts < 2)
		return;
	line_axis axis(state, line);
	std::sort(line.begin(), line.end(), [&](dcon::province_id a, dcon::province_id b) { return axis(state, a) < axis(state, b); });
	std::sort(armies.begin(), armies.end(), [&](dcon::army_id a, dcon::army_id b) {
		auto pa = axis(state, location_of(state, a));
		auto pb = axis(state, location_of(state, b));
		return pa != pb ? pa < pb : a.index() < b.index();
	});
	std::lock_guard l{ state.ugly_ui_game_interaction_hack };
	forget_strength(state, f);
	for(int32_t i = 0; i < parts; ++i) {
		auto part = i == 0 ? f : state.world.create_battle_front();
		if(i > 0) {
			state.world.battle_front_set_owner(part, state.world.battle_front_get_owner(f));
			state.world.battle_front_set_target(part, state.world.battle_front_get_target(f));
			state.world.battle_front_set_stance(part, state.world.battle_front_get_stance(f));
			state.world.battle_front_set_executing(part, state.world.battle_front_get_executing(f));
			state.world.battle_front_set_replace_losses(part, state.world.battle_front_get_replace_losses(f));
		}
		state.world.battle_front_set_anchor(part, line[(size_t(i) * 2 + 1) * line.size() / (size_t(parts) * 2)]);
		for(size_t j = armies.size() * size_t(i) / size_t(parts); i > 0 && j < armies.size() * size_t(i + 1) / size_t(parts); ++j) {
			if(auto old = state.world.army_get_battle_front_membership(armies[j]); old)
				state.world.delete_battle_front_membership(old);
			state.world.force_create_battle_front_membership(armies[j], part);
		}
	}
	++plan_revision;
}

int32_t appoint_marshal(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	if(!can_have_marshal(state, f))
		return 0;
	if(auto m = marshal_of(state, f); m != 0)
		return m;
	auto others = fronts_against_same_enemy(state, f);
	for(auto o : others) {
		auto m = marshal_of(state, o);
		if(m != 0 && int32_t(fronts_of_marshal(state, m).size()) < max_armies_per_marshal) {
			put_under_marshal(state, f, m);
			return m;
		}
	}
	int32_t marshal = 0;
	for(int32_t m = max_marshals; m >= 1; --m) {
		if(fronts_of_marshal(state, m).empty())
			marshal = m;
	}
	if(marshal == 0)
		return 0;
	std::erase_if(others, [&](dcon::battle_front_id o) { return o != f && marshal_of(state, o) != 0; });
	if(others.size() == 1) {
		put_under_marshal(state, f, marshal);
		divide_front(state, f);
		if(fronts_of_marshal(state, marshal).size() < 2) {
			put_under_marshal(state, f, 0);
			return 0;
		}
	} else {
		put_under_marshal(state, f, marshal);
		for(auto o : others) {
			if(o != f && int32_t(fronts_of_marshal(state, marshal).size()) < max_armies_per_marshal)
				put_under_marshal(state, o, marshal);
		}
	}
	return marshal;
}
void leave_marshal(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	auto marshal = marshal_of(state, f);
	if(marshal == 0)
		return;
	put_under_marshal(state, f, 0);
	if(auto rest = fronts_of_marshal(state, marshal); rest.size() == 1)
		put_under_marshal(state, rest[0], 0);
}
void dismiss_marshal(sys::state& state, int32_t marshal) {
	std::lock_guard plans{ plan_lock() };
	for(auto f : fronts_of_marshal(state, marshal))
		put_under_marshal(state, f, 0);
}

// Divides a drawn line between the armies, side by side in the order in which they stand and in proportion to their size. With fewer
// provinces than armies, each province goes to the nearest army and the others help with the one closest to them.
static std::vector<std::vector<dcon::province_id>> share_out(sys::state& state, std::vector<dcon::battle_front_id> const& fronts, std::vector<dcon::province_id> const& provinces) {
	std::vector<std::vector<dcon::province_id>> shares(fronts.size());
	auto distance_to = [&](size_t i, dcon::province_id p) {
		float nearest = std::numeric_limits<float>::max();
		for(auto l : compute_front_line(state, fronts[i]))
			nearest = std::min(nearest, l == p ? 0.0f : province::direct_distance_km(state, l, p));
		return nearest;
	};
	if(provinces.size() >= fronts.size() && fronts.size() > 1) {
		std::vector<dcon::province_id> border;
		for(auto f : fronts) {
			for(auto p : compute_front_line(state, f))
				border.push_back(p);
		}
		if(!border.empty()) {
			line_axis along_border(state, border);
			std::vector<std::pair<float, size_t>> order;
			float total = 0.0f;
			std::vector<float> size(fronts.size(), 1.0f);
			for(size_t i = 0; i < fronts.size(); ++i) {
				auto line = compute_front_line(state, fronts[i]);
				float middle = 0.0f;
				for(auto p : line)
					middle += along_border(state, p) / float(line.size());
				order.emplace_back(middle, i);
				for(auto m : state.world.battle_front_get_battle_front_membership(fronts[i]))
					size[i] += regiment_count(state, m.get_army());
				total += size[i];
			}
			std::sort(order.begin(), order.end());
			auto sorted = provinces;
			line_axis along_line(state, sorted);
			std::sort(sorted.begin(), sorted.end(), [&](dcon::province_id a, dcon::province_id b) { return along_line(state, a) < along_line(state, b); });
			// both run from one end to the other, but not necessarily from the same one
			if(distance_to(order.front().second, sorted.back()) + distance_to(order.back().second, sorted.front())
					< distance_to(order.front().second, sorted.front()) + distance_to(order.back().second, sorted.back()))
				std::reverse(sorted.begin(), sorted.end());
			size_t next = 0;
			float before = 0.0f;
			for(size_t k = 0; k < order.size(); ++k) {
				before += size[order[k].second];
				auto still_to_come = order.size() - k - 1;
				auto end = k + 1 == order.size() ? sorted.size() : std::clamp(size_t(before / total * float(sorted.size()) + 0.5f), next + 1, sorted.size() - still_to_come);
				shares[order[k].second].assign(sorted.begin() + next, sorted.begin() + end);
				next = end;
			}
			return shares;
		}
	}
	for(auto p : provinces) {
		size_t best = 0;
		float best_distance = std::numeric_limits<float>::max();
		for(size_t i = 0; i < fronts.size(); ++i) {
			if(auto d = distance_to(i, p); d < best_distance) {
				best_distance = d;
				best = i;
			}
		}
		shares[best].push_back(p);
	}
	for(size_t i = 0; i < fronts.size(); ++i) { // nobody sits it out
		if(!shares[i].empty() || provinces.empty())
			continue;
		shares[i].push_back(*std::min_element(provinces.begin(), provinces.end(), [&](dcon::province_id a, dcon::province_id b) { return distance_to(i, a) < distance_to(i, b); }));
	}
	return shares;
}
bool set_marshal_offensive(sys::state& state, int32_t marshal, std::vector<dcon::province_id> const& provinces, bool spearhead) {
	std::lock_guard plans{ plan_lock() };
	auto fronts = fronts_of_marshal(state, marshal);
	std::vector<dcon::province_id> usable;
	for(auto p : provinces) {
		if(is_land(state, p) && !fronts.empty() && is_hostile_for_front(state, fronts[0], state.world.province_get_nation_from_province_control(p)))
			usable.push_back(p);
	}
	if(usable.empty())
		return false;
	bool done = false;
	auto shares = share_out(state, fronts, spearhead ? std::vector<dcon::province_id>{ usable.back() } : usable);
	for(size_t i = 0; i < fronts.size(); ++i)
		done = set_offensive(state, fronts[i], shares[i], spearhead) || done;
	return done;
}
bool set_marshal_fallback(sys::state& state, int32_t marshal, std::vector<dcon::province_id> const& provinces) {
	std::lock_guard plans{ plan_lock() };
	auto fronts = fronts_of_marshal(state, marshal);
	std::vector<dcon::province_id> usable;
	for(auto p : provinces) {
		if(is_land(state, p) && is_friendly(state, state.local_player_nation, p))
			usable.push_back(p);
	}
	if(usable.empty() || fronts.empty())
		return false;
	bool done = false;
	auto shares = share_out(state, fronts, usable);
	for(size_t i = 0; i < fronts.size(); ++i)
		done = set_fallback(state, fronts[i], shares[i]) || done;
	return done;
}

// ---------------------------------------------------------------- garrisons

bool is_garrison(sys::state const& state, dcon::battle_front_id f) {
	auto target = state.world.battle_front_get_target(f);
	return target && target == state.world.battle_front_get_owner(f) && !is_invasion(state, f);
}
static void end_garrison(sys::state& state, dcon::battle_front_id f) {
	state.world.battle_front_get_fallback_line(f).clear();
	state.world.battle_front_set_target(f, dcon::nation_id{});
	state.world.battle_front_set_anchor(f, dcon::province_id{});
	state.world.battle_front_set_stance(f, uint8_t(stance::balanced));
	posts_of_garrison.erase(f.index());
	++plan_revision;
}
bool can_garrison(sys::state const& state, dcon::nation_id owner, dcon::province_id p) {
	return owner && is_land(state, p)
		&& (state.world.province_get_nation_from_province_ownership(p) == owner || state.world.province_get_nation_from_province_control(p) == owner);
}

// What is ours in the states, held or not. In a state that is wholly foreign the enemy's share belongs to it too: there the garrison
// finishes the occupation, and takes back what it has lost.
template<typename T>
static std::vector<dcon::province_id> area_of(sys::state& state, dcon::nation_id owner, T const& one_of_each_state) {
	std::vector<dcon::province_id> result;
	std::vector<dcon::state_definition_id> seen;
	for(dcon::province_id marker : one_of_each_state) {
		auto definition = state.world.province_get_state_from_abstract_state_membership(marker);
		if(std::find(seen.begin(), seen.end(), definition) != seen.end())
			continue;
		seen.push_back(definition);
		bool foreign = true;
		for(auto m : state.world.state_definition_get_abstract_state_membership(definition))
			foreign = foreign && m.get_province().get_nation_from_province_ownership() != owner;
		for(auto m : state.world.state_definition_get_abstract_state_membership(definition)) {
			auto p = m.get_province().id;
			auto of = state.world.province_get_nation_from_province_ownership(p);
			if(is_land(state, p) && (can_garrison(state, owner, p) || (foreign && of && military::are_at_war(state, of, owner) && !is_friendly(state, owner, p))))
				result.push_back(p);
		}
	}
	return result;
}
std::vector<dcon::province_id> garrison_area(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	if(!f || !state.world.battle_front_is_valid(f) || !is_garrison(state, f))
		return {};
	return area_of(state, state.world.battle_front_get_owner(f), state.world.battle_front_get_fallback_line(f));
}
std::vector<dcon::province_id> garrison_preview(sys::state& state, std::vector<dcon::province_id> const& provinces) {
	std::lock_guard plans{ plan_lock() };
	auto usable = provinces;
	std::erase_if(usable, [&](dcon::province_id p) { return !can_garrison(state, state.local_player_nation, p); });
	return area_of(state, state.local_player_nation, usable);
}
std::vector<dcon::province_id> garrison_posts(dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	static const std::vector<dcon::province_id> none;
	auto it = posts_of_garrison.find(f.index());
	return it != posts_of_garrison.end() ? it->second : none;
}
bool garrison_option(sys::state const& state, dcon::battle_front_id f, uint8_t option) {
	return f && is_garrison(state, f) && (state.world.battle_front_get_stance(f) & option) != 0;
}
void toggle_garrison_option(sys::state& state, dcon::battle_front_id f, uint8_t option) {
	std::lock_guard plans{ plan_lock() };
	if(f && is_garrison(state, f))
		state.world.battle_front_set_stance(f, uint8_t(state.world.battle_front_get_stance(f) ^ option));
}

bool set_garrison(sys::state& state, dcon::battle_front_id f, std::vector<dcon::province_id> const& provinces) {
	std::lock_guard plans{ plan_lock() };
	if(!is_ours(state, f))
		return false;
	auto owner = state.world.battle_front_get_owner(f);
	std::vector<dcon::province_id> markers;
	std::vector<dcon::state_definition_id> states;
	for(auto p : provinces) {
		if(!can_garrison(state, owner, p))
			continue;
		auto definition = state.world.province_get_state_from_abstract_state_membership(p);
		if(definition && std::find(states.begin(), states.end(), definition) == states.end()) {
			states.push_back(definition);
			markers.push_back(p);
		}
	}
	if(markers.empty())
		return false;
	auto options = is_garrison(state, f) ? uint8_t(state.world.battle_front_get_stance(f) & stance_mask) : uint8_t(garrison_coasts | garrison_borders | garrison_rebels);
	leave_marshal(state, f);
	clear_plans(state, f);
	std::lock_guard l{ state.ugly_ui_game_interaction_hack };
	state.world.battle_front_set_stance(f, options); // this also ends an invasion
	posts_of_garrison.erase(f.index()); // the id may have been used before
	state.world.battle_front_set_target(f, owner);
	state.world.battle_front_set_anchor(f, markers[0]);
	auto area = state.world.battle_front_get_fallback_line(f);
	for(auto p : markers)
		area.push_back(p);
	++plan_revision;
	return true;
}

static bool is_rebel_army(sys::state const& state, dcon::army_id a) {
	return !state.world.army_get_controller_from_army_control(a);
}
// the enemies in a province that a garrison would fight: without the hunt for rebels, those are left alone
static float garrison_opposition(sys::state& state, dcon::nation_id owner, dcon::province_id p, bool rebels_too) {
	if(rebels_too)
		return hostile_value_in(state, owner, p);
	if(!is_visible(state, p))
		return 0.0f;
	float total = 0.0f;
	for(auto al : state.world.province_get_army_location(p)) {
		auto a = al.get_army();
		if(!is_rebel_army(state, a) && military::are_at_war(state, a.get_controller_from_army_control(), owner) && !a.get_is_retreating())
			total += defense_value(state, a);
	}
	return total;
}

struct garrison_post {
	dcon::province_id province;
	float value = 0.0f;
	float room = 1.0f;   // regiments that can be supplied
	int32_t wanted = 0;  // units
	int32_t standing = 0; // units that are here, or on their way
	int32_t crowd = 0;   // posts next to it
};

// what each province of the area is worth guarding
static std::vector<garrison_post> value_garrison_posts(sys::state& state, dcon::battle_front_id f, std::vector<dcon::province_id> const& area) {
	auto owner = state.world.battle_front_get_owner(f);
	bool coasts = garrison_option(state, f, garrison_coasts);
	bool borders = garrison_option(state, f, garrison_borders);
	bool rebels = garrison_option(state, f, garrison_rebels);
	bool any_coast = std::any_of(area.begin(), area.end(), [&](dcon::province_id p) { return state.world.province_get_is_coast(p); });

	// the shores from which an enemy with ships could come
	std::vector<dcon::province_id> enemy_shores;
	if(coasts && any_coast) {
		std::vector<dcon::nation_id> seen;
		for(auto par : state.world.nation_get_war_participant(owner)) {
			for(auto other : par.get_war().get_war_participant()) {
				auto n = other.get_nation().id;
				if(other.get_is_attacker() == par.get_is_attacker() || state.world.nation_get_used_naval_supply_points(n) == 0 || std::find(seen.begin(), seen.end(), n) != seen.end())
					continue;
				seen.push_back(n);
				for(auto pc : state.world.nation_get_province_control(n)) {
					if(pc.get_province().get_is_coast())
						enemy_shores.push_back(pc.get_province());
				}
			}
		}
	}
	constexpr float landing_reach_km = 3500.0f;

	std::vector<garrison_post> result;
	for(auto p : area) {
		if(!is_friendly(state, owner, p))
			continue;
		garrison_post post;
		post.province = p;
		post.room = std::max(1.0f, float(military::supply_limit_in_province(state, owner, p)));
		post.value = 0.2f;
		if(p == state.world.nation_get_capital(owner))
			post.value += 2.5f;
		post.value += 0.3f * float(state.world.province_get_building_level(p, uint8_t(economy::province_building_type::fort)));
		if(coasts && state.world.province_get_is_coast(p) && sea_off(state, p)) {
			auto base = float(state.world.province_get_building_level(p, uint8_t(economy::province_building_type::naval_base)));
			auto coast_value = 0.6f + (base > 0.0f ? 1.0f + 0.3f * base : 0.0f);
			bool in_reach = std::any_of(enemy_shores.begin(), enemy_shores.end(), [&](dcon::province_id e) { return province::direct_distance_km(state, e, p) < landing_reach_km; });
			post.value += coast_value * (in_reach ? 1.0f : 0.25f);
			if(in_reach && is_visible(state, sea_off(state, p))) {
				for(auto nl : state.world.province_get_navy_location(sea_off(state, p))) {
					if(military::are_at_war(state, nl.get_navy().get_controller_from_navy_control(), owner)) {
						post.value += 1.5f;
						break;
					}
				}
			}
		}
		if(borders) {
			float pressure = 0.0f;
			bool enemy = false;
			bool foreign = false;
			for_each_land_neighbor(state, p, [&](dcon::province_id o) {
				auto c = state.world.province_get_nation_from_province_control(o);
				if(!c || is_friendly(state, owner, o))
					return;
				foreign = true;
				if(!military::are_at_war(state, c, owner))
					return;
				enemy = true;
				if(is_visible(state, o)) {
					for(auto al : state.world.province_get_army_location(o)) {
						if(!is_rebel_army(state, al.get_army()) && military::are_at_war(state, al.get_army().get_controller_from_army_control(), owner))
							pressure += regiments_equivalent(state, al.get_army());
					}
				}
			});
			post.value += enemy ? 2.0f + std::min(pressure / 10.0f, 3.0f) : (foreign ? 0.3f : 0.0f);
		}
		if(state.world.province_get_nation_from_province_ownership(p) != owner)
			post.value += 0.5f; // an occupied province
		if(rebels) {
			auto people = state.world.province_get_demographics(p, demographics::total);
			auto militancy = people > 0.0f ? state.world.province_get_demographics(p, demographics::militancy) / people : 0.0f;
			post.value += std::clamp((militancy - 2.0f) * 0.3f, 0.0f, 2.0f);
		}
		result.push_back(post);
	}
	return result;
}

static void update_garrison(sys::state& state, dcon::battle_front_id f) {
	clean_up(state, f);
	auto owner = state.world.battle_front_get_owner(f);
	bool rebels = garrison_option(state, f, garrison_rebels);
	state.world.battle_front_set_executing(f, false);
	state.world.battle_front_set_falling_back(f, false);
	{ // states that were ceded, or given back in a peace
		auto markers = state.world.battle_front_get_fallback_line(f);
		std::vector<dcon::province_id> lost;
		for(auto p : markers) {
			if(area_of(state, owner, std::array<dcon::province_id, 1>{ p }).empty())
				lost.push_back(p);
		}
		for(auto p : lost)
			markers.remove_unique(p);
		if(markers.size() == 0) {
			end_garrison(state, f);
			return;
		}
	}
	auto area = garrison_area(state, f);

	// 1. what there is to do: armies to beat and provinces to take back
	struct task {
		dcon::province_id province;
		float opposition = 0.0f;
		float ours = 0.0f;
		float worth = 0.0f;
		std::vector<dcon::army_id> on_it;
	};
	std::vector<task> tasks;
	for(auto p : area) {
		auto controller = state.world.province_get_nation_from_province_control(p);
		bool lost = !is_friendly(state, owner, p) && (controller ? military::are_at_war(state, controller, owner) : rebels);
		task t;
		t.province = p;
		t.opposition = garrison_opposition(state, owner, p, rebels);
		if(!lost && t.opposition <= 0.0f)
			continue;
		t.worth = (t.opposition > 0.0f ? 5.0f : 0.0f) + (p == state.world.nation_get_capital(owner) ? 5.0f : 0.0f)
			+ float(state.world.province_get_building_level(p, uint8_t(economy::province_building_type::naval_base)))
			+ float(state.world.province_get_building_level(p, uint8_t(economy::province_building_type::fort)));
		tasks.push_back(std::move(t));
	}
	std::sort(tasks.begin(), tasks.end(), [](task const& a, task const& b) { return a.worth != b.worth ? a.worth > b.worth : a.province.index() < b.province.index(); });

	std::vector<dcon::army_id> open; // units without a task
	for(auto m : state.world.battle_front_get_battle_front_membership(f)) {
		auto a = m.get_army().id;
		bool in_battle = bool(state.world.army_get_battle_from_army_battle_participation(a));
		if(!in_battle && (!can_receive_orders(state, a) || under_manual_orders(state, a)))
			continue;
		auto to = in_battle ? location_of(state, a) : destination(state, a);
		auto t = std::find_if(tasks.begin(), tasks.end(), [&](task const& v) { return v.province == to; });
		if(t != tasks.end())
			t->ours += attack_value(state, a);
		if(in_battle)
			continue;
		if(t != tasks.end())
			t->on_it.push_back(a);
		else
			open.push_back(a);
	}
	constexpr float garrison_odds = 1.3f;
	for(auto& t : tasks) { // the opposition has grown: turn round while there is time
		if(t.opposition <= 0.0f || t.ours >= t.opposition)
			continue;
		for(auto a : t.on_it) {
			t.ours -= attack_value(state, a);
			open.push_back(a);
		}
		t.on_it.clear();
	}

	auto next_to = [&](dcon::army_id a, dcon::province_id p) {
		bool found = location_of(state, a) == p;
		for_each_land_neighbor(state, p, [&](dcon::province_id o) { found = found || o == location_of(state, a); });
		return found;
	};
	for(auto& t : tasks) {
		constexpr float task_reach_km = 700.0f;
		auto needed = t.opposition * garrison_odds;
		if(t.ours > 0.0f && t.ours >= needed)
			continue;
		std::vector<std::pair<float, dcon::army_id>> near_by;
		for(auto a : open) {
			if(average_org(state, a) < minimum_org_to_attack || average_strength(state, a) < minimum_strength_to_attack)
				continue;
			auto from = location_of(state, a);
			auto distance = from == t.province ? 0.0f : province::direct_distance_km(state, from, t.province);
			if(distance <= task_reach_km && state.world.province_get_connected_region_id(from) == state.world.province_get_connected_region_id(t.province))
				near_by.emplace_back(distance, a);
		}
		std::sort(near_by.begin(), near_by.end(), [](auto const& a, auto const& b) { return a.first != b.first ? a.first < b.first : a.second.index() < b.second.index(); });
		std::vector<dcon::army_id> force;
		float strength = t.ours;
		for(auto& [distance, a] : near_by) {
			if(!force.empty() && strength >= needed)
				break;
			force.push_back(a);
			strength += attack_value(state, a);
		}
		if(force.empty() || strength < needed)
			continue; // too strong for us: hold the posts instead
		for(auto a : near_by) { // rather one unit that is strong enough than several
			if(force.size() > 1 && t.ours + attack_value(state, a.second) >= needed) {
				force = { a.second };
				break;
			}
		}

		// Several units that only win together meet next to the enemy first, otherwise they would be beaten one by one
		bool together = force.size() == 1 || t.ours > 0.0f || std::all_of(force.begin(), force.end(), [&](dcon::army_id a) { return next_to(a, t.province) && !is_moving(state, a); });
		dcon::province_id meeting;
		if(!together) {
			float best = 0.0f;
			for_each_land_neighbor(state, t.province, [&](dcon::province_id o) {
				if(!is_friendly(state, owner, o) || hostile_value_in(state, owner, o) > 0.0f)
					return;
				float score = 1.0f / (1.0f + (o == location_of(state, force[0]) ? 0.0f : province::direct_distance_km(state, location_of(state, force[0]), o)));
				for(auto a : force)
					score += destination(state, a) == o ? 1.0f : 0.0f;
				if(score > best) {
					best = score;
					meeting = o;
				}
			});
			if(!meeting)
				continue;
		}
		for(auto a : force) {
			bool ordered = false;
			if(together)
				ordered = order_move(state, owner, a, t.province);
			else if(next_to(a, t.province) && !is_moving(state, a))
				ordered = true; // wait for the others here
			else
				ordered = order_safe_move(state, owner, a, meeting);
			if(ordered)
				std::erase(open, a);
		}
	}

	// 2. the others stand guard. One unit more at a time goes to where it is worth most; a post that is held already counts for more,
	// so that nobody marches back and forth over small differences.
	auto& posts_now = posts_of_garrison[f.index()];
	posts_now.clear();
	auto posts = value_garrison_posts(state, f, area);
	std::erase_if(posts, [&](garrison_post const& p) { // nobody can walk there, or it is under attack
		return garrison_opposition(state, owner, p.province, true) > 0.0f || std::none_of(open.begin(), open.end(), [&](dcon::army_id a) {
			return state.world.province_get_connected_region_id(location_of(state, a)) == state.world.province_get_connected_region_id(p.province);
		});
	});
	if(open.empty() || posts.empty())
		return;
	float regiments = 0.0f;
	for(auto a : open) {
		regiments += regiment_count(state, a);
		for(auto& p : posts)
			p.standing += destination(state, a) == p.province ? 1 : 0;
	}
	regiments /= float(open.size());
	std::vector<size_t> chosen;
	for(size_t i = 0; i < open.size(); ++i) {
		size_t best = posts.size();
		float best_score = 0.0f;
		for(size_t j = 0; j < posts.size(); ++j) {
			auto& p = posts[j];
			if(p.wanted > 0 && float(p.wanted + 1) * regiments > p.room)
				continue;
			auto score = p.value / ((1.0f + 1.3f * float(p.wanted)) * (1.0f + 0.3f * float(p.crowd))) * (p.standing > p.wanted ? 1.35f : 1.0f);
			if(score > best_score) {
				best_score = score;
				best = j;
			}
		}
		if(best == posts.size())
			break;
		if(++posts[best].wanted == 1) {
			posts_now.push_back(posts[best].province);
			for_each_land_neighbor(state, posts[best].province, [&](dcon::province_id o) {
				for(auto& p : posts)
					p.crowd += p.province == o ? 1 : 0;
			});
		}
		chosen.push_back(best);
	}
	state.world.battle_front_set_anchor(f, posts_now[0]);

	std::vector<size_t> vacant;
	for(auto c : chosen) {
		auto a = std::find_if(open.begin(), open.end(), [&](dcon::army_id v) { return destination(state, v) == posts[c].province; });
		if(a == open.end()) {
			vacant.push_back(c);
			continue;
		}
		order_move(state, owner, *a, posts[c].province);
		open.erase(a);
	}
	for(auto c : vacant) {
		auto to = posts[c].province;
		std::sort(open.begin(), open.end(), [&](dcon::army_id a, dcon::army_id b) {
			auto da = province::direct_distance_km(state, location_of(state, a), to);
			auto db = province::direct_distance_km(state, location_of(state, b), to);
			return da != db ? da < db : a.index() < b.index();
		});
		for(size_t i = 0; i < open.size() && i < 4; ++i) { // finding the way is the expensive part
			// on its way into enemies that it can not beat any more: this can not wait until it arrives
			bool turn_round = is_moving(state, open[i]) && !is_friendly(state, owner, destination(state, open[i]));
			if(turn_round ? order_move(state, owner, open[i], to) : order_safe_move(state, owner, open[i], to)) {
				open.erase(open.begin() + i);
				break;
			}
		}
	}
	for(auto a : open) { // more units than the area can feed: they stay where they are, but not among the enemy
		if(is_moving(state, a) && !is_friendly(state, owner, destination(state, a)))
			order_move(state, owner, a, posts_now[0]);
	}
}

garrison_state get_garrison_state(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	garrison_state result;
	if(!f || !state.world.battle_front_is_valid(f) || !is_garrison(state, f))
		return result;
	auto owner = state.world.battle_front_get_owner(f);
	bool rebels = garrison_option(state, f, garrison_rebels);
	auto posts = garrison_posts(f);
	result.posts = int32_t(posts.size());
	std::vector<dcon::province_id> held;
	for(auto m : state.world.battle_front_get_battle_front_membership(f)) {
		auto a = m.get_army().id;
		auto here = location_of(state, a);
		if(contains(posts, here) && !contains(held, here))
			held.push_back(here);
		if(state.world.army_get_battle_from_army_battle_participation(a)) {
			++result.fighting;
			continue;
		}
		auto to = destination(state, a);
		if(!is_land(state, to) || state.world.army_get_is_retreating(a))
			continue;
		bool rebels_there = !state.world.province_get_nation_from_province_control(to);
		for(auto al : state.world.province_get_army_location(to))
			rebels_there = rebels_there || (rebels && is_visible(state, to) && is_rebel_army(state, al.get_army()));
		if(rebels_there)
			++result.hunting;
		else if(!is_friendly(state, owner, to) || garrison_opposition(state, owner, to, false) > 0.0f)
			++result.retaking;
	}
	result.held = int32_t(held.size());
	auto area = garrison_area(state, f);
	result.provinces = int32_t(area.size());
	for(auto p : area) {
		if(!is_visible(state, p))
			continue;
		for(auto al : state.world.province_get_army_location(p)) {
			auto a = al.get_army();
			if(is_rebel_army(state, a) || military::are_at_war(state, a.get_controller_from_army_control(), owner))
				result.enemy_strength += regiments_equivalent(state, a);
		}
	}
	return result;
}

void update_front(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	if(is_invasion(state, f)) {
		update_invasion(state, f);
		return;
	}
	if(is_garrison(state, f)) {
		update_garrison(state, f);
		return;
	}
	clean_up(state, f);
	auto owner = state.world.battle_front_get_owner(f);
	if(state.world.battle_front_get_executing(f) && !military::are_at_war(state, owner, state.world.battle_front_get_target(f)))
		state.world.battle_front_set_executing(f, false); // the attack ends with the war
	auto front_stance = get_stance(state, f);

	std::vector<dcon::army_id> armies; // those that can take orders right now
	for(auto m : state.world.battle_front_get_battle_front_membership(f)) {
		if(can_receive_orders(state, m.get_army()) && !under_manual_orders(state, m.get_army()))
			armies.push_back(m.get_army());
	}

	if(state.world.battle_front_get_falling_back(f)) {
		std::vector<position> positions;
		for(auto p : state.world.battle_front_get_fallback_line(f)) {
			if(is_friendly(state, owner, p))
				positions.push_back(position{ p, 1.0f, 0.0f, 0.0f, float(military::supply_limit_in_province(state, owner, p)) });
		}
		man_positions(state, owner, armies, positions);
		return;
	}

	auto line = compute_front_line(state, f);
	if(line.empty())
		return;
	{
		// remember where the front is, for the next time the border moves
		auto anchor = state.world.battle_front_get_anchor(f);
		auto closest = *std::min_element(line.begin(), line.end(), [&](dcon::province_id a, dcon::province_id b) {
			return province::direct_distance_km(state, anchor, a) < province::direct_distance_km(state, anchor, b);
		});
		state.world.battle_front_set_anchor(f, closest);
	}
	if(armies.empty())
		return;

	auto target = state.world.battle_front_get_target(f);
	bool at_war = military::are_at_war(state, owner, target);
	bool attacking = at_war && state.world.battle_front_get_executing(f) && front_stance != stance::hold;
	auto plan = compute_offensive(state, f, line);
	bool has_objectives = state.world.battle_front_get_offensive_targets(f).size() > 0;

	// Armies busy taking a province stay until it is done.
	std::vector<dcon::army_id> on_the_line;
	std::vector<std::pair<dcon::province_id, float>> committed; // hostile provinces already being dealt with
	for(auto a : armies) {
		auto dest = destination(state, a);
		if(at_war && is_land(state, dest) && is_hostile_for_front(state, f, state.world.province_get_nation_from_province_control(dest))) {
			if(front_stance == stance::hold || !state.world.battle_front_get_executing(f)) {
				if(is_moving(state, a)) { // the offensive was halted: stop walking into enemy land, but finish sieges
					on_the_line.push_back(a);
					continue;
				}
			}
			auto it = std::find_if(committed.begin(), committed.end(), [&](auto const& c) { return c.first == dest; });
			if(it == committed.end())
				committed.emplace_back(dest, attack_value(state, a));
			else
				it->second += attack_value(state, a);
		} else {
			on_the_line.push_back(a);
		}
	}

	// A spearhead does not wait for sieges: whoever can be spared behind the tip drives on to the next province of the route.
	if(attacking && is_spearhead(state, f) && !plan.route.empty()) {
		auto route = plan.route;
		std::reverse(route.begin(), route.end()); // it was collected from the objective backwards
		for(size_t i = 0; i + 1 < route.size(); ++i) {
			std::vector<dcon::army_id> here;
			for(auto a : armies) {
				if(state.world.army_get_location_from_army_location(a) == route[i] && !is_moving(state, a))
					here.push_back(a);
			}
			if(here.size() < 2)
				continue;
			std::sort(here.begin(), here.end(), [&](dcon::army_id a, dcon::army_id b) { return average_org(state, a) > average_org(state, b); });
			float strength = 0.0f;
			std::vector<dcon::army_id> onward;
			for(size_t j = 0; j + 1 < here.size(); ++j) { // the most tired one stays for the siege
				if(average_org(state, here[j]) < minimum_org_to_attack || average_strength(state, here[j]) < minimum_strength_to_attack)
					break;
				onward.push_back(here[j]);
				strength += attack_value(state, here[j]);
			}
			auto next = route[i + 1];
			if(onward.empty() || strength < hostile_value_in(state, owner, next) * odds_required(front_stance))
				continue;
			for(auto a : onward) {
				if(order_move(state, owner, a, next))
					armies.erase(std::remove(armies.begin(), armies.end(), a), armies.end());
			}
			auto entry = std::find_if(committed.begin(), committed.end(), [&](auto const& c) { return c.first == next; });
			if(entry == committed.end())
				committed.emplace_back(next, strength);
		}
	}

	if(attacking) {
		auto required = odds_required(front_stance);
		for(auto p : line) {
			std::vector<dcon::army_id> ready;
			for(auto a : on_the_line) {
				if(state.world.army_get_location_from_army_location(a) != p || is_moving(state, a))
					continue;
				if(average_org(state, a) < minimum_org_to_attack || average_strength(state, a) < minimum_strength_to_attack)
					continue;
				if(front_stance == stance::cautious && int32_t(state.world.army_get_planning(a)) < planning_cap(state))
					continue;
				ready.push_back(a);
			}
			if(ready.empty())
				continue;

			float threat = 0.0f; // everything the enemy could throw at p if we leave it
			struct candidate {
				dcon::province_id province;
				float defenders;
				float score;
			};
			std::vector<candidate> candidates;
			for_each_land_neighbor(state, p, [&](dcon::province_id o) {
				if(!is_hostile_for_front(state, f, state.world.province_get_nation_from_province_control(o)))
					return;
				float defenders = hostile_value_in(state, owner, o);
				threat += defenders;
				if(has_objectives && !contains(plan.area, o))
					return;
				float score = 100.0f / (1.0f + defenders) - 5.0f * float(state.world.province_get_building_level(o, uint8_t(economy::province_building_type::fort)));
				if(contains(plan.route, o))
					score += 200.0f;
				candidates.push_back(candidate{ o, defenders, score });
			});
			std::sort(candidates.begin(), candidates.end(), [](candidate const& a, candidate const& b) { return a.score > b.score; });

			for(auto& c : candidates) {
				float needed = c.defenders * required;
				auto it = std::find_if(committed.begin(), committed.end(), [&](auto const& v) { return v.first == c.province; });
				float already = it != committed.end() ? it->second : 0.0f;
				if(already > needed && already > 0.0f)
					continue; // in hand

				float available = already;
				for(auto a : ready)
					available += attack_value(state, a);
				if(available < needed)
					continue;

				// Send as little as does the job, and keep somebody at home if the neighbors could walk in.
				bool leave_guard = front_stance != stance::aggressive && threat - c.defenders > 0.0f;
				size_t may_send = leave_guard && ready.size() > 0 ? ready.size() - 1 : ready.size();
				float sent = already;
				std::vector<dcon::army_id> assault;
				// a spearhead needs a second army to drive on while the first one takes the province
				size_t at_least = is_spearhead(state, f) && contains(plan.route, c.province) ? 2 : 1;
				for(size_t i = 0; i < may_send && (sent <= needed * 1.25f || assault.size() < at_least); ++i) {
					assault.push_back(ready[i]);
					sent += attack_value(state, ready[i]);
				}
				if(assault.empty() || sent < needed)
					continue;
				for(auto a : assault) {
					if(order_move(state, owner, a, c.province)) {
						on_the_line.erase(std::remove(on_the_line.begin(), on_the_line.end(), a), on_the_line.end());
						ready.erase(std::remove(ready.begin(), ready.end(), a), ready.end());
					}
				}
				if(it != committed.end())
					it->second = sent;
				else
					committed.emplace_back(c.province, sent);
				if(ready.empty())
					break;
			}
		}
	}

	std::vector<position> positions;
	positions.reserve(line.size());
	for(auto p : line) {
		position pos;
		pos.province = p;
		pos.capacity = std::max(1.0f, float(military::supply_limit_in_province(state, owner, p)) / 3.0f * 2.0f);
		float pressure = 0.0f;
		for_each_land_neighbor(state, p, [&](dcon::province_id o) {
			if(!is_hostile_for_front(state, f, state.world.province_get_nation_from_province_control(o)))
				return;
			for(auto al : state.world.province_get_army_location(o)) {
				if(is_visible(state, o))
					pressure += regiments_equivalent(state, al.get_army());
			}
		});
		pos.weight = 1.0f + pressure / 10.0f;
		// mass troops where the offensive is supposed to start
		if(front_stance != stance::hold && !plan.empty()) {
			bool narrow = plan.starts.size() * 3 <= line.size();
			if(contains(plan.starts, p)) {
				pos.weight *= is_spearhead(state, f) ? 8.0f : (narrow ? 4.0f : 2.5f);
			} else if(narrow) {
				bool beside = false;
				for_each_land_neighbor(state, p, [&](dcon::province_id o) { beside = beside || contains(plan.starts, o); });
				pos.weight *= beside ? 2.0f : 1.0f;
			}
		}
		positions.push_back(pos);
	}
	man_positions(state, owner, on_the_line, positions);
}

bool can_see(sys::state const& state, dcon::province_id p) {
	return is_visible(state, p);
}
std::recursive_mutex& plan_lock() {
	static std::recursive_mutex m;
	return m;
}

static std::atomic<uint16_t> day_done{ 0 };
sys::date planned_day() {
	sys::date d;
	d.value = day_done.load(std::memory_order::acquire); // the constructor counts from zero, the value from one
	return d;
}

void update_all(sys::state& state) {
	struct at_the_end { // whatever way this is left
		uint16_t day;
		~at_the_end() { day_done.store(day, std::memory_order::release); }
	} done{ state.current_date.value };
	static sys::date last_update;
	static uint32_t last_seed = 0;
	static uint32_t last_load = 0;
	static dcon::nation_id last_nation;
	std::lock_guard plans{ plan_lock() };
	if(last_update == state.current_date && last_seed == state.game_seed && last_load == focus_tree::games_loaded.load() && last_nation == state.local_player_nation)
		return;
	if(!state.local_player_nation || (state.world.battle_front_size() == 0 && !fleets::any_orders()))
		return;
	std::lock_guard world{ state.ugly_ui_game_interaction_hack };
	command::collector orders;
	if(last_seed != state.game_seed || state.current_date < last_update || last_load != focus_tree::games_loaded.load() || last_nation != state.local_player_nation) { // another game was loaded, or another country taken over
		last_load = focus_tree::games_loaded.load();
		order_book.clear();
		navy_order_book.clear();
		replacements.clear();
		posts_of_garrison.clear();
	}
	navies_in_use.clear();
	last_update = state.current_date;
	last_seed = state.game_seed;
	last_nation = state.local_player_nation;
	++plan_revision; // nothing that was worked out for the screen earlier in the day

	std::vector<dcon::battle_front_id> mine;
	std::vector<dcon::battle_front_id> foreign;
	state.world.for_each_battle_front([&](dcon::battle_front_id f) {
		if(state.world.battle_front_get_owner(f) == state.local_player_nation)
			mine.push_back(f);
		else
			foreign.push_back(f);
	});
	for(auto f : foreign)
		state.world.delete_battle_front(f);
	for(auto f : mine) {
		if(state.world.battle_front_is_valid(f))
			update_recruits(state, f);
		if(state.world.battle_front_is_valid(f))
			update_front(state, f);
	}
	for(auto m : list_marshals(state)) { // a marshal needs at least two armies
		if(auto rest = fronts_of_marshal(state, m); rest.size() == 1)
			put_under_marshal(state, rest[0], 0);
	}
	fleets::update(state, navies_in_use);
	command::execute(state, orders);
}

// whom a click on this province means
static dcon::nation_id opponent_at(sys::state& state, dcon::nation_id owner, dcon::province_id clicked) {
	if(!owner || !is_land(state, clicked))
		return dcon::nation_id{};
	auto controller = state.world.province_get_nation_from_province_control(clicked);
	if(controller && !is_friendly(state, owner, clicked))
		return controller;
	// one of our own provinces: face whoever is across the border, preferring somebody we are fighting
	dcon::nation_id target;
	for_each_land_neighbor(state, clicked, [&](dcon::province_id o) {
		auto c = state.world.province_get_nation_from_province_control(o);
		if(!c || is_friendly(state, owner, o))
			return;
		if(!target || (military::are_at_war(state, c, owner) && !military::are_at_war(state, target, owner)))
			target = c;
	});
	return target;
}

bool faces(sys::state& state, line_preview const& preview, dcon::nation_id controller) {
	return is_hostile(state, state.local_player_nation, preview.target, controller);
}
line_preview preview_line(sys::state& state, dcon::province_id clicked) {
	std::lock_guard plans{ plan_lock() };
	line_preview result;
	result.target = opponent_at(state, state.local_player_nation, clicked);
	result.line = compute_whole_line(state, state.local_player_nation, result.target, clicked);
	return result;
}

bool has_line(sys::state const& state, dcon::battle_front_id f) {
	return f && state.world.battle_front_is_valid(f) && bool(state.world.battle_front_get_target(f));
}

dcon::battle_front_id create_army(sys::state& state, std::vector<dcon::army_id> const& units) {
	std::lock_guard plans{ plan_lock() };
	if(!state.local_player_nation)
		return dcon::battle_front_id{};
	dcon::battle_front_id f;
	{
		std::lock_guard l{ state.ugly_ui_game_interaction_hack };
		f = state.world.create_battle_front();
		state.world.battle_front_set_owner(f, state.local_player_nation);
		state.world.battle_front_set_stance(f, uint8_t(stance::balanced));
		++plan_revision;
	}
	for(auto a : units)
		add_army(state, f, a);
	return f;
}

bool set_front_line(sys::state& state, dcon::battle_front_id f, dcon::province_id clicked) {
	std::lock_guard plans{ plan_lock() };
	if(!is_ours(state, f))
		return false;
	auto owner = state.world.battle_front_get_owner(f);
	auto target = opponent_at(state, owner, clicked);
	if(!target || compute_whole_line(state, owner, target, clicked).empty()) // no common land border
		return false;
	if(target != state.world.battle_front_get_target(f)) {
		leave_marshal(state, f);
		clear_plans(state, f);
	}
	std::lock_guard l{ state.ugly_ui_game_interaction_hack };
	if(is_invasion(state, f)) {
		state.world.battle_front_get_offensive_targets(f).clear();
		state.world.battle_front_set_executing(f, false);
		state.world.battle_front_set_stance(f, uint8_t(state.world.battle_front_get_stance(f) & ~invasion_bit));
	}
	state.world.battle_front_set_target(f, target);
	state.world.battle_front_set_anchor(f, clicked);
	++plan_revision;
	return true;
}

void clear_line(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	if(!f || !state.world.battle_front_is_valid(f))
		return;
	leave_marshal(state, f);
	clear_plans(state, f);
	std::lock_guard l{ state.ugly_ui_game_interaction_hack };
	state.world.battle_front_set_stance(f, uint8_t(state.world.battle_front_get_stance(f) & ~invasion_bit));
	state.world.battle_front_set_target(f, dcon::nation_id{});
	state.world.battle_front_set_anchor(f, dcon::province_id{});
	++plan_revision;
}

std::vector<dcon::army_id> list_free_armies(sys::state& state) {
	std::lock_guard plans{ plan_lock() };
	std::vector<dcon::army_id> result;
	if(!state.local_player_nation)
		return result;
	for(auto ac : state.world.nation_get_army_control(state.local_player_nation)) {
		auto a = ac.get_army();
		if(!front_of(state, a) && !a.get_is_ai_controlled() && !a.get_is_rebel_hunter() && military::get_effective_unit_commander(state, a) == state.local_player_nation)
			result.push_back(a.id);
	}
	return result;
}

dcon::battle_front_id create_front(sys::state& state, dcon::province_id clicked) {
	std::lock_guard plans{ plan_lock() };
	auto f = create_army(state, {});
	if(f && !set_front_line(state, f, clicked)) {
		delete_front(state, f);
		return dcon::battle_front_id{};
	}
	return f;
}

void delete_front(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	if(!f || !state.world.battle_front_is_valid(f))
		return;
	leave_marshal(state, f);
	std::lock_guard l{ state.ugly_ui_game_interaction_hack };
	state.world.delete_battle_front(f);
	++plan_revision;
}

// Armies that the player takes away are not losses: the front measures its strength anew
static void forget_strength(sys::state& state, dcon::battle_front_id f) {
	state.world.battle_front_set_wanted_infantry(f, uint16_t(0));
	state.world.battle_front_set_wanted_artillery(f, uint16_t(0));
	state.world.battle_front_set_wanted_cavalry(f, uint16_t(0));
}

void add_army(sys::state& state, dcon::battle_front_id f, dcon::army_id a) {
	std::lock_guard plans{ plan_lock() };
	if(!f || !state.world.army_is_valid(a) || military::get_effective_unit_commander(state, a) != state.world.battle_front_get_owner(f))
		return;
	// the older regiment-level army groups would fight us over every order
	std::vector<dcon::regiment_id> regiments;
	for(auto r : state.world.army_get_army_membership(a)) {
		if(r.get_regiment().get_automation())
			regiments.push_back(r.get_regiment());
	}
	for(auto r : regiments)
		state.remove_regiment_from_all_army_groups(r);

	std::lock_guard l{ state.ugly_ui_game_interaction_hack };
	if(auto old = state.world.army_get_front_from_battle_front_membership(a); old && old != f)
		forget_strength(state, old);
	if(auto old = state.world.army_get_battle_front_membership(a); old)
		state.world.delete_battle_front_membership(old);
	state.world.force_create_battle_front_membership(a, f);
	++plan_revision;
}

void remove_army(sys::state& state, dcon::army_id a) {
	std::lock_guard plans{ plan_lock() };
	if(!state.world.army_is_valid(a))
		return;
	std::lock_guard l{ state.ugly_ui_game_interaction_hack };
	if(auto old = state.world.army_get_front_from_battle_front_membership(a); old)
		forget_strength(state, old);
	if(auto old = state.world.army_get_battle_front_membership(a); old)
		state.world.delete_battle_front_membership(old);
	++plan_revision;
}

void remove_all_armies(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	if(!f)
		return;
	std::vector<dcon::army_id> members;
	for(auto m : state.world.battle_front_get_battle_front_membership(f))
		members.push_back(m.get_army());
	for(auto a : members)
		remove_army(state, a);
}

static std::vector<dcon::army_id> free_armies_near(sys::state& state, dcon::nation_id owner, std::vector<dcon::province_id> const& line) {
	constexpr float reach_km = 1000.0f;
	std::vector<dcon::army_id> found;
	if(line.empty())
		return found;
	for(auto a : state.world.in_army) {
		if(!a.is_valid() || military::get_effective_unit_commander(state, a) != owner)
			continue;
		if(a.get_is_ai_controlled() || a.get_is_rebel_hunter() || a.get_navy_from_army_transport() || a.get_battle_front_membership().get_front())
			continue;
		auto from = a.get_location_from_army_location();
		dcon::province_id nearest;
		float distance = reach_km;
		for(auto p : line) {
			auto d = from == p ? 0.0f : province::direct_distance_km(state, from, p);
			if(d < distance) {
				distance = d;
				nearest = p;
			}
		}
		if(!nearest)
			continue;
		// armies across the sea or behind a closed border stay where they are
		if(from != nearest && can_receive_orders(state, a) && command::can_move_army(state, owner, a, nearest, true).empty())
			continue;
		found.push_back(a);
	}
	return found;
}

int32_t gather_nearby(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	if(!f)
		return 0;
	auto owner = state.world.battle_front_get_owner(f);
	auto around = is_invasion(state, f) ? std::vector<dcon::province_id>{ state.world.battle_front_get_anchor(f) } : (is_garrison(state, f) ? garrison_area(state, f) : compute_front_line(state, f));
	if(is_garrison(state, f))
		std::erase_if(around, [&](dcon::province_id p) { return !is_friendly(state, owner, p); });
	if(around.empty()) {
		for(auto a : list_armies(state, f)) {
			if(auto p = location_of(state, a); is_land(state, p) && !contains(around, p))
				around.push_back(p);
		}
		if(around.empty() && state.world.nation_get_capital(owner))
			around.push_back(state.world.nation_get_capital(owner));
	}
	auto found = free_armies_near(state, owner, around);
	for(auto a : found)
		add_army(state, f, a);
	return int32_t(found.size());
}

int32_t gather_for_marshal(sys::state& state, int32_t marshal) {
	std::lock_guard plans{ plan_lock() };
	auto fronts = fronts_of_marshal(state, marshal);
	if(fronts.empty())
		return 0;
	std::vector<dcon::province_id> line;
	for(auto f : fronts) {
		for(auto p : compute_front_line(state, f))
			line.push_back(p);
	}
	auto found = free_armies_near(state, state.local_player_nation, line);
	for(auto a : found) { // each to the weakest army
		auto weakest = *std::min_element(fronts.begin(), fronts.end(), [&](dcon::battle_front_id l, dcon::battle_front_id r) { return armies_in(state, l) < armies_in(state, r); });
		add_army(state, weakest, a);
	}
	return int32_t(found.size());
}

bool toggle_armies_in(sys::state& state, dcon::battle_front_id f, dcon::province_id p) {
	std::lock_guard plans{ plan_lock() };
	if(!f || !is_land(state, p))
		return false;
	auto owner = state.world.battle_front_get_owner(f);
	std::vector<dcon::army_id> here;
	bool all_in = true;
	for(auto al : state.world.province_get_army_location(p)) {
		auto a = al.get_army();
		if(military::get_effective_unit_commander(state, a) != owner || a.get_navy_from_army_transport())
			continue;
		here.push_back(a);
		all_in = all_in && a.get_battle_front_membership().get_front() == f;
	}
	for(auto a : here) {
		if(all_in)
			remove_army(state, a);
		else
			add_army(state, f, a);
	}
	return !here.empty();
}

bool is_enemy_province(sys::state& state, dcon::province_id p) {
	if(!is_land(state, p))
		return false;
	auto c = state.world.province_get_nation_from_province_control(p);
	return c && military::are_at_war(state, c, state.local_player_nation);
}

bool set_offensive(sys::state& state, dcon::battle_front_id f, std::vector<dcon::province_id> const& provinces, bool spearhead) {
	std::lock_guard plans{ plan_lock() };
	if(!f || !state.world.battle_front_is_valid(f) || is_invasion(state, f) || is_garrison(state, f))
		return false;
	std::vector<dcon::province_id> usable;
	for(auto p : provinces) {
		if(is_land(state, p) && !contains(usable, p) && is_hostile_for_front(state, f, state.world.province_get_nation_from_province_control(p)))
			usable.push_back(p);
	}
	if(usable.empty())
		return false;
	std::lock_guard l{ state.ugly_ui_game_interaction_hack };
	auto targets = state.world.battle_front_get_offensive_targets(f);
	targets.clear();
	if(spearhead) {
		targets.push_back(usable.back()); // an arrow ends where the mouse was released
	} else {
		for(auto p : usable)
			targets.push_back(p);
	}
	state.world.battle_front_set_stance(f, uint8_t((state.world.battle_front_get_stance(f) & ~spearhead_bit) | (spearhead ? spearhead_bit : 0)));
	return true;
}

bool set_fallback(sys::state& state, dcon::battle_front_id f, std::vector<dcon::province_id> const& provinces) {
	std::lock_guard plans{ plan_lock() };
	if(!f || !state.world.battle_front_is_valid(f) || is_invasion(state, f) || is_garrison(state, f))
		return false;
	std::vector<dcon::province_id> usable;
	for(auto p : provinces) {
		if(is_land(state, p) && !contains(usable, p) && is_friendly(state, state.world.battle_front_get_owner(f), p))
			usable.push_back(p);
	}
	if(usable.empty())
		return false;
	std::lock_guard l{ state.ugly_ui_game_interaction_hack };
	auto fallback = state.world.battle_front_get_fallback_line(f);
	fallback.clear();
	for(auto p : usable)
		fallback.push_back(p);
	return true;
}

void clear_plans(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	if(!f || !state.world.battle_front_is_valid(f))
		return;
	std::lock_guard l{ state.ugly_ui_game_interaction_hack };
	if(is_garrison(state, f)) // its area is stored in the fallback line
		end_garrison(state, f);
	state.world.battle_front_get_offensive_targets(f).clear();
	state.world.battle_front_get_fallback_line(f).clear();
	state.world.battle_front_set_executing(f, false);
	state.world.battle_front_set_falling_back(f, false);
	state.world.battle_front_set_stance(f, uint8_t(state.world.battle_front_get_stance(f) & ~spearhead_bit));
}

stance get_stance(sys::state const& state, dcon::battle_front_id f) {
	if(is_garrison(state, f)) // the bits mean something else
		return stance::balanced;
	return stance(state.world.battle_front_get_stance(f) & stance_mask);
}
bool is_spearhead(sys::state const& state, dcon::battle_front_id f) {
	return (state.world.battle_front_get_stance(f) & spearhead_bit) != 0;
}
void set_stance(sys::state& state, dcon::battle_front_id f, stance s) {
	std::lock_guard plans{ plan_lock() };
	if(f && !is_garrison(state, f))
		state.world.battle_front_set_stance(f, uint8_t((state.world.battle_front_get_stance(f) & ~stance_mask) | uint8_t(s)));
}
void cycle_stance(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	if(f && !is_garrison(state, f))
		set_stance(state, f, stance((uint8_t(get_stance(state, f)) + 1) % uint8_t(stance::count)));
}

bool has_fallback(sys::state const& state, dcon::battle_front_id f) {
	return f && !is_garrison(state, f) && state.world.battle_front_get_fallback_line(f).size() > 0;
}

bool is_ours(sys::state const& state, dcon::battle_front_id f) {
	return f && state.world.battle_front_is_valid(f) && state.world.battle_front_get_owner(f) == state.local_player_nation;
}
std::vector<dcon::battle_front_id> list_fronts(sys::state& state) {
	std::lock_guard plans{ plan_lock() };
	std::vector<dcon::battle_front_id> result;
	state.world.for_each_battle_front([&](dcon::battle_front_id f) {
		if(is_ours(state, f))
			result.push_back(f);
	});
	return result;
}
std::vector<dcon::army_id> list_armies(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	std::vector<dcon::army_id> result;
	if(is_ours(state, f)) {
		for(auto m : state.world.battle_front_get_battle_front_membership(f))
			result.push_back(m.get_army());
	}
	return result;
}
dcon::battle_front_id front_of(sys::state const& state, dcon::army_id a) {
	return state.world.army_get_front_from_battle_front_membership(a);
}
int32_t color_index(dcon::battle_front_id f) {
	return f ? f.index() % color_count : 0;
}
uint32_t color_rgb(int32_t index) {
	// far apart from each other and from the map's own greens and browns; the map shader has the same list
	constexpr uint32_t colors[color_count] = { 0xF2C12E, 0x3FA7F5, 0xF0652F, 0x57D06A, 0xD55CE0, 0x35D6C7, 0xF58FB0, 0xF4F0E4 };
	return colors[index % color_count];
}

bool can_execute(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	return is_ours(state, f) && has_line(state, f) && !is_garrison(state, f) && military::are_at_war(state, state.world.battle_front_get_owner(f), state.world.battle_front_get_target(f));
}
void toggle_execute(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	if(can_execute(state, f)) {
		state.world.battle_front_set_executing(f, !state.world.battle_front_get_executing(f));
		state.world.battle_front_set_falling_back(f, false);
	}
}
void toggle_fall_back(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	if(f && !is_garrison(state, f) && (state.world.battle_front_get_falling_back(f) || has_fallback(state, f))) {
		state.world.battle_front_set_falling_back(f, !state.world.battle_front_get_falling_back(f));
		state.world.battle_front_set_executing(f, false);
	}
}

front_summary summarize(sys::state& state, dcon::battle_front_id f) {
	std::lock_guard plans{ plan_lock() };
	front_summary result;
	if(!f || !state.world.battle_front_is_valid(f))
		return result;
	auto owner = state.world.battle_front_get_owner(f);
	float planning = 0.0f;
	for(auto m : state.world.battle_front_get_battle_front_membership(f)) {
		++result.armies;
		planning += float(m.get_army().get_planning());
		result.own_strength += regiments_equivalent(state, m.get_army());
		if(m.get_army().get_battle_from_army_battle_participation())
			++result.armies_in_battle;
	}
	if(result.armies > 0 && planning_cap(state) > 0)
		result.average_planning = planning / float(result.armies) / float(planning_cap(state));

	auto line = compute_front_line(state, f);
	result.line_length = int32_t(line.size());
	std::vector<dcon::province_id> counted;
	for(auto p : line) {
		for_each_land_neighbor(state, p, [&](dcon::province_id o) {
			if(contains(counted, o) || !is_visible(state, o))
				return;
			counted.push_back(o);
			for(auto al : state.world.province_get_army_location(o)) {
				auto c = al.get_army().get_controller_from_army_control();
				if(c && c != owner && is_hostile_for_front(state, f, c))
					result.enemy_strength += regiments_equivalent(state, al.get_army());
			}
		});
	}
	return result;
}

int32_t planning_cap(sys::state const& state) {
	return std::clamp(int32_t(state.defines.alice_planning_cap), 0, 31);
}

// Planning is the attacker's counterpart to digging in: armies that wait next to the enemy prepare, and spend that preparation as a
// bonus to their dice when they attack. It is kept on the march and fades once an army is no longer near the enemy.
void update_planning(sys::state& state) {
	auto days = std::max(1, int32_t(state.defines.alice_planning_increase_each_days));
	if(state.current_date.value % days != 0)
		return;
	auto cap = planning_cap(state);
	for(auto ar : state.world.in_army) {
		if(ar.get_battle_from_army_battle_participation())
			continue; // spent by the battle itself
		auto current = ar.get_planning();
		auto owner = ar.get_controller_from_army_control();
		bool prepares = owner && owner.get_is_at_war() && !ar.get_is_retreating() && !ar.get_black_flag()
			&& !ar.get_navy_from_army_transport() && !ar.get_arrival_time();
		if(prepares) {
			auto location = ar.get_location_from_army_location();
			prepares = false;
			if(is_land(state, location)) {
				for_each_land_neighbor(state, location, [&](dcon::province_id o) {
					auto c = state.world.province_get_nation_from_province_control(o);
					prepares = prepares || (c && military::are_at_war(state, c, owner));
				});
			}
		}
		if(prepares && int32_t(current) < cap)
			ar.set_planning(uint8_t(current + 1));
		else if(!prepares && current > 0)
			ar.set_planning(uint8_t(current - 1));
	}
}

} // namespace military::fronts
