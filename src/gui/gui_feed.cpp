#include "focus_tree.hpp"
#include "national_budget.hpp"
#include "gui_feed.hpp"

#include <array>
#include <charconv>
#include <chrono>

#include "commands.hpp"
#include "gui_templates.hpp"
#include "gui_console.hpp"
#include "gui_minimap.hpp"
#include "fronts.hpp"
#include "gui_focus_tree.hpp"
#include "game_scene.hpp"
#include "gui_combat.hpp"
#include "gui_message_window.hpp"
#include "gui_topbar.hpp"
#include "gui_province_window.hpp"
#include "opengl_wrapper.hpp"

namespace ui {

namespace feed {

// in the order of the pictures in feed_icons.png
enum class kind : int32_t { war, peace, diplomacy, politics, technology, construction, army, navy, victory, defeat, unrest, colony, crisis, event, world, count };
constexpr int32_t kind_count = int32_t(kind::count);
constexpr size_t kept_per_kind = 25;
constexpr int32_t days_kept = 365;
constexpr int32_t feed_icon_step = 37;

using news = std::variant<notification::message, event_data_wrapper, military::land_battle_report, military::naval_battle_report>;
struct item {
	news what;
	sys::date day;
};
static std::array<std::vector<item>, size_t(kind_count)> items;
static std::chrono::steady_clock::time_point latest_at{};
static kind latest_kind = kind::world;

static kind kind_of(sys::message_base_type t) {
	using m = sys::message_base_type;
	switch(t) {
	case m::war: case m::wargoal_added: case m::join_war: case m::war_becomes_great: case m::gw_unlocked: case m::cb_detected: case m::cb_fab_finished: case m::cb_fab_cancelled:
	case m::mobilization_start: case m::mobilization_end: case m::ally_called_accepted: case m::ally_called_declined:
		return kind::war;
	case m::peace_accepted: case m::peace_rejected: case m::war_subsidies_start: case m::war_subsidies_end: case m::reparations_start: case m::reparations_end:
		return kind::peace;
	case m::reform_gained: case m::reform_lost: case m::ruling_party_change: case m::upperhouse: case m::electionstart: case m::electiondone: case m::decision:
		return kind::politics;
	case m::invention: case m::tech:
		return kind::technology;
	case m::factory_complete: case m::rr_complete: case m::fort_complete: case m::naval_base_complete:
		return kind::construction;
	case m::army_built: case m::leader_dies: case m::siegeover: case m::land_combat_starts_on_nation: case m::land_combat_starts_by_nation: case m::movement_finishes:
		return kind::army;
	case m::navy_built: case m::naval_combat_starts_on_nation: case m::naval_combat_starts_by_nation:
		return kind::navy;
	case m::revolt: case m::breakcountry:
		return kind::unrest;
	case m::colony_finished:
		return kind::colony;
	case m::crisis_join_offer_accepted: case m::crisis_join_offer_declined: case m::crisis_resolution_accepted: case m::crisis_becomes_war: case m::crisis_resolution_declined:
	case m::crisis_starts: case m::crisis_attacker_backer: case m::crisis_defender_backer: case m::crisis_fizzle: case m::crisis_voluntary_join:
		return kind::crisis;
	case m::province_event: case m::national_event: case m::major_event: case m::bankruptcy: case m::lose_great_power: case m::become_great_power: case m::scripting_notification:
		return kind::world;
	default:
		return kind::diplomacy;
	}
}

static void add(sys::state& state, kind k, news&& n) {
	auto& list = items[size_t(k)];
	if(list.size() >= kept_per_kind)
		list.erase(list.begin());
	list.push_back(item{ std::move(n), state.current_date });
	latest_at = std::chrono::steady_clock::now();
	latest_kind = k;
	state.game_state_updated.store(true, std::memory_order::release);
}

bool take_message(sys::state& state, notification::message const& m, bool pauses) {
	if(!state.ui_state.feed || (pauses && m.type != sys::message_base_type::revolt))
		return false;
	add(state, kind_of(m.type), news{ m });
	return true;
}

template<typename O>
static int32_t count_options(O const& options) {
	int32_t n = 0;
	for(auto& o : options)
		n += event::is_valid_option(o) ? 1 : 0;
	return n;
}

// a text of some length is a scene of a story: it opens by itself, except in the middle of a war
static bool is_scene(sys::state& state, dcon::text_key text) {
	constexpr size_t scene_length = 600; // characters, about a hundred words
	return text && !state.world.nation_get_is_at_war(state.local_player_nation) && text::produce_simple_string(state, text).length() >= scene_length;
}

bool take_event(sys::state& state, event_data_wrapper const& e) {
	if(!state.ui_state.feed)
		return false;
	bool decided = false;
	if(auto n = std::get_if<event::pending_human_n_event>(&e); n)
		decided = !state.world.national_event_get_is_major(n->e) && !event::get_election_event_issue(state, n->e) && count_options(state.world.national_event_get_options(n->e)) == 1;
	else if(auto fn = std::get_if<event::pending_human_f_n_event>(&e); fn)
		decided = !state.world.free_national_event_get_is_major(fn->e) && count_options(state.world.free_national_event_get_options(fn->e)) == 1;
	else if(auto p = std::get_if<event::pending_human_p_event>(&e); p)
		decided = count_options(state.world.provincial_event_get_options(p->e)) == 1;
	else if(auto fp = std::get_if<event::pending_human_f_p_event>(&e); fp)
		decided = count_options(state.world.free_provincial_event_get_options(fp->e)) == 1;
	if(auto n = std::get_if<event::pending_human_n_event>(&e); n && decided)
		decided = !is_scene(state, state.world.national_event_get_description(n->e));
	else if(auto fn = std::get_if<event::pending_human_f_n_event>(&e); fn && decided)
		decided = !is_scene(state, state.world.free_national_event_get_description(fn->e));
	if(decided)
		add(state, kind::event, news{ e });
	return decided;
}

bool take_battle(sys::state& state, military::land_battle_report const& r) {
	if(!state.ui_state.feed)
		return false;
	add(state, r.player_on_winning_side ? kind::victory : kind::defeat, news{ r });
	return true;
}
bool take_battle(sys::state& state, military::naval_battle_report const& r) {
	if(!state.ui_state.feed)
		return false;
	add(state, r.player_on_winning_side ? kind::victory : kind::defeat, news{ r });
	return true;
}

static sys::date date_of(event_data_wrapper const& e) {
	return std::visit([](auto const& v) { return v.date; }, e);
}
static std::string title_of(sys::state& state, event_data_wrapper const& e) {
	text::substitution_map sub{};
	populate_event_submap(state, sub, e);
	dcon::text_key name;
	if(auto n = std::get_if<event::pending_human_n_event>(&e); n)
		name = state.world.national_event_get_name(n->e);
	else if(auto fn = std::get_if<event::pending_human_f_n_event>(&e); fn)
		name = state.world.free_national_event_get_name(fn->e);
	else if(auto p = std::get_if<event::pending_human_p_event>(&e); p)
		name = state.world.provincial_event_get_name(p->e);
	else if(auto fp = std::get_if<event::pending_human_f_p_event>(&e); fp)
		name = state.world.free_provincial_event_get_name(fp->e);
	return text::resolve_string_substitution(state, name, sub);
}
static std::string battle_title(sys::state& state, dcon::province_id where, bool won) {
	text::substitution_map sub{};
	text::add_to_substitution_map(sub, text::variable_type::x, where);
	return text::resolve_string_substitution(state, won ? "alice_feed_battle_won" : "alice_feed_battle_lost", sub);
}
static std::string title_of(sys::state& state, item const& i) {
	if(auto m = std::get_if<notification::message>(&i.what); m)
		return m->title ? text::produce_simple_string(state, m->title) : std::string();
	if(auto e = std::get_if<event_data_wrapper>(&i.what); e)
		return title_of(state, *e);
	if(auto l = std::get_if<military::land_battle_report>(&i.what); l)
		return battle_title(state, l->location, l->player_on_winning_side);
	auto& s = std::get<military::naval_battle_report>(i.what);
	return battle_title(state, s.location, s.player_on_winning_side);
}

// old news goes by itself, and all of it when another game is loaded
static void forget_old(sys::state& state) {
	static uint32_t seed = 0;
	static uint32_t load = 0;
	bool other_game = seed != state.game_seed || load != focus_tree::games_loaded.load();
	seed = state.game_seed;
	load = focus_tree::games_loaded.load();
	for(auto& list : items) {
		std::erase_if(list, [&](item const& i) {
			if(other_game || i.day > state.current_date || i.day + days_kept < state.current_date)
				return true;
			auto e = std::get_if<event_data_wrapper>(&i.what);
			return e && date_of(*e) + int32_t(state.defines.alice_event_taken_auto_days) <= state.current_date; // the game has answered it meanwhile
		});
	}
}

static void open(sys::state& state, kind k) {
	auto& list = items[size_t(k)];
	if(list.empty())
		return;
	if(std::holds_alternative<notification::message>(list.back().what)) { // all at once: that window has arrows to leaf through them
		auto window = static_cast<message_window*>(state.ui_state.msg_window);
		if(!window)
			return;
		for(auto& i : list) {
			if(auto m = std::get_if<notification::message>(&i.what); m)
				window->messages.push_back(*m);
		}
		std::erase_if(list, [](item const& i) { return std::holds_alternative<notification::message>(i.what); });
		window->set_visible(state, true);
		window->impl_on_update(state);
		state.ui_state.root->move_child_to_front(window);
	} else { // one by one, the newest first
		auto i = std::move(list.back());
		list.pop_back();
		if(auto e = std::get_if<event_data_wrapper>(&i.what); e)
			new_event_window(state, *e);
		else if(auto l = std::get_if<military::land_battle_report>(&i.what); l)
			land_combat_end_popup::make_new_report(state, *l);
		else
			naval_combat_end_popup::make_new_report(state, std::get<military::naval_battle_report>(i.what));
	}
	state.game_state_updated.store(true, std::memory_order::release);
}

class feed_icon : public button_element_base {
public:
	kind shown_kind = kind::war;
	void on_update(sys::state& state) noexcept override { frame = int32_t(shown_kind); }
	void button_action(sys::state& state) noexcept override { open(state, shown_kind); }
	void button_right_action(sys::state& state) noexcept override {
		items[size_t(shown_kind)].clear();
		state.game_state_updated.store(true, std::memory_order::release);
	}
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		if(latest_kind == shown_kind) { // new: a light rim that fades
			auto age = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - latest_at).count();
			if(age < 6000)
				ogl::render_alpha_colored_rect(state, float(x - 2), float(y - 2), float(base_data.size.x + 4), float(base_data.size.y + 4), 1.0f, 0.88f, 0.5f, 1.0f - float(age) / 6000.0f);
		}
		button_element_base::render(state, x, y);
	}
	tooltip_behavior has_tooltip(sys::state& state) noexcept override { return tooltip_behavior::variable_tooltip; }
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		auto& list = items[size_t(shown_kind)];
		int32_t lines = 0;
		for(size_t n = list.size(); n-- > 0 && lines < 6; ++lines) {
			auto box = text::open_layout_box(contents);
			text::add_to_layout_box(state, contents, box, list[n].day, text::text_color::yellow);
			text::add_to_layout_box(state, contents, box, std::string_view(": " ));
			text::add_unparsed_text_to_layout_box(state, contents, box, title_of(state, list[n]));
			text::close_layout_box(contents, box);
			if(auto m = std::get_if<notification::message>(&list[n].what); m && m->body && (lines == 0 || list.size() <= 3))
				m->body(state, contents);
		}
		if(int32_t(list.size()) > lines)
			text::add_line(state, contents, "alice_feed_more", text::variable_type::x, int64_t(int32_t(list.size()) - lines));
		text::add_line_break_to_layout(state, contents);
		text::add_line(state, contents, "alice_feed_tt");
	}
};

class feed_count : public simple_text_element_base {
public:
	kind shown_kind = kind::war;
	void on_update(sys::state& state) noexcept override {
		auto n = items[size_t(shown_kind)].size();
		set_text(state, n > 1 ? std::to_string(n) : std::string());
	}
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		if(!cached_text.empty())
			ogl::render_alpha_colored_rect(state, float(x + base_data.size.x - (cached_text.size() > 1 ? 17 : 11)), float(y), cached_text.size() > 1 ? 17.0f : 11.0f, 14.0f, 0.05f, 0.06f, 0.05f, 0.85f);
		simple_text_element_base::render(state, x, y);
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};

// what has just come in, for a few seconds
class feed_latest : public simple_text_element_base {
public:
	void on_update(sys::state& state) noexcept override {
		auto& list = items[size_t(latest_kind)];
		set_text(state, list.empty() ? std::string() : title_of(state, list.back()));
	}
	void render(sys::state& state, int32_t x, int32_t y) noexcept override {
		if(cached_text.empty() || std::chrono::steady_clock::now() - latest_at > std::chrono::seconds(6))
			return;
		simple_text_element_base::render(state, x, y);
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::unseen; }
};

static int32_t number_after(std::string_view name, std::string_view prefix) {
	int32_t n = -1;
	if(name.starts_with(prefix))
		std::from_chars(name.data() + prefix.size(), name.data() + name.size(), n);
	return n;
}

} // namespace feed

std::unique_ptr<element_base> feed_window::make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept {
	if(name == "latest") {
		auto ptr = make_element_by_type<feed::feed_latest>(state, id);
		latest = ptr.get();
		return ptr;
	}
	if(auto i = feed::number_after(name, "icon"); i >= 0 && i < feed::kind_count) {
		auto ptr = make_element_by_type<feed::feed_icon>(state, id);
		ptr->shown_kind = feed::kind(i);
		return ptr;
	}
	if(auto c = feed::number_after(name, "count"); c >= 0 && c < feed::kind_count) {
		auto ptr = make_element_by_type<feed::feed_count>(state, id);
		ptr->shown_kind = feed::kind(c);
		return ptr;
	}
	return nullptr;
}

void feed_window::on_update(sys::state& state) noexcept {
	feed::forget_old(state);
	auto width = int32_t(float(state.x_size) / state.user_settings.ui_scale);
	bool beside_topbar = width >= 1480; // otherwise there is only room below it
	base_data.position.x = int16_t(width - base_data.size.x - 8);
	base_data.position.y = int16_t(beside_topbar ? 4 : 86);
	int32_t x = base_data.size.x - 34; // from the right
	std::array<int32_t, size_t(feed::kind_count)> at{};
	at.fill(-1);
	for(int32_t k = 0; k < feed::kind_count; ++k) {
		if(!feed::items[size_t(k)].empty() && x >= 0) {
			at[size_t(k)] = x;
			x -= feed::feed_icon_step;
		}
	}
	for(auto& c : children) {
		auto name = state.to_string_view(c->base_data.name);
		auto icon = feed::number_after(name, "icon");
		auto count = feed::number_after(name, "count");
		auto k = std::max(icon, count);
		if(k < 0)
			continue;
		c->set_visible(state, at[size_t(k)] >= 0);
		c->base_data.position.x = int16_t(at[size_t(k)] + (count >= 0 ? 3 : 0));
		c->base_data.position.y = int16_t(count >= 0 ? 19 : 0);
	}
}

// ---------------------------------------------------------------- alerts

namespace {

void open_screen(sys::state& state, element_base* window) {
	if(!window)
		return;
	if(state.ui_state.topbar_subwindow && state.ui_state.topbar_subwindow != window)
		state.ui_state.topbar_subwindow->set_visible(state, false);
	window->set_visible(state, true);
	state.ui_state.root->move_child_to_front(window);
	state.ui_state.topbar_subwindow = window;
	window->impl_on_update(state);
}

// in the order of the pictures in feed_alerts.png, the most urgent first
enum alert_picture : int32_t {
	alert_occupied, alert_money, alert_great_power, alert_rebels, alert_crisis, alert_research, alert_focus, alert_idle_units, alert_no_general, alert_closed_factories,
	alert_unemployed, alert_election, alert_decision, alert_reform, alert_influence, alert_colony, alert_deadline
};

// The game already knew most of these, as small lamps in the top bar: their rules and explanations are used as they are, with a click added.
template<typename Lamp, int32_t picture, int32_t lit, int32_t also_lit, element_base* ui::state::*screen>
class lamp_alert : public Lamp, public alert_flag {
public:
	void on_update(sys::state& state) noexcept override {
		Lamp::on_update(state);
		shown = Lamp::frame == lit || Lamp::frame == also_lit;
		Lamp::frame = picture;
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override {
		return type == mouse_probe_type::click || type == mouse_probe_type::tooltip ? message_result::consumed : message_result::unseen;
	}
	message_result on_lbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override {
		sound::play_interface_sound(state, sound::get_click_sound(state), state.user_settings.interface_volume * state.user_settings.master_volume);
		open_screen(state, state.ui_state.*screen);
		return message_result::consumed;
	}
};
// those that were buttons keep what they did
template<typename Lamp, int32_t picture, int32_t lit, int32_t also_lit>
class lamp_button_alert : public Lamp, public alert_flag {
public:
	void on_update(sys::state& state) noexcept override {
		Lamp::on_update(state);
		shown = Lamp::frame == lit || Lamp::frame == also_lit;
		Lamp::frame = picture;
	}
};

using crisis_alert = lamp_alert<topbar_crisis_icon, alert_crisis, 0, 1, &ui::state::diplomacy_subwindow>;
using great_power_alert = lamp_alert<topbar_losing_gp_status_icon, alert_great_power, 0, 0, &ui::state::diplomacy_subwindow>;
using influence_alert = lamp_alert<topbar_sphere_icon, alert_influence, 0, 0, &ui::state::diplomacy_subwindow>;
using closed_factories_alert = lamp_alert<topbar_closed_factories_icon, alert_closed_factories, 0, 0, &ui::state::production_subwindow>;
class unemployed_alert : public lamp_alert<topbar_unemployment_icon, alert_unemployed, 0, 0, &ui::state::production_subwindow> {
public:
	void on_update(sys::state& state) noexcept override {
		lamp_alert::on_update(state);
		// a few people between two jobs are normal
		float workers = 0.0f, working = 0.0f;
		for(auto type : { state.culture_definitions.primary_factory_worker, state.culture_definitions.secondary_factory_worker }) {
			workers += state.world.nation_get_demographics(state.local_player_nation, demographics::to_key(state, type));
			working += state.world.nation_get_demographics(state.local_player_nation, demographics::to_employment_key(state, type));
		}
		shown = shown && workers > 0.0f && working < workers * 0.9f;
	}
};
using election_alert = lamp_alert<topbar_ongoing_election_icon, alert_election, 0, 0, &ui::state::politics_subwindow>;
using decision_alert = lamp_button_alert<topbar_available_decisions_icon, alert_decision, 0, 0>;
using reform_alert = lamp_button_alert<topbar_available_reforms_icon, alert_reform, 0, 0>;
using colony_alert = lamp_button_alert<topbar_colony_icon, alert_colony, 0, 1>;

class rebels_alert : public lamp_button_alert<topbar_rebels_icon, alert_rebels, 0, 0> {
public:
	void on_update(sys::state& state) noexcept override {
		lamp_button_alert::on_update(state);
		// there are always some malcontents: warn when they are up in arms or about to be
		bool serious = false;
		for(auto rf : state.world.nation_get_rebellion_within(state.local_player_nation))
			serious = serious || rf.get_rebels().get_organization() >= 0.5f || rebel::get_faction_brigades_active(state, rf.get_rebels()) > 0;
		shown = shown && serious;
	}
};

class plain_alert : public button_element_base, public alert_flag {
public:
	tooltip_behavior has_tooltip(sys::state& state) noexcept override { return tooltip_behavior::variable_tooltip; }
};

class money_alert : public plain_alert {
public:
	void on_update(sys::state& state) noexcept override {
		frame = alert_money;
		auto b = economy::national_budget::balance_of_today(state, state.local_player_nation);
		shown = state.world.nation_get_spending_level(state.local_player_nation) < 1.0f || (b.days_left >= 0.0f && b.days_left < 180.0f);
	}
	void button_action(sys::state& state) noexcept override { open_screen(state, state.ui_state.budget_subwindow); }
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		if(state.world.nation_get_spending_level(state.local_player_nation) < 1.0f)
			text::add_line(state, contents, "alice_alert_money", text::variable_type::x, text::fp_percentage{ state.world.nation_get_spending_level(state.local_player_nation) });
		describe_balance(state, contents);
	}
};

class research_alert : public plain_alert {
public:
	void on_update(sys::state& state) noexcept override {
		frame = alert_research;
		auto n = state.local_player_nation;
		shown = state.world.nation_get_is_civilized(n) && !nations::current_research(state, n);
	}
	void button_action(sys::state& state) noexcept override { open_screen(state, state.ui_state.technology_subwindow); }
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override { text::add_line(state, contents, "alice_alert_research"); }
};

class focus_alert : public plain_alert {
public:
	void on_update(sys::state& state) noexcept override {
		frame = alert_focus;
		auto n = state.local_player_nation;
		shown = nations::national_focuses_in_use(state, n) < nations::max_national_focuses(state, n);
	}
	void button_action(sys::state& state) noexcept override {
		if(auto p = state.world.nation_get_capital(state.local_player_nation); p) {
			state.set_selected_province(p);
			static_cast<province_view_window*>(state.ui_state.province_window)->set_active_province(state, p);
			state.map_state.center_map_on_province(state, p);
		}
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		auto n = state.local_player_nation;
		text::add_line(state, contents, "alice_alert_focus", text::variable_type::x, int64_t(nations::max_national_focuses(state, n) - nations::national_focuses_in_use(state, n)));
	}
};

class deadline_alert : public plain_alert {
public:
	void on_update(sys::state& state) noexcept override {
		frame = alert_deadline;
		shown = focus_deadlines_near(state);
	}
	void button_action(sys::state& state) noexcept override { toggle_focus_tree(state); }
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		text::add_line(state, contents, "alice_alert_deadline");
		describe_focus_deadlines(state, contents);
	}
};

// goes round the places one click at a time
class place_alert : public plain_alert {
	size_t next = 0;
protected:
	std::vector<dcon::province_id> places;
public:
	void button_action(sys::state& state) noexcept override {
		if(places.empty())
			return;
		next = next < places.size() ? next : 0;
		state.map_state.center_map_on_province(state, places[next++]);
	}
	void list_places(sys::state& state, text::columnar_layout& contents) {
		for(size_t i = 0; i < places.size() && i < 10; ++i) {
			auto box = text::open_layout_box(contents, 15);
			text::add_to_layout_box(state, contents, box, places[i]);
			text::close_layout_box(contents, box);
		}
	}
};

class occupied_alert : public place_alert {
public:
	void on_update(sys::state& state) noexcept override {
		frame = alert_occupied;
		places.clear();
		for(auto po : state.world.nation_get_province_ownership(state.local_player_nation)) {
			auto p = po.get_province();
			auto holder = p.get_nation_from_province_control();
			if(holder != state.local_player_nation && (!holder || military::are_at_war(state, holder, state.local_player_nation)))
				places.push_back(p);
			else if(military::province_is_under_siege(state, p) && holder == state.local_player_nation)
				places.push_back(p);
		}
		shown = !places.empty();
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		text::add_line(state, contents, "alice_alert_occupied");
		list_places(state, contents);
	}
};

class idle_units_alert : public place_alert {
	std::vector<dcon::army_id> units;
	size_t next_unit = 0;
public:
	void on_update(sys::state& state) noexcept override {
		frame = alert_idle_units;
		places.clear();
		units.clear();
		if(state.world.nation_get_is_at_war(state.local_player_nation)) {
			for(auto a : military::fronts::list_free_armies(state)) {
				if(state.world.army_get_path(a).size() > 0 || state.world.army_get_battle_from_army_battle_participation(a) || state.world.army_get_navy_from_army_transport(a))
					continue;
				units.push_back(a);
				places.push_back(state.world.army_get_location_from_army_location(a));
			}
		}
		shown = !units.empty();
	}
	void button_action(sys::state& state) noexcept override {
		if(units.empty())
			return;
		next_unit = next_unit < units.size() ? next_unit : 0;
		auto a = units[next_unit++];
		if(!state.world.army_is_valid(a))
			return;
		game_scene::select_front(state, dcon::battle_front_id{});
		state.selected_armies.clear();
		state.selected_navies.clear();
		state.selected_armies.push_back(a);
		state.map_state.center_map_on_province(state, state.world.army_get_location_from_army_location(a));
		state.game_state_updated.store(true, std::memory_order::release);
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		text::add_line(state, contents, "alice_alert_idle_units", text::variable_type::x, int64_t(units.size()));
		list_places(state, contents);
	}
};

class no_general_alert : public place_alert {
public:
	void on_update(sys::state& state) noexcept override {
		frame = alert_no_general;
		places.clear();
		bool somebody_free = false;
		for(auto ll : state.world.nation_get_leader_loyalty(state.local_player_nation)) {
			auto l = ll.get_leader();
			somebody_free = somebody_free || (!l.get_is_admiral() && !l.get_army_from_army_leadership());
		}
		if(somebody_free) {
			for(auto ac : state.world.nation_get_army_control(state.local_player_nation)) {
				auto a = ac.get_army();
				auto regiments = a.get_army_membership();
				if(!a.get_general_from_army_leadership() && regiments.end() - regiments.begin() > 3)
					places.push_back(a.get_location_from_army_location());
			}
		}
		shown = !places.empty();
	}
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override {
		text::add_line(state, contents, "alice_alert_no_general", text::variable_type::x, int64_t(places.size()));
		list_places(state, contents);
	}
};

} // namespace

template<typename T>
std::unique_ptr<element_base> alert_window::alert(sys::state& state, dcon::gui_def_id id, int32_t picture) {
	auto ptr = make_element_by_type<T>(state, id);
	entries.push_back(entry{ ptr.get(), ptr.get(), picture });
	return ptr;
}

std::unique_ptr<element_base> alert_window::make_child(sys::state& state, std::string_view name, dcon::gui_def_id id) noexcept {
	switch(feed::number_after(name, "alert")) {
	case alert_occupied: return alert<occupied_alert>(state, id, alert_occupied);
	case alert_money: return alert<money_alert>(state, id, alert_money);
	case alert_great_power: return alert<great_power_alert>(state, id, alert_great_power);
	case alert_rebels: return alert<rebels_alert>(state, id, alert_rebels);
	case alert_crisis: return alert<crisis_alert>(state, id, alert_crisis);
	case alert_research: return alert<research_alert>(state, id, alert_research);
	case alert_focus: return alert<focus_alert>(state, id, alert_focus);
	case alert_idle_units: return alert<idle_units_alert>(state, id, alert_idle_units);
	case alert_no_general: return alert<no_general_alert>(state, id, alert_no_general);
	case alert_closed_factories: return alert<closed_factories_alert>(state, id, alert_closed_factories);
	case alert_unemployed: return alert<unemployed_alert>(state, id, alert_unemployed);
	case alert_election: return alert<election_alert>(state, id, alert_election);
	case alert_decision: return alert<decision_alert>(state, id, alert_decision);
	case alert_reform: return alert<reform_alert>(state, id, alert_reform);
	case alert_influence: return alert<influence_alert>(state, id, alert_influence);
	case alert_colony: return alert<colony_alert>(state, id, alert_colony);
	case alert_deadline: return alert<deadline_alert>(state, id, alert_money); // stands among the urgent ones
	default: return nullptr;
	}
}

void alert_window::on_update(sys::state& state) noexcept {
	if(!state.local_player_nation)
		return;
	if(!sorted) {
		std::sort(entries.begin(), entries.end(), [](entry const& a, entry const& b) { return a.picture < b.picture; });
		sorted = true;
	}
	int32_t x = 0;
	for(auto& e : entries) {
		e.icon->impl_on_update(state);
		e.icon->set_visible(state, e.flag->shown);
		e.icon->base_data.position.x = int16_t(x);
		if(e.flag->shown)
			x += feed::feed_icon_step;
	}
}

message_result alert_window::get(sys::state& state, Cyto::Any& payload) noexcept {
	if(payload.holds_type<dcon::nation_id>()) {
		payload.emplace<dcon::nation_id>(state.local_player_nation);
		return message_result::consumed;
	}
	return window_element_base::get(state, payload);
}

void open_budget_screen(sys::state& state) {
	open_screen(state, state.ui_state.budget_subwindow);
}
void describe_balance(sys::state& state, text::layout_base& contents) {
	auto b = economy::national_budget::balance_of_today(state, state.local_player_nation);
	text::add_line(state, contents, "alice_balance_line", text::variable_type::x, text::fp_currency{ b.income }, text::variable_type::y, text::fp_currency{ b.spending }, text::variable_type::val, text::fp_currency{ b.left_over() });
	if(b.days_left >= 0.0f)
		text::add_line(state, contents, "alice_balance_lasts", text::variable_type::x, text::pretty_integer{ int64_t(b.days_left) });
	else
		text::add_line(state, contents, "alice_balance_grows");
	if(b.largest > 0.0f) {
		text::substitution_map sub;
		text::add_to_substitution_map(sub, text::variable_type::x, state.lookup_key(b.largest_name));
		text::add_to_substitution_map(sub, text::variable_type::y, text::fp_currency{ b.largest });
		auto box = text::open_layout_box(contents);
		text::localised_format_box(state, contents, box, "alice_balance_largest", sub);
		text::close_layout_box(contents, box);
	}
	if(state.world.nation_get_local_loan(state.local_player_nation) > 0.0f)
		text::add_line(state, contents, "alice_balance_loan");
}

}
