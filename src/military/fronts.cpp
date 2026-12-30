#include "fronts.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>
#include <unordered_map>

#include "ai.hpp"
#include "commands.hpp"
#include "constants.hpp"
#include "dcon_generated.hpp"
#include "military.hpp"
#include "province.hpp"
#include "system_state.hpp"

namespace military::fronts {

namespace {

constexpr float minimum_org_to_attack = 0.5f;
constexpr float minimum_strength_to_attack = 0.4f; // average regiment strength
constexpr uint8_t stance_mask = 0x07;
constexpr uint8_t spearhead_bit = 0x08; // shares the byte with the stance
constexpr int32_t manual_rest_days = 5;

// What we told each army last. An army on its way to anywhere else was sent there by the player, and the plan leaves it alone until it
// has arrived and had a few days there. Not saved: after loading, armies on the march simply finish their march first.
struct order_record {
	dcon::province_id latest;
	dcon::province_id previous; // the latest order may still be on its way to the game thread
	sys::date hands_off_until;
};
std::unordered_map<int32_t, order_record> order_book;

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

bool is_visible(sys::state const& state, dcon::province_id p) {
	auto idx = province::to_map_id(p);
	if(idx >= state.map_state.visible_provinces.size())
		return true;
	return state.map_state.visible_provinces[idx];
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

bool under_manual_orders(sys::state& state, dcon::army_id a) {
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
		state.world.battle_front_set_stance(f, uint8_t(state.world.battle_front_get_stance(f) & stance_mask));
	}
}

} // namespace

bool is_hostile_for_front(sys::state& state, dcon::battle_front_id f, dcon::nation_id controller) {
	if(!controller)
		return false;
	auto owner = state.world.battle_front_get_owner(f);
	auto target = state.world.battle_front_get_target(f);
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

std::vector<dcon::province_id> compute_front_line(sys::state& state, dcon::battle_front_id f) {
	auto owner = state.world.battle_front_get_owner(f);
	auto anchor = state.world.battle_front_get_anchor(f);

	std::vector<dcon::province_id> border;
	std::vector<std::vector<dcon::province_id>> facing;
	for(int32_t i = 0; i < state.province_definitions.first_sea_province.index(); ++i) {
		dcon::province_id p{ dcon::province_id::value_base_t(i) };
		if(!is_friendly(state, owner, p))
			continue;
		std::vector<dcon::province_id> enemies;
		for_each_land_neighbor(state, p, [&](dcon::province_id o) {
			if(is_hostile_for_front(state, f, state.world.province_get_nation_from_province_control(o)))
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

offensive_plan compute_offensive(sys::state& state, dcon::battle_front_id f, std::vector<dcon::province_id> const& line) {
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

void update_front(sys::state& state, dcon::battle_front_id f) {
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

void update_all(sys::state& state) {
	static sys::date last_update;
	static uint32_t last_seed = 0;
	if(last_update == state.current_date && last_seed == state.game_seed)
		return;
	if(!state.local_player_nation || state.world.battle_front_size() == 0)
		return;
	// The game thread holds this lock while it runs a day. Never wait for it: just try again on the next update.
	std::unique_lock lock{ state.ugly_ui_game_interaction_hack, std::try_to_lock };
	if(!lock.owns_lock())
		return;
	if(last_seed != state.game_seed || state.current_date < last_update)
		order_book.clear(); // another game was loaded
	last_update = state.current_date;
	last_seed = state.game_seed;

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
	for(auto f : mine)
		update_front(state, f);
}

dcon::battle_front_id create_front(sys::state& state, dcon::province_id clicked) {
	auto owner = state.local_player_nation;
	if(!owner || !is_land(state, clicked))
		return dcon::battle_front_id{};

	auto controller = state.world.province_get_nation_from_province_control(clicked);
	dcon::nation_id target;
	if(controller && !is_friendly(state, owner, clicked)) {
		target = controller;
	} else {
		// one of our own provinces: face whoever is across the border, preferring somebody we are fighting
		for_each_land_neighbor(state, clicked, [&](dcon::province_id o) {
			auto c = state.world.province_get_nation_from_province_control(o);
			if(!c || is_friendly(state, owner, o))
				return;
			if(!target || (military::are_at_war(state, c, owner) && !military::are_at_war(state, target, owner)))
				target = c;
		});
	}
	if(!target)
		return dcon::battle_front_id{};

	std::lock_guard l{ state.ugly_ui_game_interaction_hack };
	auto f = state.world.create_battle_front();
	state.world.battle_front_set_owner(f, owner);
	state.world.battle_front_set_target(f, target);
	state.world.battle_front_set_anchor(f, clicked);
	state.world.battle_front_set_stance(f, uint8_t(stance::balanced));
	if(compute_front_line(state, f).empty()) { // no common land border
		state.world.delete_battle_front(f);
		return dcon::battle_front_id{};
	}
	return f;
}

void delete_front(sys::state& state, dcon::battle_front_id f) {
	if(!f || !state.world.battle_front_is_valid(f))
		return;
	std::lock_guard l{ state.ugly_ui_game_interaction_hack };
	state.world.delete_battle_front(f);
}

void add_army(sys::state& state, dcon::battle_front_id f, dcon::army_id a) {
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
	if(auto old = state.world.army_get_battle_front_membership(a); old)
		state.world.delete_battle_front_membership(old);
	state.world.force_create_battle_front_membership(a, f);
}

void remove_army(sys::state& state, dcon::army_id a) {
	if(!state.world.army_is_valid(a))
		return;
	std::lock_guard l{ state.ugly_ui_game_interaction_hack };
	if(auto old = state.world.army_get_battle_front_membership(a); old)
		state.world.delete_battle_front_membership(old);
}

void remove_all_armies(sys::state& state, dcon::battle_front_id f) {
	if(!f)
		return;
	std::vector<dcon::army_id> members;
	for(auto m : state.world.battle_front_get_battle_front_membership(f))
		members.push_back(m.get_army());
	for(auto a : members)
		remove_army(state, a);
}

int32_t gather_nearby(sys::state& state, dcon::battle_front_id f) {
	constexpr float reach_km = 1000.0f;
	if(!f)
		return 0;
	auto owner = state.world.battle_front_get_owner(f);
	auto line = compute_front_line(state, f);
	if(line.empty())
		return 0;
	std::vector<dcon::army_id> found;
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
	for(auto a : found)
		add_army(state, f, a);
	return int32_t(found.size());
}

bool toggle_armies_in(sys::state& state, dcon::battle_front_id f, dcon::province_id p) {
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
	if(!f || !state.world.battle_front_is_valid(f))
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
	state.world.battle_front_set_stance(f, uint8_t((state.world.battle_front_get_stance(f) & stance_mask) | (spearhead ? spearhead_bit : 0)));
	return true;
}

bool set_fallback(sys::state& state, dcon::battle_front_id f, std::vector<dcon::province_id> const& provinces) {
	if(!f || !state.world.battle_front_is_valid(f))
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
	if(!f || !state.world.battle_front_is_valid(f))
		return;
	std::lock_guard l{ state.ugly_ui_game_interaction_hack };
	state.world.battle_front_get_offensive_targets(f).clear();
	state.world.battle_front_get_fallback_line(f).clear();
	state.world.battle_front_set_executing(f, false);
	state.world.battle_front_set_falling_back(f, false);
	state.world.battle_front_set_stance(f, uint8_t(state.world.battle_front_get_stance(f) & stance_mask));
}

stance get_stance(sys::state const& state, dcon::battle_front_id f) {
	return stance(state.world.battle_front_get_stance(f) & stance_mask);
}
bool is_spearhead(sys::state const& state, dcon::battle_front_id f) {
	return (state.world.battle_front_get_stance(f) & spearhead_bit) != 0;
}
void set_stance(sys::state& state, dcon::battle_front_id f, stance s) {
	if(f)
		state.world.battle_front_set_stance(f, uint8_t((state.world.battle_front_get_stance(f) & ~stance_mask) | uint8_t(s)));
}
void cycle_stance(sys::state& state, dcon::battle_front_id f) {
	if(f)
		set_stance(state, f, stance((uint8_t(get_stance(state, f)) + 1) % uint8_t(stance::count)));
}

bool is_ours(sys::state const& state, dcon::battle_front_id f) {
	return f && state.world.battle_front_is_valid(f) && state.world.battle_front_get_owner(f) == state.local_player_nation;
}
std::vector<dcon::battle_front_id> list_fronts(sys::state& state) {
	std::vector<dcon::battle_front_id> result;
	state.world.for_each_battle_front([&](dcon::battle_front_id f) {
		if(is_ours(state, f))
			result.push_back(f);
	});
	return result;
}
std::vector<dcon::army_id> list_armies(sys::state& state, dcon::battle_front_id f) {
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
	return is_ours(state, f) && military::are_at_war(state, state.world.battle_front_get_owner(f), state.world.battle_front_get_target(f));
}
void toggle_execute(sys::state& state, dcon::battle_front_id f) {
	if(can_execute(state, f)) {
		state.world.battle_front_set_executing(f, !state.world.battle_front_get_executing(f));
		state.world.battle_front_set_falling_back(f, false);
	}
}
void toggle_fall_back(sys::state& state, dcon::battle_front_id f) {
	if(f && (state.world.battle_front_get_falling_back(f) || state.world.battle_front_get_fallback_line(f).size() > 0)) {
		state.world.battle_front_set_falling_back(f, !state.world.battle_front_get_falling_back(f));
		state.world.battle_front_set_executing(f, false);
	}
}

front_summary summarize(sys::state& state, dcon::battle_front_id f) {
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
