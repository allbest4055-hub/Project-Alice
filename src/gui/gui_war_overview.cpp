#include "gui_war_overview.hpp"

#include <algorithm>
#include <cmath>

#include "commands.hpp"
#include "gui_battle_bubbles.hpp"
#include "gui_templates.hpp"
#include "nations.hpp"
#include "opengl_wrapper.hpp"
#include "province.hpp"
#include "province_templates.hpp"
#include "system_state.hpp"
#include "text.hpp"

namespace ui {

namespace {

constexpr int32_t war_row_height = 22;
constexpr int32_t war_chip_step = 88;
constexpr int32_t war_chips_left = 560;
constexpr int32_t war_chips_top = 124;
constexpr int32_t war_outliner_width = 256;
constexpr int32_t war_battles_top = 296;
constexpr int32_t war_finished_top = 405;
constexpr int32_t war_goals_top = 296;
constexpr int32_t war_reserves_age = 10; // days: counting every pop of every participant each day would be slow

// --- finished battles, of the player's own armies and navies only: the game reports no others

struct war_finished_battle {
	dcon::war_id war;
	sys::date war_start; // a war's id is used again after its end
	sys::date date;
	dcon::province_id place;
	bool at_sea = false;
	bool won = false;
	float our_losses = 0.0f; // soldiers or ships
	float their_losses = 0.0f;
	float score = 0.0f;
	dcon::nation_id us;
	dcon::nation_id them;
};
struct war_losses {
	dcon::war_id war;
	sys::date war_start;
	sys::date last;
	float soldiers[2] = { 0.0f, 0.0f }; // ours, theirs
	float ships[2] = { 0.0f, 0.0f };
};
constexpr size_t war_most_finished = 60;
std::vector<war_finished_battle> war_finished; // the latest is the last
std::vector<war_losses> war_loss_totals;

// an older game was loaded: what was still to come there did not happen
void war_forget_future(sys::state& state) {
	std::erase_if(war_finished, [&](war_finished_battle const& b) { return b.date > state.current_date; });
	std::erase_if(war_loss_totals, [&](war_losses const& l) { return l.last > state.current_date || !state.world.war_is_valid(l.war) || state.world.war_get_start_date(l.war) != l.war_start; });
}

void war_remember(sys::state& state, war_finished_battle b, dcon::nation_id attacker, dcon::nation_id defender) {
	war_forget_future(state);
	b.war = military::find_war_between(state, attacker, defender);
	if(!b.war) // rebels, or peace since then
		return;
	b.war_start = state.world.war_get_start_date(b.war);
	b.date = state.current_date;
	war_finished.push_back(b);
	if(war_finished.size() > war_most_finished)
		war_finished.erase(war_finished.begin());
	auto it = std::find_if(war_loss_totals.begin(), war_loss_totals.end(), [&](war_losses const& l) { return l.war == b.war; });
	if(it == war_loss_totals.end()) {
		war_loss_totals.push_back(war_losses{ b.war, b.war_start, b.date });
		it = war_loss_totals.end() - 1;
	}
	it->last = b.date;
	auto& sums = b.at_sea ? it->ships : it->soldiers;
	sums[0] += b.our_losses;
	sums[1] += b.their_losses;
}

// --- what the overview shows, put together once per update

struct war_side_view {
	std::vector<dcon::nation_id> nations; // the leader first
	int32_t regiments = 0;
	int32_t ships = 0;
	int32_t reserves = 0;
	float exhaustion = 0.0f;
	std::vector<dcon::province_id> occupied; // provinces of the other side that this one holds
};
struct war_goal_view {
	dcon::wargoal_id goal;
	bool ours = false;
	int32_t cost = 0;
	float ticking = 0.0f;
	bool affordable = false; // the present score covers it
};
struct war_view {
	dcon::war_id war;
	bool we_attack = false;
	// all from our point of view
	float score = 0.0f;
	float from_battles = 0.0f;
	float from_occupation = 0.0f;
	float from_goals = 0.0f;
	float from_blockade = 0.0f;
	war_side_view sides[2]; // us, them
	std::vector<battle_outlook> battles;
	std::vector<war_finished_battle> finished;
	std::vector<war_goal_view> goals;
	dcon::nation_id peace_target;
	int32_t position = 0; // among our wars
	int32_t of = 0;
};
war_view shown_war;
dcon::war_id war_counted_for; // whose reserves were counted, and when
sys::date war_counted_on;
size_t war_next_place[2] = { 0, 0 };

std::vector<dcon::war_id> war_list(sys::state& state) {
	std::vector<dcon::war_id> result;
	if(!state.local_player_nation)
		return result;
	for(auto par : state.world.nation_get_war_participant(state.local_player_nation))
		result.push_back(par.get_war());
	std::sort(result.begin(), result.end(), [&](dcon::war_id a, dcon::war_id b) {
		auto da = state.world.war_get_start_date(a), db = state.world.war_get_start_date(b);
		return da != db ? da < db : a.index() < b.index();
	});
	return result;
}
bool war_is_ours(sys::state& state, dcon::war_id w) {
	return w && state.world.war_is_valid(w) && military::get_role(state, w, state.local_player_nation) != military::war_role::none;
}
float war_our_score(sys::state& state, dcon::war_id w) {
	auto score = military::primary_warscore(state, w);
	return military::is_attacker(state, w, state.local_player_nation) ? score : -score;
}
dcon::nation_id war_leader(sys::state& state, dcon::war_id w, bool attackers) {
	return attackers ? state.world.war_get_primary_attacker(w) : state.world.war_get_primary_defender(w);
}

// as in the military window, less those that are raised already
int32_t war_reserves_of(sys::state& state, dcon::nation_id n) {
	auto base = std::max(int32_t(state.world.nation_get_recruitable_regiments(n)), int32_t(state.defines.min_mobilize_limit));
	auto most = std::min(int32_t(float(base) * state.world.nation_get_modifier_values(n, sys::national_mod_offsets::mobilization_impact)), military::mobilized_regiments_pop_limit(state, n));
	if(state.world.nation_get_is_mobilized(n)) {
		for(auto p : state.world.nation_get_province_ownership(n))
			most -= military::mobilized_regiments_created_from_province(state, p.get_province());
	}
	return std::max(0, most);
}

// who can be offered peace in this war: the enemy leader, or somebody else if that would be about another war
dcon::nation_id war_find_peace_target(sys::state& state) {
	for(auto n : shown_war.sides[1].nations) {
		if(military::find_war_between(state, n, state.local_player_nation) == shown_war.war
				&& command::can_start_peace_offer(state, state.local_player_nation, n, shown_war.war, false))
			return n;
	}
	return dcon::nation_id{};
}

void war_look_closely(sys::state& state, dcon::war_id w) {
	auto& v = shown_war;
	if(v.war != w)
		war_next_place[0] = war_next_place[1] = 0;
	v.war = w;
	v.we_attack = military::is_attacker(state, w, state.local_player_nation);
	auto sign = v.we_attack ? 1.0f : -1.0f;
	v.score = sign * military::primary_warscore(state, w);
	v.from_battles = sign * military::primary_warscore_from_battles(state, w);
	v.from_occupation = sign * military::primary_warscore_from_occupation(state, w);
	v.from_goals = sign * military::primary_warscore_from_war_goals(state, w);
	v.from_blockade = sign * military::primary_warscore_from_blockades(state, w);

	bool count_reserves = war_counted_for != w || state.current_date < war_counted_on || state.current_date >= war_counted_on + war_reserves_age;
	std::vector<int8_t> side_of(state.world.nation_size(), int8_t(-1));
	for(auto& s : v.sides) {
		s.nations.clear();
		s.occupied.clear();
		s.regiments = s.ships = 0;
		if(count_reserves)
			s.reserves = 0;
	}
	for(auto par : state.world.war_get_war_participant(w)) {
		auto n = par.get_nation().id;
		auto side = par.get_is_attacker() == v.we_attack ? 0 : 1;
		side_of[n.index()] = int8_t(side);
		auto& s = v.sides[side];
		s.nations.push_back(n);
		s.regiments += military::total_regiments(state, n);
		s.ships += military::total_ships(state, n);
		if(count_reserves)
			s.reserves += war_reserves_of(state, n);
	}
	if(count_reserves) {
		war_counted_for = w;
		war_counted_on = state.current_date;
	}
	for(auto i = 0; i < 2; ++i) {
		auto leader = war_leader(state, w, (i == 0) == v.we_attack);
		auto& s = v.sides[i];
		s.exhaustion = state.world.nation_get_war_exhaustion(leader);
		std::sort(s.nations.begin(), s.nations.end(), [&](dcon::nation_id a, dcon::nation_id b) {
			if((a == leader) != (b == leader))
				return a == leader;
			auto sa = state.world.nation_get_military_score(a), sb = state.world.nation_get_military_score(b);
			return sa != sb ? sa > sb : a.index() < b.index();
		});
	}
	province::for_each_land_province(state, [&](dcon::province_id p) {
		auto owner = state.world.province_get_nation_from_province_ownership(p);
		auto holder = state.world.province_get_nation_from_province_control(p);
		if(owner == holder || !owner || !holder)
			return;
		if(auto side = side_of[holder.index()]; side >= 0 && side_of[owner.index()] == 1 - side)
			v.sides[side].occupied.push_back(p);
	});

	v.battles.clear();
	for(auto b : state.world.in_land_battle) {
		if(b.get_war_from_land_battle_in_war() == w)
			v.battles.push_back(assess_battle(state, b.id));
	}
	for(auto b : state.world.in_naval_battle) {
		if(b.get_war_from_naval_battle_in_war() == w)
			v.battles.push_back(assess_battle(state, b.id));
	}
	std::sort(v.battles.begin(), v.battles.end(), [](battle_outlook const& a, battle_outlook const& b) { return a.size != b.size ? a.size > b.size : a.place.index() < b.place.index(); });
	v.finished.clear();
	for(size_t i = war_finished.size(); i-- > 0;) {
		if(war_finished[i].war == w && war_finished[i].war_start == state.world.war_get_start_date(w))
			v.finished.push_back(war_finished[i]);
	}

	v.goals.clear();
	for(auto par : state.world.war_get_wargoals_attached(w)) {
		auto g = par.get_wargoal();
		war_goal_view goal;
		goal.goal = g;
		goal.ours = military::is_attacker(state, w, g.get_added_by()) == v.we_attack;
		goal.cost = military::peace_cost(state, w, g.get_type(), g.get_added_by(), g.get_target_nation(), g.get_secondary_nation(), g.get_associated_state(), g.get_associated_tag());
		goal.ticking = g.get_ticking_war_score();
		goal.affordable = float(goal.cost) <= (goal.ours ? v.score : -v.score);
		v.goals.push_back(goal);
	}
	std::stable_sort(v.goals.begin(), v.goals.end(), [](war_goal_view const& a, war_goal_view const& b) { return a.ours && !b.ours; });
	v.peace_target = war_find_peace_target(state);

	auto wars = war_list(state);
	v.of = int32_t(wars.size());
	v.position = int32_t(std::find(wars.begin(), wars.end(), w) - wars.begin());
}

// --- pieces of the window

// Shows a place. The window would cover it, so it moves to the left, and the place goes to the middle of what is free.
void war_show_place(sys::state& state, dcon::province_id p) {
	if(!p)
		return;
	if(state.map_state.get_zoom() < map::zoom_very_close)
		state.map_state.zoom = map::zoom_very_close;
	state.map_state.center_map_on_province(state, p);
	auto window = state.ui_state.war_overview;
	if(!window || !window->is_visible())
		return;
	window->base_data.position.x = 8;
	auto taken = 8 + int32_t(window->base_data.size.x);
	auto room = int32_t(state.ui_state.root->base_data.size.x) - taken;
	if(room < 200) { // a small screen
		window->set_visible(state, false);
		return;
	}
	if(room > 2 * war_outliner_width)
		room -= war_outliner_width;
	auto shift = float(taken + room / 2) - float(state.ui_state.root->base_data.size.x) * 0.5f;
	auto at = state.map_state.normalize_map_coord(state.world.province_get_mid_point(p));
	auto across = shift / (state.map_state.get_zoom() * float(state.ui_state.root->base_data.size.y)); // in parts of the height of the map
	if(state.user_settings.map_is_globe == sys::projection_mode::rectangle)
		across /= float(state.map_state.map_data.size_x) / float(state.map_state.map_data.size_y);
	else // near the poles a step on the globe crosses more degrees
		across /= 2.0f * std::max(0.3f, std::cos((0.5f - at.data.y) * 3.14159f));
	at.data.x -= across;
	state.map_state.set_pos(at);
}

text::text_color war_sign_color(float v) {
	return v >= 0.5f ? text::text_color::green : (v <= -0.5f ? text::text_color::red : text::text_color::white);
}
std::string war_signed(float v, size_t digits) {
	return (v > 0.0f ? "+" : "") + text::format_float(v, digits);
}
std::string war_with_number(sys::state& state, std::string_view key, int64_t x, int64_t y = 0) {
	text::substitution_map sub{};
	text::add_to_substitution_map(sub, text::variable_type::x, x);
	text::add_to_substitution_map(sub, text::variable_type::y, y);
	return text::resolve_string_substitution(state, key, sub);
}

// a text that may explain itself
class war_text_base : public color_text_element {
public:
	war_text_base() { color = text::text_color::white; }
	virtual std::string_view explanation() noexcept { return std::string_view{}; }
	tooltip_behavior has_tooltip(sys::state& state) noexcept override {
		return explanation().empty() ? tooltip_behavior::no_tooltip : tooltip_behavior::variable_tooltip;
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		text::add_line(state, contents, explanation());
	}
};

enum class war_field { title, page, score, battles, occupation, goals, blockade, since, fought, battles_heading, finished_heading, goals_heading, peace_hint };
class war_text : public war_text_base {
	war_field field;

public:
	war_text(war_field f) : field(f) { }
	std::string_view explanation() noexcept override {
		switch(field) {
		case war_field::score: return "alice_war_score_tt";
		case war_field::battles: return "alice_war_score_battles_tt";
		case war_field::occupation: return "alice_war_score_occupation_tt";
		case war_field::goals: return "alice_war_score_goals_tt";
		case war_field::blockade: return "alice_war_score_blockade_tt";
		case war_field::finished_heading: return "alice_war_finished_tt";
		case war_field::goals_heading: return "alice_war_goals_tt";
		default: return std::string_view{};
		}
	}
	void on_update(sys::state& state) noexcept override {
		auto& v = shown_war;
		if(!war_is_ours(state, v.war))
			return;
		auto part = [&](float value) {
			color = war_sign_color(value);
			set_text(state, war_signed(value, 1));
		};
		switch(field) {
		case war_field::title:
			color = text::text_color::gold;
			set_text(state, military::get_war_name(state, v.war));
			break;
		case war_field::page:
			set_text(state, v.of > 1 ? std::to_string(v.position + 1) + "/" + std::to_string(v.of) : std::string());
			break;
		case war_field::score:
			color = war_sign_color(v.score);
			set_text(state, war_signed(v.score, 0));
			break;
		case war_field::battles: part(v.from_battles); break;
		case war_field::occupation: part(v.from_occupation); break;
		case war_field::goals: part(v.from_goals); break;
		case war_field::blockade: part(v.from_blockade); break;
		case war_field::since:
		{
			text::substitution_map sub{};
			auto start = state.world.war_get_start_date(v.war);
			text::add_to_substitution_map(sub, text::variable_type::date, start);
			text::add_to_substitution_map(sub, text::variable_type::x, int64_t(state.current_date.value - start.value));
			set_text(state, text::resolve_string_substitution(state, "alice_war_since", sub));
			break;
		}
		case war_field::fought:
			set_text(state, war_with_number(state, "alice_war_fought", int64_t(state.world.war_get_number_of_battles(v.war))));
			break;
		case war_field::battles_heading:
			color = text::text_color::gold;
			set_text(state, war_with_number(state, "alice_war_battles_now", int64_t(v.battles.size())));
			break;
		case war_field::finished_heading:
			color = text::text_color::gold;
			set_text(state, text::produce_simple_string(state, v.finished.empty() ? "alice_war_finished_none" : "alice_war_finished"));
			break;
		case war_field::goals_heading:
			color = text::text_color::gold;
			set_text(state, war_with_number(state, "alice_war_goals", int64_t(v.goals.size())));
			break;
		case war_field::peace_hint:
		{
			auto leader = v.sides[1].nations.empty() ? dcon::nation_id{} : v.sides[1].nations[0];
			auto ours_leads = !v.sides[0].nations.empty() && v.sides[0].nations[0] == state.local_player_nation;
			if(!v.peace_target)
				set_text(state, text::produce_simple_string(state, "alice_war_peace_no"));
			else if(v.peace_target == leader && ours_leads)
				set_text(state, text::produce_simple_string(state, "alice_war_peace_whole"));
			else {
				text::substitution_map sub{};
				text::add_to_substitution_map(sub, text::variable_type::x, v.peace_target);
				set_text(state, text::resolve_string_substitution(state, "alice_war_peace_separate", sub));
			}
			break;
		}
		}
	}
};

enum class war_side_field { heading, leader, more, regiments, ships, losses, reserves, exhaustion, occupied };
class war_side_text : public war_text_base {
	int32_t side;
	war_side_field field;

public:
	war_side_text(int32_t s, war_side_field f) : side(s), field(f) { }
	std::string_view explanation() noexcept override {
		switch(field) {
		case war_side_field::losses: return "alice_war_losses_tt";
		case war_side_field::reserves: return "alice_war_reserves_tt";
		case war_side_field::exhaustion: return "alice_war_exhaustion_tt";
		case war_side_field::more: return "alice_war_more_tt";
		default: return std::string_view{};
		}
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		war_text_base::update_tooltip(state, x, y, contents);
		if(field == war_side_field::more) {
			for(auto n : shown_war.sides[side].nations)
				text::nation_name_and_flag(state, n, contents, 15);
		}
	}
	void on_update(sys::state& state) noexcept override {
		auto const& s = shown_war.sides[side];
		if(!war_is_ours(state, shown_war.war) || s.nations.empty())
			return;
		switch(field) {
		case war_side_field::heading:
			color = side == 0 ? text::text_color::green : text::text_color::red;
			set_text(state, text::produce_simple_string(state, side == 0 ? (shown_war.we_attack ? "alice_war_us_attacking" : "alice_war_us_defending")
				: (shown_war.we_attack ? "alice_war_them_defending" : "alice_war_them_attacking")));
			break;
		case war_side_field::leader:
			set_text(state, text::get_name_as_string(state, s.nations[0]));
			break;
		case war_side_field::more:
			set_text(state, s.nations.size() > 9 ? "+" + std::to_string(s.nations.size() - 9) : std::string()); // the leader and eight others have flags
			break;
		case war_side_field::regiments: set_text(state, text::prettify(s.regiments)); break;
		case war_side_field::ships: set_text(state, text::prettify(s.ships)); break;
		case war_side_field::losses:
		{
			auto it = std::find_if(war_loss_totals.begin(), war_loss_totals.end(), [&](war_losses const& l) { return l.war == shown_war.war; });
			auto soldiers = it != war_loss_totals.end() ? it->soldiers[side] : 0.0f;
			auto ships = it != war_loss_totals.end() ? it->ships[side] : 0.0f;
			auto result = text::prettify(int64_t(soldiers));
			if(ships >= 1.0f)
				result += " +" + war_with_number(state, "alice_war_losses_ships", int64_t(ships));
			set_text(state, result);
			break;
		}
		case war_side_field::reserves: set_text(state, text::prettify(s.reserves)); break;
		case war_side_field::exhaustion:
			color = s.exhaustion >= 50.0f ? text::text_color::red : (s.exhaustion >= 20.0f ? text::text_color::yellow : text::text_color::white);
			set_text(state, text::format_float(s.exhaustion, 1));
			break;
		case war_side_field::occupied:
			set_text(state, war_with_number(state, side == 0 ? "alice_war_we_hold" : "alice_war_they_hold", int64_t(s.occupied.size())));
			break;
		}
	}
};

class war_nation_flag : public flag_button {
	int32_t side;
	size_t place;

public:
	war_nation_flag(int32_t s, size_t p) : side(s), place(p) { }
	dcon::nation_id nation() const {
		auto const& list = shown_war.sides[side].nations;
		return place < list.size() ? list[place] : dcon::nation_id{};
	}
	dcon::national_identity_id get_current_nation(sys::state& state) noexcept override {
		auto n = nation();
		return n ? state.world.nation_get_identity_from_identity_holder(n) : dcon::national_identity_id{};
	}
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		if(nation())
			flag_button::render(state, x, y);
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override {
		return nation() ? flag_button::test_mouse(state, x, y, type) : message_result::unseen;
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		auto n = nation();
		if(!n)
			return;
		flag_button::update_tooltip(state, x, y, contents);
		text::add_line(state, contents, "alice_war_nation_tt", text::variable_type::x, int64_t(military::total_regiments(state, n)), text::variable_type::y, int64_t(military::total_ships(state, n)));
	}
};

class war_score_bar : public image_element_base {
public:
	tooltip_behavior has_tooltip(sys::state& state) noexcept override { return tooltip_behavior::variable_tooltip; }
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		if(!war_is_ours(state, shown_war.war))
			return;
		auto ours = military::attacker_peace_cost(state, shown_war.war);
		auto theirs = military::defender_peace_cost(state, shown_war.war);
		if(!shown_war.we_attack)
			std::swap(ours, theirs);
		text::add_line(state, contents, "alice_war_bar_tt", text::variable_type::x, int64_t(ours), text::variable_type::y, int64_t(theirs));
	}
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		auto width = float(base_data.size.x - 4);
		auto height = float(base_data.size.y - 4);
		auto left = float(x + 2);
		auto top = float(y + 2);
		auto middle = left + width * 0.5f;
		ogl::render_alpha_colored_rect(state, left, top, width, height, 0.05f, 0.06f, 0.05f, 1.0f);
		auto part = std::clamp(std::abs(shown_war.score) / 100.0f, 0.0f, 1.0f) * width * 0.5f;
		if(part >= 0.5f) {
			if(shown_war.score > 0.0f)
				ogl::render_alpha_colored_rect(state, middle, top, part, height, 0.40f, 0.68f, 0.32f, 1.0f);
			else
				ogl::render_alpha_colored_rect(state, middle - part, top, part, height, 0.78f, 0.27f, 0.18f, 1.0f);
		}
		// where all goals of a side could be demanded
		int32_t cost[2] = { 0, 0 };
		for(auto const& g : shown_war.goals)
			cost[g.ours ? 0 : 1] += g.cost;
		for(auto i = 0; i < 2; ++i) {
			if(cost[i] > 0) {
				auto at = std::min(1.0f, float(cost[i]) / 100.0f) * (width * 0.5f - 2.0f);
				ogl::render_alpha_colored_rect(state, std::round(i == 0 ? middle + at : middle - at), top, 2.0f, height, 0.93f, 0.77f, 0.36f, 1.0f);
			}
		}
		ogl::render_alpha_colored_rect(state, std::round(middle), top, 1.0f, height, 0.9f, 0.9f, 0.85f, 1.0f);
		image_element_base::render(state, x, y);
	}
};

// --- buttons

class war_button_base : public button_element_base {
public:
	virtual std::string_view explanation(sys::state& state) noexcept = 0;
	tooltip_behavior has_tooltip(sys::state& state) noexcept override { return tooltip_behavior::variable_tooltip; }
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override { text::add_line(state, contents, explanation(state)); }
};

class war_page_button : public war_button_base {
	int32_t step;

public:
	war_page_button(int32_t s) : step(s) { }
	std::string_view explanation(sys::state& state) noexcept override { return "alice_war_page_tt"; }
	void on_update(sys::state& state) noexcept override { frame = step > 0 ? 1 : 0; }
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		if(shown_war.of > 1)
			war_button_base::render(state, x, y);
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override {
		return shown_war.of > 1 ? war_button_base::test_mouse(state, x, y, type) : message_result::unseen;
	}
	void button_action(sys::state& state) noexcept override {
		auto wars = war_list(state);
		if(wars.empty())
			return;
		auto count = int32_t(wars.size());
		shown_war.war = wars[size_t((shown_war.position + step + count) % count)];
		war_next_place[0] = war_next_place[1] = 0;
		parent->impl_on_update(state);
	}
};
class war_close_button : public war_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_war_close_tt"; }
	void button_action(sys::state& state) noexcept override { parent->set_visible(state, false); }
};
class war_occupied_button : public war_button_base {
	int32_t side;

public:
	war_occupied_button(int32_t s) : side(s) { }
	std::string_view explanation(sys::state& state) noexcept override { return "alice_war_go_tt"; }
	void on_update(sys::state& state) noexcept override { disabled = shown_war.sides[side].occupied.empty(); }
	void button_action(sys::state& state) noexcept override {
		auto const& list = shown_war.sides[side].occupied;
		if(list.empty())
			return;
		auto& next = war_next_place[side];
		auto place = list[next % list.size()];
		next = (next + 1) % list.size();
		war_show_place(state, place);
	}
};
class war_peace_button : public war_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return shown_war.peace_target ? "alice_war_peace_tt" : "alice_war_peace_no_tt"; }
	void on_update(sys::state& state) noexcept override { disabled = !shown_war.peace_target; }
	void button_action(sys::state& state) noexcept override {
		if(!war_is_ours(state, shown_war.war))
			return;
		if(auto target = war_find_peace_target(state); target) {
			parent->set_visible(state, false);
			open_peace_offer(state, target);
		}
	}
};
class war_diplomacy_button : public war_button_base {
public:
	std::string_view explanation(sys::state& state) noexcept override { return "alice_war_diplomacy_tt"; }
	void button_action(sys::state& state) noexcept override {
		if(shown_war.sides[1].nations.empty())
			return;
		auto target = shown_war.sides[1].nations[0];
		parent->set_visible(state, false);
		open_war_diplomacy(state, target);
	}
};

// --- rows

enum class war_row_part { chance, place, forces, days, date, losses, goal, ticking, cost };

class war_battle_row : public window_element_base {
public:
	battle_outlook battle;
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override;
};
class war_battle_row_text : public war_text_base {
	war_row_part part;

public:
	war_battle_row_text(war_row_part p) : part(p) { }
	void on_update(sys::state& state) noexcept override {
		auto const& b = static_cast<war_battle_row*>(parent)->battle;
		if(!still_fought(state, b))
			return;
		if(part == war_row_part::chance) {
			set_text(state, std::to_string(b.percent()));
		} else if(part == war_row_part::place) {
			set_text(state, text::get_name_as_string(state, b.place));
		} else if(part == war_row_part::forces) {
			set_text(state, war_with_number(state, b.land ? "alice_war_row_regiments" : "alice_war_row_ships", int64_t(b.size)));
		} else {
			set_text(state, war_with_number(state, "alice_war_row_days", int64_t(std::max(1, state.current_date.value - battle_start(state, b).value + 1))));
		}
	}
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		if(part == war_row_part::chance) {
			auto tone = static_cast<war_battle_row*>(parent)->battle.tone();
			auto plate = [&](float r, float g, float b) { ogl::render_alpha_colored_rect(state, float(x), float(y + 1), float(base_data.size.x), 16.0f, r, g, b, 1.0f); };
			if(tone == battle_tone::winning)
				plate(0.26f, 0.48f, 0.20f);
			else if(tone == battle_tone::losing)
				plate(0.60f, 0.20f, 0.13f);
			else
				plate(0.58f, 0.43f, 0.14f);
		}
		war_text_base::render(state, x, y);
	}
};
class war_battle_row_button : public button_element_base {
public:
	void button_action(sys::state& state) noexcept override { war_show_place(state, static_cast<war_battle_row*>(parent)->battle.place); }
	tooltip_behavior has_tooltip(sys::state& state) noexcept override { return tooltip_behavior::variable_tooltip; }
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		describe_battle(state, static_cast<war_battle_row*>(parent)->battle, contents);
		text::add_line(state, contents, "alice_war_row_tt");
	}
};
std::unique_ptr<element_base> war_battle_row::make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept {
	if(name == "button")
		return make_element_by_type<war_battle_row_button>(state, id);
	if(name == "chance")
		return make_element_by_type<war_battle_row_text>(state, id, war_row_part::chance);
	if(name == "place")
		return make_element_by_type<war_battle_row_text>(state, id, war_row_part::place);
	if(name == "forces")
		return make_element_by_type<war_battle_row_text>(state, id, war_row_part::forces);
	if(name == "days")
		return make_element_by_type<war_battle_row_text>(state, id, war_row_part::days);
	return nullptr;
}

class war_finished_row : public window_element_base {
public:
	war_finished_battle battle;
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override;
};
class war_finished_row_text : public war_text_base {
	war_row_part part;

public:
	war_finished_row_text(war_row_part p) : part(p) { }
	void on_update(sys::state& state) noexcept override {
		auto const& b = static_cast<war_finished_row*>(parent)->battle;
		if(!b.place)
			return;
		if(part == war_row_part::place)
			set_text(state, text::get_name_as_string(state, b.place));
		else if(part == war_row_part::date)
			set_text(state, text::date_to_string(state, b.date));
		else
			set_text(state, text::prettify(int64_t(b.our_losses)) + " : " + text::prettify(int64_t(b.their_losses)));
	}
};
class war_finished_row_button : public button_element_base {
public:
	void button_action(sys::state& state) noexcept override { war_show_place(state, static_cast<war_finished_row*>(parent)->battle.place); }
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		button_element_base::render(state, x, y);
		if(static_cast<war_finished_row*>(parent)->battle.won)
			ogl::render_alpha_colored_rect(state, float(x + 4), float(y + 3), 5.0f, 16.0f, 0.44f, 0.74f, 0.36f, 1.0f);
		else
			ogl::render_alpha_colored_rect(state, float(x + 4), float(y + 3), 5.0f, 16.0f, 0.81f, 0.28f, 0.19f, 1.0f);
	}
	tooltip_behavior has_tooltip(sys::state& state) noexcept override { return tooltip_behavior::variable_tooltip; }
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		auto const& b = static_cast<war_finished_row*>(parent)->battle;
		if(!b.place)
			return;
		text::add_line(state, contents, b.at_sea ? "alice_battle_of_sea" : "alice_battle_of", text::variable_type::x, state.world.province_get_name(b.place));
		text::add_line(state, contents, b.won ? "alice_war_finished_won" : "alice_war_finished_lost", text::variable_type::x, text::fp_one_place{ b.score });
		text::add_line(state, contents, b.at_sea ? "alice_war_finished_ships" : "alice_war_finished_soldiers", text::variable_type::x, text::pretty_integer{ int64_t(b.our_losses) },
			text::variable_type::y, text::pretty_integer{ int64_t(b.their_losses) });
		text::add_line(state, contents, "alice_war_row_tt");
	}
};
std::unique_ptr<element_base> war_finished_row::make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept {
	if(name == "button")
		return make_element_by_type<war_finished_row_button>(state, id);
	if(name == "place")
		return make_element_by_type<war_finished_row_text>(state, id, war_row_part::place);
	if(name == "date")
		return make_element_by_type<war_finished_row_text>(state, id, war_row_part::date);
	if(name == "losses")
		return make_element_by_type<war_finished_row_text>(state, id, war_row_part::losses);
	return nullptr;
}

class war_goal_row : public window_element_base {
public:
	war_goal_view content;
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override;
};
bool war_goal_exists(sys::state& state, war_goal_view const& g) {
	return g.goal && state.world.wargoal_is_valid(g.goal) && state.world.wargoal_get_war_from_wargoals_attached(g.goal) == shown_war.war;
}
class war_goal_row_text : public war_text_base {
	war_row_part part;

public:
	war_goal_row_text(war_row_part p) : part(p) { }
	void on_update(sys::state& state) noexcept override {
		auto const& g = static_cast<war_goal_row*>(parent)->content;
		if(!war_goal_exists(state, g))
			return;
		if(part == war_row_part::cost) {
			set_text(state, std::to_string(g.cost));
		} else if(part == war_row_part::ticking) {
			color = war_sign_color(g.ours ? g.ticking * 5.0f : -g.ticking * 5.0f); // a tenth of a point counts here
			set_text(state, std::abs(g.ticking) >= 0.05f ? war_signed(g.ticking, 1) : std::string());
		} else {
			color = g.ours ? text::text_color::green : text::text_color::red;
			auto wg = dcon::fatten(state.world, g.goal);
			text::substitution_map sub{};
			text::add_to_substitution_map(sub, text::variable_type::recipient, wg.get_target_nation());
			text::add_to_substitution_map(sub, text::variable_type::from, wg.get_added_by());
			if(wg.get_secondary_nation())
				text::add_to_substitution_map(sub, text::variable_type::third, wg.get_secondary_nation());
			else if(wg.get_associated_tag())
				text::add_to_substitution_map(sub, text::variable_type::third, wg.get_associated_tag());
			text::add_to_substitution_map(sub, text::variable_type::state, wg.get_associated_state());
			text::add_to_substitution_map(sub, text::variable_type::region, wg.get_associated_state());
			set_text(state, text::resolve_string_substitution(state, wg.get_type().get_shortest_desc(), sub));
		}
	}
};
class war_goal_row_flag : public flag_button {
public:
	dcon::national_identity_id get_current_nation(sys::state& state) noexcept override {
		auto const& g = static_cast<war_goal_row*>(parent)->content;
		return war_goal_exists(state, g) ? state.world.nation_get_identity_from_identity_holder(state.world.wargoal_get_added_by(g.goal)) : dcon::national_identity_id{};
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};
class war_goal_row_mark : public image_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		auto const& g = static_cast<war_goal_row*>(parent)->content;
		frame = !g.affordable ? 1 : (g.ours ? 0 : 2);
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};
class war_goal_row_button : public button_element_base {
public:
	void on_create(sys::state& state) noexcept override {
		button_element_base::on_create(state);
		interactable = false;
	}
	tooltip_behavior has_tooltip(sys::state& state) noexcept override { return tooltip_behavior::variable_tooltip; }
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		auto const& g = static_cast<war_goal_row*>(parent)->content;
		if(!war_goal_exists(state, g))
			return;
		auto wg = dcon::fatten(state.world, g.goal);
		text::add_line(state, contents, wg.get_type().get_name());
		text::add_line(state, contents, "war_goal_1", text::variable_type::x, wg.get_added_by().id);
		text::add_line(state, contents, "war_goal_2", text::variable_type::x, wg.get_target_nation().id);
		if(wg.get_associated_state())
			text::add_line(state, contents, "war_goal_3", text::variable_type::x, wg.get_associated_state().id);
		if(wg.get_associated_tag())
			text::add_line(state, contents, "war_goal_10", text::variable_type::x, wg.get_associated_tag().id);
		else if(wg.get_secondary_nation())
			text::add_line(state, contents, "war_goal_4", text::variable_type::x, wg.get_secondary_nation().id);
		if(g.ticking != 0.0f)
			text::add_line(state, contents, "war_goal_5", text::variable_type::x, text::fp_one_place{ g.ticking });
		text::add_line(state, contents, g.ours ? (g.affordable ? "alice_war_goal_yes" : "alice_war_goal_no") : (g.affordable ? "alice_war_goal_they_yes" : "alice_war_goal_they_no"),
			text::variable_type::x, int64_t(g.cost));
	}
};
std::unique_ptr<element_base> war_goal_row::make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept {
	if(name == "button")
		return make_element_by_type<war_goal_row_button>(state, id);
	if(name == "flag")
		return make_element_by_type<war_goal_row_flag>(state, id);
	if(name == "goal")
		return make_element_by_type<war_goal_row_text>(state, id, war_row_part::goal);
	if(name == "ticking")
		return make_element_by_type<war_goal_row_text>(state, id, war_row_part::ticking);
	if(name == "cost")
		return make_element_by_type<war_goal_row_text>(state, id, war_row_part::cost);
	if(name == "mark")
		return make_element_by_type<war_goal_row_mark>(state, id);
	return nullptr;
}

// --- the chips under the top bar

class war_chip : public window_element_base {
public:
	dcon::war_id war;
	dcon::nation_id enemy;
	float score = 0.0f;
	int32_t further = 0; // stands for this many wars that have no room
	size_t next_battle = 0;
	std::unique_ptr<element_base> make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept override;
};
class war_chip_button : public button_element_base {
public:
	void button_action(sys::state& state) noexcept override {
		auto w = static_cast<war_chip*>(parent)->war;
		if(state.ui_state.war_overview && state.ui_state.war_overview->is_visible() && shown_war.war == w)
			war_overview::close(state);
		else
			war_overview::open(state, w);
	}
	void button_right_action(sys::state& state) noexcept override { // from one battle to the next
		auto chip = static_cast<war_chip*>(parent);
		std::vector<dcon::province_id> places;
		for(auto b : state.world.in_land_battle) {
			if(b.get_war_from_land_battle_in_war() == chip->war)
				places.push_back(b.get_location_from_land_battle_location());
		}
		for(auto b : state.world.in_naval_battle) {
			if(b.get_war_from_naval_battle_in_war() == chip->war)
				places.push_back(b.get_location_from_naval_battle_location());
		}
		if(!places.empty())
			war_show_place(state, places[chip->next_battle++ % places.size()]);
	}
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		button_element_base::render(state, x, y);
		auto score = static_cast<war_chip*>(parent)->score;
		if(static_cast<war_chip*>(parent)->further > 0)
			return;
		// the lower edge fills with the score
		auto part = std::max(4.0f, std::clamp(std::abs(score) / 100.0f, 0.0f, 1.0f) * float(base_data.size.x - 4));
		auto edge = [&](float r, float g, float b) { ogl::render_alpha_colored_rect(state, float(x + 2), float(y + base_data.size.y - 5), part, 3.0f, r, g, b, 1.0f); };
		if(score >= 0.5f)
			edge(0.44f, 0.74f, 0.36f);
		else if(score <= -0.5f)
			edge(0.81f, 0.28f, 0.19f);
		else
			edge(0.92f, 0.77f, 0.36f);
	}
	tooltip_behavior has_tooltip(sys::state& state) noexcept override { return tooltip_behavior::variable_tooltip; }
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		auto chip = static_cast<war_chip*>(parent);
		if(!war_is_ours(state, chip->war))
			return;
		if(chip->further > 0) {
			text::add_line(state, contents, "alice_war_chip_further", text::variable_type::x, int64_t(chip->further));
			return;
		}
		{
			auto box = text::open_layout_box(contents);
			text::add_to_layout_box(state, contents, box, military::get_war_name(state, chip->war), text::text_color::gold);
			text::close_layout_box(contents, box);
		}
		auto s = chip->score;
		text::add_line(state, contents, s >= 25.0f ? "alice_war_state_winning" : (s >= 5.0f ? "alice_war_state_ahead" : (s > -5.0f ? "alice_war_state_even"
			: (s > -25.0f ? "alice_war_state_behind" : "alice_war_state_losing"))), text::variable_type::x, std::string_view(war_signed(s, 0)));
		int64_t friends = 0, enemies = 0, battles = 0;
		auto we_attack = military::is_attacker(state, chip->war, state.local_player_nation);
		for(auto par : state.world.war_get_war_participant(chip->war))
			++(par.get_is_attacker() == we_attack ? friends : enemies);
		for(auto b : state.world.in_land_battle)
			battles += b.get_war_from_land_battle_in_war() == chip->war ? 1 : 0;
		for(auto b : state.world.in_naval_battle)
			battles += b.get_war_from_naval_battle_in_war() == chip->war ? 1 : 0;
		text::add_line(state, contents, "alice_war_chip_sides", text::variable_type::x, friends, text::variable_type::y, enemies);
		text::add_line(state, contents, "alice_war_battles_now", text::variable_type::x, battles);
		text::add_line(state, contents, "alice_war_chip_tt");
	}
};
class war_chip_flag : public flag_button {
public:
	dcon::national_identity_id get_current_nation(sys::state& state) noexcept override {
		auto chip = static_cast<war_chip*>(parent);
		return chip->enemy ? state.world.nation_get_identity_from_identity_holder(chip->enemy) : dcon::national_identity_id{};
	}
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		if(static_cast<war_chip*>(parent)->further == 0)
			flag_button::render(state, x, y);
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};
class war_chip_text : public war_text_base {
public:
	void on_update(sys::state& state) noexcept override {
		auto chip = static_cast<war_chip*>(parent);
		if(chip->further > 0) {
			color = text::text_color::white;
			set_text(state, "+" + std::to_string(chip->further));
		} else {
			color = war_sign_color(chip->score);
			set_text(state, war_signed(chip->score, 0));
		}
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};
std::unique_ptr<element_base> war_chip::make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept {
	if(name == "button")
		return make_element_by_type<war_chip_button>(state, id);
	if(name == "flag")
		return make_element_by_type<war_chip_flag>(state, id);
	if(name == "score")
		return make_element_by_type<war_chip_text>(state, id);
	return nullptr;
}

} // namespace

void war_chips_window::on_create(sys::state& state) noexcept {
	window_element_base::on_create(state);
	for(int32_t i = 0; i < chip_count; ++i) {
		auto chip = make_element_by_type<war_chip>(state, "alice_war_chip");
		chip->base_data.position.x = int16_t(i * war_chip_step);
		chip->set_visible(state, false);
		chips.push_back(chip.get());
		add_child_to_front(std::move(chip));
	}
}

void war_chips_window::on_update(sys::state& state) noexcept {
	war_forget_future(state);
	base_data.position.x = int16_t(war_chips_left);
	base_data.position.y = int16_t(war_chips_top);
	auto wars = war_list(state);
	auto room = std::clamp((int32_t(state.ui_state.root->base_data.size.x) - war_chips_left - war_outliner_width) / war_chip_step, 1, chip_count);
	for(int32_t i = 0; i < chip_count; ++i) {
		auto chip = static_cast<war_chip*>(chips[i]);
		bool used = i < room && i < int32_t(wars.size());
		if(used) {
			chip->war = wars[i];
			chip->enemy = war_leader(state, wars[i], !military::is_attacker(state, wars[i], state.local_player_nation));
			chip->score = war_our_score(state, wars[i]);
			chip->further = i == room - 1 && int32_t(wars.size()) > room ? int32_t(wars.size()) - room + 1 : 0;
		}
		chip->set_visible(state, used);
	}
}

void war_overview_window::on_create(sys::state& state) noexcept {
	window_element_base::on_create(state);
	base_data.data.window.flags |= window_data::is_moveable_mask;
	auto add_rows = [&]<typename T>(std::vector<element_base*>& rows, std::string_view name, int32_t count, int32_t left, int32_t top) {
		for(int32_t i = 0; i < count; ++i) {
			auto row = make_element_by_type<T>(state, name);
			row->base_data.position.x = int16_t(left);
			row->base_data.position.y = int16_t(top + i * war_row_height);
			row->set_visible(state, false);
			rows.push_back(row.get());
			add_child_to_front(std::move(row));
		}
	};
	add_rows.template operator()<war_battle_row>(battles, "alice_war_battle_row", battle_rows, 12, war_battles_top);
	add_rows.template operator()<war_finished_row>(finished, "alice_war_finished_row", finished_rows, 12, war_finished_top);
	add_rows.template operator()<war_goal_row>(goals, "alice_war_goal_row", goal_rows, 438, war_goals_top);
}

std::unique_ptr<element_base> war_overview_window::make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept {
	if(name == "background")
		return make_element_by_type<draggable_target>(state, id);
	if(name == "previous")
		return make_element_by_type<war_page_button>(state, id, -1);
	if(name == "next")
		return make_element_by_type<war_page_button>(state, id, 1);
	if(name == "close")
		return make_element_by_type<war_close_button>(state, id);
	if(name == "peace")
		return make_element_by_type<war_peace_button>(state, id);
	if(name == "diplomacy")
		return make_element_by_type<war_diplomacy_button>(state, id);
	if(name == "score_bar")
		return make_element_by_type<war_score_bar>(state, id);

	static constexpr std::pair<std::string_view, war_field> fields[] = {
		{ "title", war_field::title }, { "page", war_field::page }, { "score", war_field::score }, { "score_battles", war_field::battles },
		{ "score_occupation", war_field::occupation }, { "score_goals", war_field::goals }, { "score_blockade", war_field::blockade }, { "since", war_field::since },
		{ "fought", war_field::fought }, { "battles_heading", war_field::battles_heading }, { "finished_heading", war_field::finished_heading },
		{ "goals_heading", war_field::goals_heading }, { "peace_hint", war_field::peace_hint } };
	for(auto const& f : fields) {
		if(name == f.first)
			return make_element_by_type<war_text>(state, id, f.second);
	}

	int32_t side = name.starts_with("us_") ? 0 : (name.starts_with("them_") ? 1 : -1);
	if(side == -1)
		return nullptr;
	auto part = name.substr(side == 0 ? 3 : 5);
	if(part == "flag")
		return make_element_by_type<war_nation_flag>(state, id, side, size_t(0));
	if(part == "go")
		return make_element_by_type<war_occupied_button>(state, id, side);
	if(part.starts_with("ally") && part.size() == 5)
		return make_element_by_type<war_nation_flag>(state, id, side, size_t(part[4] - '0' + 1));
	static constexpr std::pair<std::string_view, war_side_field> side_fields[] = {
		{ "heading", war_side_field::heading }, { "leader", war_side_field::leader }, { "more", war_side_field::more }, { "regiments", war_side_field::regiments },
		{ "ships", war_side_field::ships }, { "losses", war_side_field::losses }, { "reserves", war_side_field::reserves }, { "exhaustion", war_side_field::exhaustion },
		{ "occupied", war_side_field::occupied } };
	for(auto const& f : side_fields) {
		if(part == f.first)
			return make_element_by_type<war_side_text>(state, id, side, f.second);
	}
	return nullptr; // the plain labels
}

void war_overview_window::on_update(sys::state& state) noexcept {
	if(!is_visible())
		return;
	if(!war_is_ours(state, shown_war.war)) { // it is over
		auto wars = war_list(state);
		if(wars.empty()) {
			shown_war = war_view{};
			set_visible(state, false);
			return;
		}
		shown_war.war = wars[0];
	}
	war_look_closely(state, shown_war.war);

	auto fill = [&](std::vector<element_base*>& rows, int32_t& first, size_t count, auto&& put) {
		first = std::clamp(first, 0, std::max(0, int32_t(count) - int32_t(rows.size())));
		for(size_t i = 0; i < rows.size(); ++i) {
			bool used = size_t(first) + i < count;
			if(used)
				put(rows[i], size_t(first) + i);
			rows[i]->set_visible(state, used);
		}
	};
	fill(battles, first_battle, shown_war.battles.size(), [](element_base* row, size_t i) { static_cast<war_battle_row*>(row)->battle = shown_war.battles[i]; });
	fill(finished, first_finished, shown_war.finished.size(), [](element_base* row, size_t i) { static_cast<war_finished_row*>(row)->battle = shown_war.finished[i]; });
	fill(goals, first_goal, shown_war.goals.size(), [](element_base* row, size_t i) { static_cast<war_goal_row*>(row)->content = shown_war.goals[i]; });
}

message_result war_overview_window::on_scroll(sys::state& state, int32_t x, int32_t y, float amount, sys::key_modifiers mods) noexcept {
	if(y < war_battles_top - war_row_height)
		return message_result::consumed;
	auto& first = x >= 430 ? first_goal : (y < war_finished_top - war_row_height ? first_battle : first_finished);
	first += amount > 0.0f ? -1 : 1;
	impl_on_update(state);
	return message_result::consumed;
}

namespace war_overview {

void remember(sys::state& state, military::land_battle_report const& r) {
	auto we_attacked = r.player_on_winning_side == r.attacker_won;
	auto attacker_lost = (r.attacker_infantry_losses + r.attacker_cavalry_losses + r.attacker_support_losses) * state.defines.pop_size_per_regiment;
	auto defender_lost = (r.defender_infantry_losses + r.defender_cavalry_losses + r.defender_support_losses) * state.defines.pop_size_per_regiment;
	war_finished_battle b;
	b.place = r.location;
	b.won = r.player_on_winning_side;
	b.our_losses = we_attacked ? attacker_lost : defender_lost;
	b.their_losses = we_attacked ? defender_lost : attacker_lost;
	b.score = r.warscore_effect;
	war_remember(state, b, r.attacking_nation, r.defending_nation);
}
void remember(sys::state& state, military::naval_battle_report const& r) {
	auto we_attacked = r.player_on_winning_side == r.attacker_won;
	auto attacker_lost = float(r.attacker_big_losses + r.attacker_small_losses + r.attacker_transport_losses);
	auto defender_lost = float(r.defender_big_losses + r.defender_small_losses + r.defender_transport_losses);
	war_finished_battle b;
	b.place = r.location;
	b.at_sea = true;
	b.won = r.player_on_winning_side;
	b.our_losses = we_attacked ? attacker_lost : defender_lost;
	b.their_losses = we_attacked ? defender_lost : attacker_lost;
	b.score = r.warscore_effect;
	war_remember(state, b, r.attacking_nation, r.defending_nation);
}

void open(sys::state& state, dcon::war_id w) {
	auto window = state.ui_state.war_overview;
	if(!window || !war_is_ours(state, w))
		return;
	shown_war.war = w;
	war_next_place[0] = war_next_place[1] = 0;
	state.ui_state.root->move_child_to_front(window);
	if(window->is_visible()) {
		window->impl_on_update(state);
		return;
	}
	auto const& screen = state.ui_state.root->base_data.size;
	window->base_data.position.x = int16_t(std::max(0, (screen.x - window->base_data.size.x) / 2));
	window->base_data.position.y = int16_t(std::max(0, std::min((screen.y - window->base_data.size.y) / 2 + 20, screen.y - window->base_data.size.y)));
	window->set_visible(state, true);
}
bool close(sys::state& state) {
	auto window = state.ui_state.war_overview;
	if(!window || !window->is_visible())
		return false;
	window->set_visible(state, false);
	return true;
}

}

}
