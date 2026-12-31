#include "gui_battle_bubbles.hpp"

#include <algorithm>
#include <cmath>

#include "gui_combat.hpp"
#include "gui_map_icons.hpp"
#include "military.hpp"
#include "opengl_wrapper.hpp"
#include "province.hpp"
#include "sound.hpp"
#include "system_state.hpp"
#include "text.hpp"

namespace ui {

namespace {

constexpr float bubble_average_dice = 4.5f;
constexpr int32_t bubble_ring_frames = 17;
constexpr size_t bubble_tooltip_nations = 5;

// The table of the engine, for rolls in between
float bubble_roll_effect(float roll) {
	auto low = std::floor(roll);
	auto part = roll - low;
	return military::get_combat_roll_modifier(int32_t(low)) * (1.0f - part) + military::get_combat_roll_modifier(int32_t(low) + 1) * part;
}
// The present dice hold for five days at most, after that anything can come
float bubble_expected_dice(int32_t dice) {
	return (float(dice) + bubble_average_dice) * 0.5f;
}
// Who lasts longer: how fast each side wears down the other, against how much there is to wear down
float bubble_chance(float attacker_fire, float attacker_stamina, float defender_fire, float defender_stamina) {
	auto a = attacker_fire * attacker_stamina;
	auto d = defender_fire * defender_stamina;
	if(a <= 0.0f && d <= 0.0f)
		return 0.5f;
	if(a <= 0.0f || d <= 0.0f)
		return a <= 0.0f ? 0.01f : 0.99f;
	auto ratio = std::pow(a / d, 1.5f);
	return std::clamp(ratio / (1.0f + ratio), 0.01f, 0.99f);
}
int32_t bubble_leader_attack(sys::state& state, dcon::leader_id l) {
	return int32_t(state.world.leader_trait_get_attack(military::get_leader_personality_wrapper(state, l))
		+ state.world.leader_trait_get_attack(military::get_leader_background_wrapper(state, l)));
}
int32_t bubble_leader_defense(sys::state& state, dcon::leader_id l) {
	return int32_t(state.world.leader_trait_get_defense(military::get_leader_personality_wrapper(state, l))
		+ state.world.leader_trait_get_defense(military::get_leader_background_wrapper(state, l)));
}

struct bubble_side {
	float fire = 0.0f;
	float stamina = 0.0f; // organisation that is left, in terms of the damage it takes to break it
	float left = 0.0f; // part of the units that can still fight, weighted by organisation
	int32_t units = 0;

	float worn() const { return units > 0 ? std::clamp(1.0f - left / float(units), 0.0f, 1.0f) : 1.0f; }
};

bool bubble_ship_fights(military::ship_in_battle const& s) {
	auto mode = s.flags & military::ship_in_battle::mode_mask;
	return mode == military::ship_in_battle::mode_seeking || mode == military::ship_in_battle::mode_approaching || mode == military::ship_in_battle::mode_engaged;
}

// what the tooltip tells about one side
struct bubble_side_facts {
	std::vector<std::pair<dcon::nation_id, float>> nations; // with their strength; no nation: rebels
	dcon::leader_id leader;
	int32_t in_line = 0;
	int32_t in_reserve = 0;
	float strength = 0.0f;
	float lost = 0.0f;

	void add(dcon::nation_id n, float amount) {
		auto it = std::find_if(nations.begin(), nations.end(), [&](auto const& e) { return e.first == n; });
		if(it == nations.end())
			nations.emplace_back(n, amount);
		else
			it->second += amount;
		strength += amount;
	}
};

bubble_side_facts bubble_facts(sys::state& state, dcon::land_battle_id b, bool attacker) {
	bubble_side_facts result;
	auto fat = dcon::fatten(state.world, b);
	for(auto par : fat.get_army_battle_participation()) {
		auto army = par.get_army();
		if(military::is_attacker_in_battle(state, army) != attacker)
			continue;
		float strength = 0.0f;
		for(auto m : army.get_army_membership())
			strength += m.get_regiment().get_strength();
		result.add(army.get_controller_from_army_control(), strength);
	}
	auto count = [&](auto const& line) {
		for(auto const& r : line) {
			if(r.regiment)
				++result.in_line;
		}
	};
	if(attacker) {
		result.leader = fat.get_general_from_attacking_general();
		result.lost = fat.get_attacker_infantry_lost() + fat.get_attacker_cav_lost() + fat.get_attacker_support_lost();
		count(state.world.land_battle_get_attacker_front_line(b));
		count(state.world.land_battle_get_attacker_back_line(b));
	} else {
		result.leader = fat.get_general_from_defending_general();
		result.lost = fat.get_defender_infantry_lost() + fat.get_defender_cav_lost() + fat.get_defender_support_lost();
		count(state.world.land_battle_get_defender_front_line(b));
		count(state.world.land_battle_get_defender_back_line(b));
	}
	result.in_reserve = int32_t(military::get_reserves_count_by_side(state, b, attacker));
	return result;
}

bubble_side_facts bubble_facts(sys::state& state, dcon::naval_battle_id b, bool attacker) {
	bubble_side_facts result;
	auto fat = dcon::fatten(state.world, b);
	for(auto par : fat.get_navy_battle_participation()) {
		auto navy = par.get_navy();
		if(military::is_attacker_in_battle(state, navy) != attacker)
			continue;
		auto ships = navy.get_navy_membership();
		result.add(navy.get_controller_from_navy_control(), float(ships.end() - ships.begin()));
	}
	for(auto const& s : state.world.naval_battle_get_slots(b)) {
		if(((s.flags & military::ship_in_battle::is_attacking) != 0) == attacker && bubble_ship_fights(s))
			++result.in_line;
	}
	if(attacker) {
		result.leader = fat.get_admiral_from_attacking_admiral();
		result.lost = float(fat.get_attacker_big_ships_lost() + fat.get_attacker_small_ships_lost() + fat.get_attacker_transport_ships_lost());
	} else {
		result.leader = fat.get_admiral_from_defending_admiral();
		result.lost = float(fat.get_defender_big_ships_lost() + fat.get_defender_small_ships_lost() + fat.get_defender_transport_ships_lost());
	}
	return result;
}

void bubble_describe_side(sys::state& state, bubble_side_facts& side, bool attacker, bool ours, bool at_sea, text::layout_base& contents) {
	std::sort(side.nations.begin(), side.nations.end(), [](auto const& a, auto const& b) { return a.second != b.second ? a.second > b.second : a.first.index() < b.first.index(); });
	{
		auto box = text::open_layout_box(contents);
		text::add_to_layout_box(state, contents, box, text::produce_simple_string(state, attacker ? "alice_battle_attackers" : "alice_battle_defenders"), ours ? text::text_color::green : text::text_color::gold);
		for(size_t i = 0; i < side.nations.size() && i < bubble_tooltip_nations; ++i) {
			auto n = side.nations[i].first;
			auto tag = n ? state.world.nation_get_identity_from_identity_holder(n) : state.national_definitions.rebel_id;
			text::add_to_layout_box(state, contents, box, std::string_view(i == 0 ? " " : ", "));
			text::add_to_layout_box(state, contents, box, text::embedded_flag{ tag });
			text::add_to_layout_box(state, contents, box, std::string_view(" "));
			text::add_to_layout_box(state, contents, box, n ? text::get_name(state, n) : state.world.national_identity_get_name(tag));
		}
		if(side.nations.size() > bubble_tooltip_nations)
			text::add_to_layout_box(state, contents, box, " +" + std::to_string(side.nations.size() - bubble_tooltip_nations));
		text::close_layout_box(contents, box);
	}
	auto name = side.leader ? std::string(state.to_string_view(state.world.leader_get_name(side.leader))) : text::produce_simple_string(state, "no_leader");
	text::add_line(state, contents, at_sea ? "alice_battle_admiral" : "alice_battle_general", text::variable_type::x, std::string_view(name), 15);
	if(at_sea) {
		text::add_line(state, contents, "alice_battle_ships", text::variable_type::x, int64_t(side.in_line), text::variable_type::y, int64_t(side.lost), 15);
	} else {
		text::add_line(state, contents, "alice_battle_regiments", text::variable_type::x, int64_t(side.in_line), text::variable_type::y, int64_t(side.in_reserve), 15);
		auto soldiers = state.defines.pop_size_per_regiment;
		text::add_line(state, contents, "alice_battle_soldiers", text::variable_type::x, text::pretty_integer{ int64_t(side.strength * soldiers) },
			text::variable_type::y, text::pretty_integer{ int64_t(side.lost * soldiers) }, 15);
	}
}

dcon::gfx_object_id bubble_picture(sys::state& state, std::string_view name) {
	auto it = state.ui_state.gfx_by_name.find(state.lookup_key(name));
	return it != state.ui_state.gfx_by_name.end() ? it->second : dcon::gfx_object_id{};
}
constexpr int16_t bubble_text_width = 60;
GLuint bubble_texture(sys::state& state, dcon::gfx_object_id id) {
	auto const& def = state.ui_defs.gfx[id];
	return def.primary_texture_handle ? ogl::get_texture_handle(state, def.primary_texture_handle, def.is_partially_transparent()) : 0;
}
} // namespace

battle_tone battle_outlook::tone() const {
	if(!involved)
		return battle_tone::foreign;
	auto p = percent();
	return p >= 55 ? battle_tone::winning : (p <= 45 ? battle_tone::losing : battle_tone::even);
}

battle_outlook assess_battle(sys::state& state, dcon::land_battle_id b) {
	battle_outlook result;
	auto fat = dcon::fatten(state.world, b);
	result.land = b;
	result.war = fat.get_war_from_land_battle_in_war();
	result.place = fat.get_location_from_land_battle_location();
	if(result.war) {
		auto role = military::get_role(state, result.war, state.local_player_nation);
		result.involved = role != military::war_role::none;
		result.we_attack = result.involved && (role == military::war_role::attacker) == fat.get_war_attacker_is_attacker();
	} else if(state.local_player_nation) {
		for(auto par : fat.get_army_battle_participation()) {
			if(par.get_army().get_controller_from_army_control() == state.local_player_nation) {
				result.involved = true;
				result.we_attack = military::is_attacker_in_battle(state, par.get_army());
				break;
			}
		}
	}

	auto const& att_front = state.world.land_battle_get_attacker_front_line(b);
	auto const& att_back = state.world.land_battle_get_attacker_back_line(b);
	auto const& def_front = state.world.land_battle_get_defender_front_line(b);
	auto const& def_back = state.world.land_battle_get_defender_back_line(b);
	auto width = std::min(size_t(fat.get_combat_width()), att_front.size());

	// the same modifiers as in military::land_battle_process_line_damage
	auto lead_attacker = military::get_land_battle_lead_attacker(state, b);
	auto lead_defender = military::get_land_battle_lead_defender(state, b);
	auto gas = [&](dcon::nation_id from, dcon::nation_id against) {
		return state.world.nation_get_has_gas_attack(from) && !state.world.nation_get_has_gas_defense(against) ? int32_t(state.defines.gas_attack_modifier) : 0;
	};
	auto dice = fat.get_dice_rolls();
	auto terrain = state.world.province_get_modifier_values(result.place, sys::provincial_mod_offsets::defense);
	auto attacker_roll = bubble_expected_dice(dice & 0x0F) + float(bubble_leader_attack(state, fat.get_general_from_attacking_general()) + gas(lead_attacker, lead_defender) + int32_t(-terrain));
	auto defender_roll = bubble_expected_dice((dice >> 4) & 0x0F) + float(bubble_leader_defense(state, fat.get_general_from_defending_general()) + gas(lead_defender, lead_attacker));
	auto recon = military::get_effective_battle_attacker_recon(state, b);
	auto fort = 1.0f;
	auto controller = state.world.province_get_nation_from_province_control(result.place);
	if(lead_attacker ? !controller || military::are_at_war(state, lead_attacker, controller) : bool(controller))
		fort += state.defines.alice_fort_mil_tactics_discipline_per_level * float(military::get_combat_fort_level(state, result.place));

	bubble_side att, def;
	auto broken = state.defines.alice_reg_move_to_reserve_org;
	auto stats_of = [&](dcon::regiment_id r) -> auto const& {
		return state.world.nation_get_unit_stats(military::tech_nation_for_regiment(state, r), state.world.regiment_get_type(r));
	};
	auto add_stamina = [&](bubble_side& side, dcon::regiment_id r) {
		auto org = state.world.regiment_get_org(r);
		++side.units;
		if(state.world.regiment_get_strength(r) <= 0.0f || org <= broken)
			return;
		side.left += (org - broken) / std::max(0.1f, 1.0f - broken);
		side.stamina += (org - broken) * military::unit_get_effective_default_org(state, r) * std::max(0.1f, stats_of(r).discipline_or_evasion) * (1.0f + state.world.regiment_get_experience(r));
	};
	auto add_line = [&](bubble_side& side, auto const& line, auto const& enemy_front, bool attacking, bool back) {
		for(size_t i = 0; i < width; ++i) {
			auto r = line[i];
			if(!r.regiment)
				continue;
			add_stamina(side, r.regiment);
			auto roll = attacking ? attacker_roll + float(r.get_planning()) : defender_roll;
			if(r.get_crossing() == military::battle_regiment::crossing_strait)
				roll += float(military::strait_crossing_modifier);
			else if(r.get_crossing() == military::battle_regiment::crossing_river)
				roll += float(military::river_crossing_modifier);
			auto reach = 1.0f;
			if(auto target = military::get_land_combat_target(state, r.regiment, int32_t(i), enemy_front); target.regiment)
				roll -= float(military::get_effective_regiment_dig_in(state, target, recon));
			else
				reach = 0.25f; // nobody there now, but the lines move
			auto const& stats = stats_of(r.regiment);
			side.fire += reach * state.world.regiment_get_strength(r.regiment) * ((attacking ? stats.attack_or_gun_power : stats.defence_or_hull) * 0.1f + 1.0f)
				* (back ? stats.support : 1.0f) * bubble_roll_effect(roll);
		}
	};
	add_line(att, att_front, def_front, true, false);
	add_line(att, att_back, def_front, true, true);
	add_line(def, def_front, att_front, false, false);
	add_line(def, def_back, att_front, false, true);
	for(auto const& r : state.world.land_battle_get_reserves(b)) {
		if(r.regiment)
			add_stamina(r.get_is_attacking() ? att : def, r.regiment);
	}
	result.attacker_chance = bubble_chance(att.fire / fort, att.stamina, def.fire, def.stamina);
	result.progress = result.attacker_chance < 0.5f ? att.worn() : def.worn();
	result.size = float(att.units + def.units);
	return result;
}

battle_outlook assess_battle(sys::state& state, dcon::naval_battle_id b) {
	battle_outlook result;
	auto fat = dcon::fatten(state.world, b);
	result.naval = b;
	result.war = fat.get_war_from_naval_battle_in_war();
	result.place = fat.get_location_from_naval_battle_location();
	auto role = military::get_role(state, result.war, state.local_player_nation);
	result.involved = role != military::war_role::none;
	result.we_attack = result.involved && (role == military::war_role::attacker) == fat.get_war_attacker_is_attacker();

	auto slots = state.world.naval_battle_get_slots(b);
	bubble_side att, def;
	uint32_t ships[2] = { 0, 0 }; // defender, attacker
	uint32_t big_ships[2] = { 0, 0 };
	for(auto const& s : slots) {
		if(bubble_ship_fights(s)) {
			auto side = (s.flags & military::ship_in_battle::is_attacking) != 0 ? 1 : 0;
			++ships[side];
			if((s.flags & military::ship_in_battle::type_mask) == military::ship_in_battle::type_big)
				++big_ships[side];
		}
	}
	for(auto const& s : slots) {
		if(!bubble_ship_fights(s) || !state.world.ship_is_valid(s.ship))
			continue;
		auto attacking = (s.flags & military::ship_in_battle::is_attacking) != 0;
		auto& side = attacking ? att : def;
		auto owner = state.world.navy_get_controller_from_navy_control(state.world.ship_get_navy_from_navy_membership(s.ship));
		auto const& stats = state.world.nation_get_unit_stats(owner, state.world.ship_get_type(s.ship));
		auto strength = state.world.ship_get_strength(s.ship);
		auto enemy = attacking ? 0 : 1;
		auto worth_torpedoing = ships[enemy] > 0 ? float(big_ships[enemy]) / float(ships[enemy]) : 0.0f;
		side.fire += strength * (stats.attack_or_gun_power + stats.siege_or_torpedo_attack * worth_torpedoing);
		side.stamina += strength * stats.defence_or_hull * (0.5f + 0.5f * state.world.ship_get_org(s.ship)) * (1.0f + state.world.ship_get_experience(s.ship))
			/ std::max(0.1f, 1.0f - stats.discipline_or_evasion);
		side.left += strength;
	}
	att.units = fat.get_attacker_big_ships() + fat.get_attacker_small_ships() + fat.get_attacker_transport_ships();
	def.units = fat.get_defender_big_ships() + fat.get_defender_small_ships() + fat.get_defender_transport_ships();
	auto dice = fat.get_dice_rolls();
	att.fire *= bubble_roll_effect(bubble_expected_dice(dice & 0x0F) + float(bubble_leader_attack(state, fat.get_admiral_from_attacking_admiral())))
		* military::get_damage_reduction_stacking_penalty(state, ships[1], ships[0]);
	def.fire *= bubble_roll_effect(bubble_expected_dice((dice >> 4) & 0x0F) + float(bubble_leader_defense(state, fat.get_admiral_from_defending_admiral())))
		* military::get_damage_reduction_stacking_penalty(state, ships[0], ships[1]);
	result.attacker_chance = bubble_chance(att.fire, att.stamina, def.fire, def.stamina);
	result.progress = result.attacker_chance < 0.5f ? att.worn() : def.worn();
	result.size = float(ships[0] + ships[1]);
	return result;
}

bool still_fought(sys::state& state, battle_outlook const& b) {
	if(b.land)
		return state.world.land_battle_is_valid(b.land) && state.world.land_battle_get_location_from_land_battle_location(b.land) == b.place;
	return b.naval && state.world.naval_battle_is_valid(b.naval) && state.world.naval_battle_get_location_from_naval_battle_location(b.naval) == b.place;
}
sys::date battle_start(sys::state& state, battle_outlook const& b) {
	return b.land ? state.world.land_battle_get_start_date(b.land) : state.world.naval_battle_get_start_date(b.naval);
}

void describe_battle(sys::state& state, battle_outlook const& b, text::columnar_layout& contents) {
	if(!still_fought(state, b))
		return;
	text::add_line(state, contents, b.land ? "alice_battle_of" : "alice_battle_of_sea", text::variable_type::x, state.world.province_get_name(b.place));
	{
		auto box = text::open_layout_box(contents);
		text::add_to_layout_box(state, contents, box, text::produce_simple_string(state, b.involved ? "alice_battle_our_chance" : "alice_battle_their_chance"));
		auto tone = b.tone();
		text::add_to_layout_box(state, contents, box, " " + std::to_string(b.percent()) + "%",
			tone == battle_tone::winning ? text::text_color::green : (tone == battle_tone::losing ? text::text_color::red : text::text_color::yellow));
		text::close_layout_box(contents, box);
	}
	text::add_line(state, contents, "alice_battle_days", text::variable_type::x, int64_t(std::max(1, state.current_date.value - battle_start(state, b).value + 1)));
	for(auto attacker : { true, false }) {
		text::add_line_break_to_layout(state, contents);
		auto side = b.land ? bubble_facts(state, b.land, attacker) : bubble_facts(state, b.naval, attacker);
		bubble_describe_side(state, side, attacker, b.involved && b.we_attack == attacker, !b.land, contents);
	}
}

void open_battle_at(sys::state& state, dcon::province_id p) {
	auto open = [&](element_base* window, element_base* other) {
		if(window->is_visible()) {
			window->impl_on_update(state);
			return;
		}
		window->set_visible(state, true);
		if(state.ui_state.province_window) {
			state.ui_state.province_window->set_visible(state, false);
			state.set_selected_province(dcon::province_id{});
		}
		if(other)
			other->set_visible(state, false);
	};
	if(auto land = state.world.province_get_land_battle_location(p); land.begin() != land.end() && state.ui_state.army_combat_window) {
		static_cast<land_combat_window*>(state.ui_state.army_combat_window)->battle = (*land.begin()).get_battle();
		open(state.ui_state.army_combat_window, state.ui_state.naval_combat_window);
	} else if(auto naval = state.world.province_get_naval_battle_location(p); naval.begin() != naval.end() && state.ui_state.naval_combat_window) {
		static_cast<naval_combat_window*>(state.ui_state.naval_combat_window)->battle = (*naval.begin()).get_battle();
		open(state.ui_state.naval_combat_window, state.ui_state.army_combat_window);
	}
}

void battle_bubbles_window::on_create(sys::state& state) noexcept {
	window_element_base::on_create(state);
	number_font = text::name_into_font_id(state, "Arial16");
	small_font = text::name_into_font_id(state, "Arial12");
	disc = bubble_picture(state, "GFX_alice_battle_bubble");
	ring = bubble_picture(state, "GFX_alice_battle_bubble_ring");
}

void battle_bubbles_window::on_update(sys::state& state) noexcept {
	bubbles.clear();
	auto seen = [&](dcon::province_id p) { return p && state.map_state.visible_provinces[province::to_map_id(p)]; };
	auto add = [&](battle_outlook const& b) {
		if(b.place && (b.involved || seen(b.place)))
			bubbles.push_back(bubble{ b, state.map_state.normalize_map_coord(state.world.province_get_mid_point(b.place)).data });
	};
	auto our_war = [&](dcon::war_id w) { return !w || military::get_role(state, w, state.local_player_nation) != military::war_role::none; };
	for(auto b : state.world.in_land_battle) {
		if(seen(b.get_location_from_land_battle_location()) || our_war(b.get_war_from_land_battle_in_war()))
			add(assess_battle(state, b.id));
	}
	for(auto b : state.world.in_naval_battle) {
		if(seen(b.get_location_from_naval_battle_location()) || our_war(b.get_war_from_naval_battle_in_war()))
			add(assess_battle(state, b.id));
	}
	// the first ones collect their neighbours: ours, and the largest
	std::sort(bubbles.begin(), bubbles.end(), [](bubble const& a, bubble const& b) {
		if(a.battle.involved != b.battle.involved)
			return a.battle.involved;
		return a.battle.size != b.battle.size ? a.battle.size > b.battle.size : a.battle.place.index() < b.battle.place.index();
	});
	arrange(state);
}

// where the bubbles are on the screen now
void battle_bubbles_window::arrange(sys::state& state) {
	markers.clear();
	auto zoom = state.map_state.get_zoom();
	if(zoom <= battle_bubble_cutoff)
		return;
	// between the two unit counters of the battle, or in the middle of the province if there are none
	bool with_units = zoom > map::zoom_close;
	glm::vec2 offset{ 0.0f, 0.0f };
	if(zoom >= big_counter_cutoff) {
		diameter = 42.0f;
		offset = glm::vec2{ -1.0f, -47.0f };
	} else if(with_units) {
		diameter = 34.0f;
		offset = glm::vec2{ -9.0f, -25.0f };
	} else {
		diameter = 24.0f + 6.0f * (zoom - battle_bubble_cutoff) / (map::zoom_close - battle_bubble_cutoff);
	}
	auto screen_size = glm::vec2{ float(state.x_size), float(state.y_size) } / state.user_settings.ui_scale;
	for(size_t i = 0; i < bubbles.size(); ++i) {
		auto& b = bubbles[i];
		b.marker = -1;
		screen_space::point_ui at;
		if(!state.map_state.map_to_screen(map_space::point_normalized_inverted_y{ b.at }, screen_size, state.user_settings.map_is_globe, at, { 50.0f, 50.0f }))
			continue;
		at.data += offset;
		if(!with_units) {
			auto found = std::find_if(markers.begin(), markers.end(), [&](marker const& m) {
				return std::abs(m.x - at.data.x) < diameter * 0.9f && std::abs(m.y - at.data.y) < diameter * 0.9f;
			});
			if(found != markers.end()) {
				b.marker = int32_t(found - markers.begin());
				++found->count;
				if(b.battle.involved == bubbles[found->lead].battle.involved) { // the chance is only about battles of the same kind
					found->chance += b.battle.chance() * b.battle.size;
					found->progress += b.battle.progress * b.battle.size;
					found->weight += b.battle.size;
				}
				continue;
			}
		}
		b.marker = int32_t(markers.size());
		auto weight = std::max(1.0f, b.battle.size);
		markers.push_back(marker{ int32_t(i), at.data.x, at.data.y, 1, weight, b.battle.chance() * weight, b.battle.progress * weight });
	}
}

void battle_bubbles_window::draw_text(sys::state& state, std::string const& what, uint16_t font, float center_x, float center_y) {
	if(auto locale = state.font_collection.get_current_locale(); locale != text_locale) { // it may come with other fonts
		text_cache.clear();
		text_locale = locale;
	}
	auto [it, is_new] = text_cache.try_emplace(what + (font == small_font ? "s" : ""));
	if(is_new) {
		text::single_line_layout maker{ it->second, text::layout_parameters{ 0, 0, bubble_text_width, 30, font, 0, text::alignment::center, text::text_color::white, true, true }, text::layout_base::rtl_status::ltr };
		maker.add_text(state, what);
	}
	auto top = std::round(center_y - state.font_collection.line_height(state, font) * 0.5f);
	for(auto const& t : it->second.contents) {
		auto left = std::round(center_x - float(bubble_text_width) * 0.5f + t.x);
		ogl::render_text(state, t.unicodechars, ogl::color_modification::none, left + 1.0f, top + 1.0f, ogl::color3f{ 0.0f, 0.0f, 0.0f }, font);
		ogl::render_text(state, t.unicodechars, ogl::color_modification::none, left, top, ogl::color3f{ 1.0f, 1.0f, 1.0f }, font);
	}
}

void battle_bubbles_window::impl_render(sys::state& state, int32_t x, int32_t y) noexcept {
	arrange(state);
	if(markers.empty() || !disc || !ring)
		return;
	auto disc_texture = bubble_texture(state, disc);
	auto ring_texture = bubble_texture(state, ring);
	bool under_mouse = state.ui_state.under_mouse == this;
	for(size_t i = markers.size(); i-- > 0;) { // the most important one on top
		auto const& m = markers[i];
		auto shown = bubbles[m.lead].battle;
		if(m.count > 1) { // only the numbers matter here
			auto chance = m.chance / m.weight;
			shown.attacker_chance = shown.involved && !shown.we_attack ? 1.0f - chance : chance;
			shown.progress = m.progress / m.weight;
		}
		auto size = under_mouse && bubbles[m.lead].battle.place == hovered ? diameter + 4.0f : diameter;
		auto left = std::round(m.x - size * 0.5f);
		auto top = std::round(m.y - size * 0.5f);
		ogl::render_subsprite(state, ogl::color_modification::none, int32_t(shown.tone()), 4, left, top, size, size, disc_texture, ui::rotation::upright, false, false);
		ogl::render_tinted_subsprite(state, std::clamp(int32_t(shown.progress * float(bubble_ring_frames - 1) + 0.5f), 0, bubble_ring_frames - 1), bubble_ring_frames,
			left, top, size, size, 0.95f, 0.80f, 0.42f, ring_texture, ui::rotation::upright, false, false);
		// the disc sits a little above the middle of its picture, the shadow is below
		draw_text(state, std::to_string(shown.percent()), diameter >= 32.0f ? number_font : small_font, m.x, m.y - size * 0.015f);
		if(m.count > 1) {
			ogl::render_alpha_colored_rect(state, std::round(m.x + size * 0.2f), std::round(m.y + size * 0.22f), 18.0f, 13.0f, 0.05f, 0.06f, 0.05f, 0.85f);
			draw_text(state, "x" + std::to_string(m.count), small_font, std::round(m.x + size * 0.2f) + 9.0f, std::round(m.y + size * 0.22f) + 6.0f);
		}
	}
}

mouse_probe battle_bubbles_window::impl_probe_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept {
	if(state.map_state.get_zoom() <= battle_bubble_cutoff) // not drawn
		return mouse_probe{ nullptr, xy_pair{} };
	auto reach = diameter * 0.47f;
	for(auto const& m : markers) {
		auto dx = float(x) - m.x;
		auto dy = float(y) - m.y;
		if(dx * dx + dy * dy <= reach * reach) {
			hovered = bubbles[m.lead].battle.place;
			return mouse_probe{ this, xy_pair{ int16_t(x), int16_t(y) } };
		}
	}
	return mouse_probe{ nullptr, xy_pair{} };
}

battle_bubbles_window::marker const* battle_bubbles_window::find_hovered() const {
	auto it = std::find_if(markers.begin(), markers.end(), [&](marker const& m) { return bubbles[m.lead].battle.place == hovered; });
	return it != markers.end() ? &*it : nullptr;
}

void battle_bubbles_window::tooltip_position(sys::state& state, int32_t x, int32_t y, int32_t& ident, urect& subrect) noexcept {
	auto m = find_hovered();
	ident = m ? hovered.index() * 64 + std::min(m->count, 63) : -1;
	if(m) {
		subrect.top_left = xy_pair{ int16_t(m->x - diameter * 0.5f), int16_t(m->y - diameter * 0.5f) };
		subrect.size = xy_pair{ int16_t(diameter), int16_t(diameter) };
	}
}

void battle_bubbles_window::update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept {
	auto m = find_hovered();
	if(!m)
		return;
	if(m->count == 1) {
		describe_battle(state, bubbles[m->lead].battle, contents);
		text::add_line(state, contents, "alice_battle_click_tt");
		return;
	}
	constexpr int32_t most = 12;
	text::add_line(state, contents, "alice_battle_several", text::variable_type::x, int64_t(m->count));
	int32_t listed = 0;
	for(auto const& b : bubbles) {
		if(b.marker != int32_t(m - markers.data()) || ++listed > most)
			continue;
		auto box = text::open_layout_box(contents, 15);
		auto tone = b.battle.tone();
		text::add_to_layout_box(state, contents, box, state.world.province_get_name(b.battle.place));
		text::add_to_layout_box(state, contents, box, ": " + std::to_string(b.battle.percent()) + "%", tone == battle_tone::winning ? text::text_color::green
			: (tone == battle_tone::losing ? text::text_color::red : (tone == battle_tone::even ? text::text_color::yellow : text::text_color::light_grey)));
		text::close_layout_box(contents, box);
	}
	if(listed > most)
		text::add_line(state, contents, "alice_battle_more", text::variable_type::x, int64_t(listed - most), 15);
	text::add_line(state, contents, "alice_battle_several_tt");
}

void battle_bubbles_window::act(sys::state& state) {
	auto m = find_hovered();
	if(!m)
		return;
	sound::play_interface_sound(state, sound::get_click_sound(state), state.user_settings.interface_volume * state.user_settings.master_volume);
	auto place = bubbles[m->lead].battle.place;
	if(m->count > 1) { // closer, so that they part
		if(state.map_state.get_zoom() < map::zoom_very_close)
			state.map_state.zoom = map::zoom_very_close;
		state.map_state.center_map_on_province(state, place);
	} else {
		open_battle_at(state, place);
	}
}
message_result battle_bubbles_window::on_lbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept {
	if(!state.user_settings.left_mouse_click_hold_and_release)
		act(state);
	return message_result::consumed;
}
message_result battle_bubbles_window::on_lbutton_up(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods, bool under_mouse) noexcept {
	if(state.user_settings.left_mouse_click_hold_and_release && under_mouse)
		act(state);
	return message_result::consumed;
}

}
