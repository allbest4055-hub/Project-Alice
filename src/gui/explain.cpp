#include "explain.hpp"
#include "commands.hpp"
#include "economy_stats.hpp"
#include "gui_effect_tooltips.hpp"
#include "gui_element_types.hpp"
#include "gui_feed.hpp"
#include "gui_trigger_tooltips.hpp"
#include "national_budget.hpp"
#include "nations.hpp"
#include "system_state.hpp"
#include "triggers.hpp"
#include <algorithm>
#include <cmath>

namespace ui {

namespace {

std::string words(sys::state& state, std::string_view key) {
	return text::produce_simple_string(state, key);
}
std::string fit(sys::state& state, std::string_view key, std::string const& x, std::string const& y = {}, std::string const& z = {}) {
	text::substitution_map sub;
	text::add_to_substitution_map(sub, text::variable_type::x, std::string_view(x));
	text::add_to_substitution_map(sub, text::variable_type::y, std::string_view(y));
	text::add_to_substitution_map(sub, text::variable_type::val, std::string_view(z));
	return text::resolve_string_substitution(state, key, sub);
}
std::string today(sys::state& state) {
	return kit::day(state, state.current_date.value);
}
dcon::ideology_id ideology_named(sys::state& state, std::string_view name) {
	for(auto i : state.world.in_ideology) {
		if(state.to_string_view(i.get_name()) == name)
			return i;
	}
	return {};
}
std::string council_key(sys::state& state, dcon::ideology_id i) {
	return "council:" + std::string(state.to_string_view(state.world.ideology_get_name(i)));
}
std::string name_of_ideology(sys::state& state, dcon::ideology_id i) { // as the country calls it
	if(auto f = focus_tree::faction_of(state, state.local_player_nation, i); f)
		return text::produce_simple_string(state, f->name);
	return text::produce_simple_string(state, state.world.ideology_get_name(i));
}
ogl::color3f color_of_ideology(sys::state& state, dcon::ideology_id i) {
	if(auto f = focus_tree::faction_of(state, state.local_player_nation, i); f)
		return get_text_color(state, text::char_to_color(f->color));
	auto c = state.world.ideology_get_color(i);
	return ogl::color3f{ std::max(0.3f, sys::red_from_int(c)), std::max(0.3f, sys::green_from_int(c)), std::max(0.3f, sys::blue_from_int(c)) };
}
std::string metric_name(sys::state& state, history::metric const& m) {
	return m.ideology ? fit(state, "alice_explain_share_of", name_of_ideology(state, m.ideology)) : text::produce_simple_string(state, m.name);
}

// The last change that was written down. Only the difference is known, so nothing is said about why
void tell_last_change(kit::sheet& s, std::string const& key, history::unit u) {
	float was = 0.0f;
	if(auto c = history::last_change(s.state, s.state.local_player_nation, key, &was); c)
		s.words(fit(s.state, "alice_explain_last_change", kit::day(s.state, c->day), kit::exact(u, was), kit::exact(u, c->value)), kit::face::small, kit::tone::dim);
	else
		s.words(words(s.state, "alice_explain_no_change"), kit::face::small, kit::tone::dim);
}
kit::button to_history(sys::state& state, std::string const& key) {
	return kit::button{ "history", words(state, "alice_explain_history"), [key](sys::state& st) { show_history(st, key); } };
}

std::pair<std::string, std::string> split(std::string const& s) {
	auto at = s.find(':');
	return at == std::string::npos ? std::make_pair(s, std::string()) : std::make_pair(s.substr(0, at), s.substr(at + 1));
}
int32_t box_named(focus_tree::tree const& t, std::string const& key) {
	for(size_t i = 0; i < t.boxes.size(); ++i) {
		if(t.boxes[i].key == key)
			return int32_t(i);
	}
	return -1;
}

} // namespace

// ---------------------------------------------------------------- what a project asks for

std::vector<requirement> requirements_of(sys::state& state, focus_tree::tree const& t, int32_t index) {
	std::vector<requirement> r;
	auto n = state.local_player_nation;
	auto& b = t.boxes[index];
	auto next_subject = [&]() { return "need:" + b.key + ":" + std::to_string(r.size()); };
	auto verdict = [&](requirement& q) {
		if(q.verdict.empty())
			q.verdict = words(state, q.met ? "alice_need_met" : "alice_need_open");
	};
	auto project = [&](std::vector<int32_t> const& group) {
		requirement q;
		q.subject = next_subject();
		std::string names;
		for(auto i : group) {
			q.met = q.met || focus_tree::is_done(state, n, t.boxes[i]);
			names += (names.empty() ? "" : " " + words(state, "alice_focus_or") + " ") + text::produce_simple_string(state, t.boxes[i].name);
		}
		q.name = names;
		q.rule = words(state, "alice_need_project");
		q.sentence = fit(state, "alice_need_project_sentence", names);
		q.verdict = words(state, q.met ? "alice_need_done" : "alice_need_not_done");
		r.push_back(std::move(q));
	};
	for(auto i : b.after)
		project({ i });
	for(auto& g : b.any)
		project(g);

	auto key = b.start ? state.world.decision_get_allow(b.start) : dcon::trigger_key{};
	if(!key)
		return r;
	auto slot = trigger::to_generic(n);
	auto relation = [&](uint16_t code, std::string const& limit) {
		switch(code & trigger::association_mask) {
		case trigger::association_lt: return fit(state, "alice_need_below", limit);
		case trigger::association_le: return fit(state, "alice_need_at_most", limit);
		case trigger::association_gt: return fit(state, "alice_need_above", limit);
		case trigger::association_ge: return fit(state, "alice_need_at_least", limit);
		case trigger::association_ne: return fit(state, "alice_need_not", limit);
		default: return fit(state, "alice_need_exactly", limit);
		}
	};
	auto leaf = [&](uint16_t const* data) {
		requirement q;
		q.subject = next_subject();
		q.met = trigger::evaluate(state, data, slot, slot, -1); // the rule itself, and nothing that was worked out for the screen
		auto code = uint16_t(data[0] & trigger::code_mask);
		if(code == trigger::upper_house) {
			auto i = trigger::payload(data[3]).ideo_id;
			auto limit = trigger::seats_from_payload(data + 1);
			auto value = state.world.nation_get_upper_house(n, i);
			q.metric = council_key(state, i);
			q.name = fit(state, "alice_explain_share_of", name_of_ideology(state, i));
			q.now = kit::share(value, limit);
			auto shown = text::format_float(limit, std::abs(limit - std::round(limit)) < 0.01f ? 0 : 1) + "%";
			q.rule = relation(data[0], shown);
			q.sentence = fit(state, "alice_need_council_sentence", name_of_ideology(state, i), q.now, q.rule);
		} else if(code == trigger::money) {
			auto limit = trigger::read_float_from_payload(data + 1);
			auto value = state.world.nation_get_treasury(n);
			q.metric = "treasury";
			q.name = words(state, "alice_history_treasury");
			q.now = kit::exact_money(value);
			q.rule = relation(data[0], kit::exact_money(limit));
			q.sentence = fit(state, "alice_need_money_sentence", q.now, q.rule);
			if(!q.met && value < limit)
				q.verdict = fit(state, "alice_need_short", kit::exact_money(std::max(1.0f, std::ceil(limit - value))));
		} else {
			q.plain = true;
			q.words = [&state, data, slot](text::endless_layout& contents) { trigger_description_part(state, contents, data, slot, slot, -1); };
			q.sentence = words(state, "alice_need_plain_sentence");
		}
		verdict(q);
		r.push_back(std::move(q));
	};
	// all conditions of the outermost block have to hold, so each of them is a requirement of its own
	auto data = state.trigger_data.data() + state.trigger_data_indices[key.index() + 1];
	auto code = uint16_t(data[0] & trigger::code_mask);
	if(code == trigger::generic_scope && (data[0] & trigger::is_disjunctive_scope) == 0) {
		auto end = data + 1 + trigger::get_trigger_payload_size(data);
		for(auto sub = data + 2 + trigger::trigger_scope_data_payload(data[0]); sub < end; sub += 1 + trigger::get_trigger_payload_size(sub))
			leaf(sub);
	} else {
		leaf(data);
	}
	return r;
}

// ---------------------------------------------------------------- the cards

namespace explain {

namespace {

struct resolved {
	bool found = false;
	std::string title;
	std::function<void(kit::sheet&)> page;
};

resolved look_up(sys::state& state, std::string const& subject) {
	resolved r;
	auto n = state.local_player_nation;
	if(!n)
		return r;
	auto [kind, rest] = split(subject);
	auto tree = focus_tree::tree_of(state, n);

	if(kind == "metric") {
		auto m = history::find_metric(state, rest);
		if(!m)
			return r;
		if(m->ideology && focus_tree::faction_of(state, n, m->ideology))
			return look_up(state, "faction:" + split(rest).second);
		r.found = true;
		r.title = metric_name(state, *m);
		r.page = [m = *m, key = rest](kit::sheet& s) {
			auto& st = s.state;
			auto now = history::value_now(st, st.local_player_nation, m);
			s.words(kit::exact(m.kind, now), kit::face::heading, kit::tone::normal);
			s.words(fit(st, "alice_explain_as_of", today(st)), kit::face::small, kit::tone::dim);
			if(st.key_is_localized(m.about))
				s.words(text::produce_simple_string(st, m.about));
			tell_last_change(s, key, m.kind);
			if(key == "treasury") {
				s.section(words(st, "alice_explain_a_day"));
				auto b = economy::national_budget::balance_of_today(st, st.local_player_nation);
				s.row("income", words(st, "alice_explain_income"), kit::exact_money(b.income), {}, {}, kit::tone::good);
				s.row("spending", words(st, "alice_explain_spending"), kit::exact_money(b.spending), {}, {}, kit::tone::warn);
				s.row("left", words(st, "alice_explain_left_over"), kit::change(history::unit::money, b.left_over()), {}, {}, b.left_over() < 0.0f ? kit::tone::bad : kit::tone::good);
				if(b.largest > 0.0f)
					s.row("largest", words(st, b.largest_name), kit::exact_money(b.largest), words(st, "alice_explain_largest"), {}, kit::tone::dim);
				if(b.days_left >= 0.0f)
					s.words(fit(st, "alice_explain_lasts", std::to_string(int32_t(b.days_left))), kit::face::small, kit::tone::warn);
				s.words(words(st, "alice_explain_estimate"), kit::face::small, kit::tone::dim);
			}
			s.gap();
			std::vector<kit::button> b{ to_history(st, key) };
			if(key == "treasury")
				b.push_back(kit::button{ "budget", words(st, "alice_explain_budget"), [](sys::state& q) { open_budget_screen(q); } });
			s.buttons(b);
		};
		return r;
	}
	if(kind == "faction") {
		auto i = ideology_named(state, rest);
		auto f = i ? focus_tree::faction_of(state, n, i) : nullptr;
		if(!f)
			return r;
		r.found = true;
		r.title = text::produce_simple_string(state, f->name);
		r.page = [i, f = *f](kit::sheet& s) {
			auto& st = s.state;
			auto us = st.local_player_nation;
			auto value = focus_tree::share_of(st, us, f);
			s.words(kit::share(value), kit::face::heading);
			s.words(fit(st, "alice_explain_seats_as_of", today(st)), kit::face::small, kit::tone::dim);
			auto party = st.world.nation_get_ruling_party(us);
			if(party && st.world.political_party_get_ideology(party) == i)
				s.words(words(st, "alice_focus_they_govern"), kit::face::body, kit::tone::gold);
			s.rich([&](text::endless_layout& c) {
				auto box = text::open_layout_box(c);
				text::add_to_layout_box(st, c, box, f.about);
				text::close_layout_box(c, box);
			});
			if(f.lasting) {
				if(auto l = st.world.nation_get_variables(us, f.lasting); std::abs(l) >= 0.5f)
					s.words(fit(st, "alice_focus_by_our_acts", kit::change(history::unit::whole, l)), kit::face::small, l > 0.0f ? kit::tone::good : kit::tone::bad);
			}
			tell_last_change(s, council_key(st, i), history::unit::percent);
			s.gap();
			s.buttons({ to_history(st, council_key(st, i)) });
			if(auto t = focus_tree::tree_of(st, us); t) { // the one place where their favour can be bought, and it says so
				for(auto& a : t->actions) {
					if(a.ideology != i)
						continue;
					s.section(text::produce_simple_string(st, a.name));
					s.rich([&](text::endless_layout& c) { // tells the cost and every seat it moves
						auto box = text::open_layout_box(c);
						text::add_to_layout_box(st, c, box, a.about);
						text::close_layout_box(c, box);
					}, kit::face::small);
					bool can = command::can_take_decision(st, us, a.decision);
					s.buttons({ kit::button{ "favor", words(st, "alice_explain_favor"), [d = a.decision](sys::state& q) {
						if(command::can_take_decision(q, q.local_player_nation, d)) // things may have changed since it was drawn
							command::take_decision(q, q.local_player_nation, d);
					}, can, words(st, "alice_explain_favor_not_now"), true } });
				}
			}
		};
		return r;
	}
	if(kind == "council") {
		if(!tree || tree->factions.empty())
			return r;
		r.found = true;
		r.title = text::produce_simple_string(state, tree->council_name);
		r.page = [](kit::sheet& s) {
			auto& st = s.state;
			auto t = focus_tree::tree_of(st, st.local_player_nation);
			if(!t)
				return;
			s.words(text::produce_simple_string(st, t->council_about));
			s.words(fit(st, "alice_explain_seats_as_of", today(st)), kit::face::small, kit::tone::dim);
			auto party = st.world.nation_get_ruling_party(st.local_player_nation);
			std::string first;
			for(auto& f : t->factions) {
				if(f.outside)
					continue;
				auto name = std::string(st.to_string_view(st.world.ideology_get_name(f.ideology)));
				bool rules = party && st.world.political_party_get_ideology(party) == f.ideology;
				s.row("faction:" + name, text::produce_simple_string(st, f.name), kit::share(focus_tree::share_of(st, st.local_player_nation, f)), {}, rules ? words(st, "alice_explain_governs") : std::string(), rules ? kit::tone::gold : kit::tone::dim, "faction:" + name);
				if(first.empty())
					first = "council:" + name;
			}
			s.gap();
			s.buttons({ to_history(st, first) });
		};
		return r;
	}
	if(kind == "box") {
		auto i = tree ? box_named(*tree, rest) : -1;
		if(i < 0 || focus_tree::status_of(state, n, *tree, i) == focus_tree::status::hidden || focus_tree::status_of(state, n, *tree, i) == focus_tree::status::hinted)
			return r; // what is hidden stays so
		r.found = true;
		r.title = text::produce_simple_string(state, tree->boxes[i].name);
		r.page = [i, key = rest](kit::sheet& s) {
			auto& st = s.state;
			auto t = focus_tree::tree_of(st, st.local_player_nation);
			if(!t)
				return;
			auto& b = t->boxes[i];
			bool done = focus_tree::is_done(st, st.local_player_nation, b);
			s.words(words(st, done ? "alice_need_done" : "alice_need_not_done"), kit::face::body, done ? kit::tone::good : kit::tone::warn);
			if(st.key_is_localized(b.result))
				s.words(text::produce_simple_string(st, b.result));
			if(!done) {
				for(auto& q : requirements_of(st, *t, i)) {
					if(q.plain)
						s.rich(q.words, kit::face::small);
					else
						s.row(q.subject, q.name, q.now, q.rule, q.verdict, q.met ? kit::tone::good : kit::tone::bad, q.subject);
				}
			}
			s.gap();
			s.buttons({ kit::button{ "project", words(st, "alice_explain_to_project"), [key](sys::state& q) { show_project(q, key); } } });
		};
		return r;
	}
	if(kind == "need") {
		auto cut = rest.rfind(':');
		auto i = tree && cut != std::string::npos ? box_named(*tree, rest.substr(0, cut)) : -1;
		if(i < 0)
			return r;
		auto all = requirements_of(state, *tree, i);
		auto k = size_t(std::max(0, std::atoi(rest.c_str() + cut + 1)));
		if(k >= all.size())
			return r;
		auto& b = tree->boxes[i];
		r.found = true;
		r.title = all[k].plain ? text::produce_simple_string(state, b.name) : all[k].name;
		r.page = [i, k, q = all[k], which = k < b.after.size() ? std::vector<int32_t>{ b.after[k] } : k < b.after.size() + b.any.size() ? b.any[k - b.after.size()] : std::vector<int32_t>{}](kit::sheet& s) {
			auto& st = s.state;
			auto t = focus_tree::tree_of(st, st.local_player_nation);
			if(!t)
				return;
			s.words(q.verdict, kit::face::title, q.met ? kit::tone::good : kit::tone::bad);
			s.words(q.sentence);
			if(q.plain)
				s.rich(q.words);
			s.words(fit(st, "alice_need_for", text::produce_simple_string(st, t->boxes[i].name), today(st)), kit::face::small, kit::tone::dim);
			for(auto w : which)
				s.row("box:" + t->boxes[w].key, text::produce_simple_string(st, t->boxes[w].name), {}, {}, words(st, focus_tree::is_done(st, st.local_player_nation, t->boxes[w]) ? "alice_need_done" : "alice_need_not_done"),
					focus_tree::is_done(st, st.local_player_nation, t->boxes[w]) ? kit::tone::good : kit::tone::bad, "box:" + t->boxes[w].key);
			if(!q.metric.empty()) {
				if(auto m = history::find_metric(st, q.metric); m) {
					tell_last_change(s, q.metric, m->kind);
					s.row("metric:" + q.metric, metric_name(st, *m), kit::exact(m->kind, history::value_now(st, st.local_player_nation, *m)), {}, {}, kit::tone::gold, "metric:" + q.metric);
					s.gap();
					s.buttons({ to_history(st, q.metric) });
				}
			}
		};
		return r;
	}
	return r;
}

class card : public kit::window {
public:
	std::string subject;
	bool pinned = false;
	std::string from; // what it was opened for, and from which surface
	element_base* parent_surface = nullptr;
	bool beside = true;
	uint32_t measured_with = 0;
	std::chrono::steady_clock::time_point last_wanted{}, last_drawn{};
	int32_t unwanted = 0; // pictures in which neither it nor what opened it was under the mouse: time alone would close it at once where pictures come slowly

	void show(sys::state& state, element_base& source, std::string const& s, bool pin, bool at_its_side) {
		beside = at_its_side;
		bool same = is_visible() && subject == s;
		subject = s;
		pinned = pin || (same && pinned);
		parent_surface = &source;
		last_wanted = std::chrono::steady_clock::now();
		if(same) {
			raise(state);
			rebuild(state);
			return;
		}
		scroll = 0.0f;
		focus.clear();
		set_visible(state, true);
		measure(state);
		place(state);
		rebuild(state);
		raise(state);
	}
	void measure(sys::state& state) { // as large as what it says needs, with the text as large as it is now
		measured_with = kit::prefs().revision;
		auto k = 0.55f + 0.45f * kit::prefs().text;
		base_data.size = xy_pair{ int16_t(360.0f * k), 200 };
		rebuild(state);
		auto screen = state.ui_state.root->base_data.size;
		base_data.size.y = int16_t(std::clamp(wanted_height() + 4.0f, 120.0f, float(screen.y) * 0.8f));
	}
	// beside the surface it came from, where there is room, near the mouse
	void place(sys::state& state) {
		auto screen = state.ui_state.root->base_data.size;
		auto at = get_absolute_location(state, *parent_surface);
		auto mouse_y = int32_t(state.mouse_y_position / state.user_settings.ui_scale);
		auto w = base_data.size.x;
		if(!beside) { // a bar or a number: above it or below it, so that it stays in sight and covers no page
			auto mouse_x = int32_t(state.mouse_x_position / state.user_settings.ui_scale);
			auto above = at.y - base_data.size.y - 6;
			base_data.position = xy_pair{ int16_t(mouse_x - 40), int16_t(above >= 0 ? above : at.y + parent_surface->base_data.size.y + 6) };
			keep_on_screen(state);
			return;
		}
		int32_t x = at.x + parent_surface->base_data.size.x + 6;
		if(x + w > screen.x)
			x = at.x - w - 6;
		if(x < 0) // no room on either side: over it, but not over the mouse
			x = int32_t(state.mouse_x_position / state.user_settings.ui_scale) > screen.x / 2 ? 8 : screen.x - w - 8;
		base_data.position = xy_pair{ int16_t(x), int16_t(mouse_y - 30) };
		keep_on_screen(state);
	}

	void on_update(sys::state& state) noexcept override {
		if(is_visible() && !look_up(state, subject).found) // the country, the government or the game is another one now
			set_visible(state, false);
		if(is_visible() && measured_with != kit::prefs().revision) {
			measure(state);
			keep_on_screen(state);
		}
		window::on_update(state);
	}
	message_result on_lbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override {
		pinned = true; // who touches it wants to keep it
		return window::on_lbutton_down(state, x, y, mods);
	}

protected:
	std::string title_of(sys::state& state) override { return look_up(state, subject).title; }
	void build(sys::state& state, kit::sheet& s) override {
		auto r = look_up(state, subject);
		if(r.found)
			r.page(s);
	}
	void build_foot(sys::state& state, kit::sheet& s) override {
		s.words(words(state, pinned ? "alice_explain_kept" : "alice_explain_keep"), kit::face::small, kit::tone::dim);
	}
};
card* cards[deepest] = {};

void close_from(sys::state& state, int32_t level) {
	for(int32_t i = level; i < deepest; ++i) {
		if(cards[i] && cards[i]->is_visible())
			cards[i]->set_visible(state, false);
	}
}
bool under_mouse(sys::state& state, element_base const& e) {
	auto at = get_absolute_location(state, e);
	auto x = int32_t(state.mouse_x_position / state.user_settings.ui_scale), y = int32_t(state.mouse_y_position / state.user_settings.ui_scale);
	return x >= at.x - 10 && y >= at.y - 10 && x < at.x + e.base_data.size.x + 10 && y < at.y + e.base_data.size.y + 10;
}

} // namespace

std::unique_ptr<element_base> make_card(sys::state& state, int32_t level) {
	auto c = std::make_unique<card>();
	c->level = level;
	c->smallest = xy_pair{ 260, 120 };
	c->flags |= element_base::is_invisible_mask;
	cards[level] = c.get();
	return c;
}
bool exists(sys::state& state, std::string const& subject) {
	return look_up(state, subject).found;
}
uint32_t raised() {
	uint32_t r = 0;
	for(auto c : cards) {
		if(c && c->is_visible())
			r = std::max(r, c->raised);
	}
	return r;
}
bool any_open() {
	return std::any_of(std::begin(cards), std::end(cards), [](card* c) { return c && c->is_visible(); });
}
void close_all(sys::state& state) {
	close_from(state, 0);
}

static void open_card(sys::state& state, element_base& from, int32_t from_level, std::string const& subject, bool pinned, bool beside) {
	auto r = look_up(state, subject);
	if(!r.found)
		return;
	for(int32_t i = 0; i <= from_level && i < deepest; ++i) { // it leads back to where we come from: that card, and not another one
		if(cards[i] && cards[i]->is_visible() && cards[i]->subject == subject) {
			if(pinned)
				cards[i]->raise(state);
			return;
		}
	}
	auto level = std::min(from_level + 1, deepest - 1);
	if(!cards[level] || cards[level] == &from)
		return;
	if(cards[level]->is_visible() && cards[level]->subject != subject)
		close_from(state, level + 1);
	if(pinned) // and those it lies upon stay with it
		for(int32_t i = 0; i < level; ++i)
			cards[i]->pinned = cards[i]->is_visible();
	cards[level]->show(state, from, subject, pinned, beside);
	if(!beside && state.ui_state.tooltip) { // the tooltip of what was clicked would stay upon it until the mouse moves on
		state.ui_state.last_tooltip = nullptr;
		state.ui_state.tooltip->set_visible(state, false);
	}
}
void open(sys::state& state, kit::surface& from, int32_t level, std::string const& subject, bool pinned) {
	open_card(state, from, level, subject, pinned, true);
}
void open(sys::state& state, element_base& from, int32_t level, std::string const& subject, bool pinned) {
	open_card(state, from, level, subject, pinned, false);
}

void watch(sys::state& state, kit::surface& s, std::chrono::steady_clock::time_point since) {
	auto now = std::chrono::steady_clock::now();
	auto delay = kit::prefs().delay;
	auto next = s.level + 1;
	auto subject = s.hovered_subject();
	if(!subject.empty() && next < deepest && cards[next]) {
		auto c = cards[next];
		if(c->is_visible() && c->subject == subject) {
			c->last_wanted = now;
		} else if(delay > 0 && now - since > std::chrono::milliseconds(delay) && !(c->is_visible() && c->pinned) && state.ui_state.drag_target == nullptr) {
			open(state, s, s.level, subject, false);
		}
	}
	if(s.level >= 0 && s.level < deepest && cards[s.level] == &s) { // a card looks after itself
		auto c = cards[s.level];
		bool child = s.level + 1 < deepest && cards[s.level + 1] && cards[s.level + 1]->is_visible();
		if(under_mouse(state, *c) || child)
			c->last_wanted = now;
		c->unwanted = c->last_wanted == now || c->last_wanted > c->last_drawn ? 0 : c->unwanted + 1;
		c->last_drawn = now;
		bool orphan = !c->parent_surface || !c->parent_surface->is_visible();
		if(!c->pinned && (orphan || (c->unwanted > 2 && now - c->last_wanted > std::chrono::milliseconds(350))))
			c->set_visible(state, false);
	}
}

bool key(sys::state& state, sys::virtual_key k, sys::key_modifiers mods) {
	int32_t top = -1;
	for(int32_t i = 0; i < deepest; ++i) {
		if(cards[i] && cards[i]->is_visible())
			top = i;
	}
	if(top < 0)
		return false;
	if(k == sys::virtual_key::ESCAPE || k == sys::virtual_key::BACK) { // the deepest first
		cards[top]->set_visible(state, false);
		return true;
	}
	if(k == sys::virtual_key::P) {
		for(int32_t i = 0; i <= top; ++i)
			cards[i]->pinned = true;
		cards[top]->rebuild(state);
		return true;
	}
	return cards[top]->pinned && cards[top]->key(state, k, mods);
}

} // namespace explain

// ---------------------------------------------------------------- the history

namespace {

class history_window : public kit::window {
public:
	std::string metric = "treasury";
	history::span span = history::span::year;
	bool table = false;
	size_t page = 0;
	std::vector<std::string> hidden; // lines of a council that the player has put out

protected:
	std::string title_of(sys::state& state) override {
		auto m = history::find_metric(state, metric);
		if(!m)
			return words(state, "alice_explain_history");
		return m->ideology ? words(state, "alice_history_council") : text::produce_simple_string(state, m->name);
	}
	void build(sys::state& state, kit::sheet& s) override {
		auto n = state.local_player_nation;
		auto chosen = history::find_metric(state, metric);
		if(!n || !chosen) {
			s.words(words(state, "alice_history_nothing"));
			return;
		}
		auto again = [this](auto change) {
			return [this, change](sys::state& st) {
				change();
				scroll = 0.0f;
				rebuild(st);
			};
		};
		{ // what
			std::vector<kit::button> all;
			bool council = false;
			for(auto& m : history::list_metrics(state)) {
				if(m.ideology) {
					if(council)
						continue;
					council = true;
					bool any = false;
					std::string first;
					for(auto& o : history::list_metrics(state)) {
						if(o.ideology && (!history::look(state, n, o.key, history::span::month).points.empty() && history::value_now(state, n, o) > 0.0f)) {
							any = true;
							if(first.empty())
								first = o.key;
						}
					}
					if(any)
						all.push_back(kit::button{ "what:council", words(state, "alice_history_council"), again([this, first]() { metric = first; page = 0; }), true, {}, false, bool(chosen->ideology) });
				} else {
					all.push_back(kit::button{ "what:" + m.key, text::produce_simple_string(state, m.name), again([this, k = m.key]() { metric = k; page = 0; }), true, {}, false, m.key == metric });
				}
			}
			s.buttons(all, true);
		}
		{ // how long
			std::vector<kit::button> all;
			for(auto sp : { history::span::month, history::span::year, history::span::five_years, history::span::campaign }) {
				static constexpr char const* names[] = { "alice_history_month", "alice_history_year", "alice_history_five_years", "alice_history_campaign" };
				all.push_back(kit::button{ std::string("span:") + names[int32_t(sp)], words(state, names[int32_t(sp)]), again([this, sp]() { span = sp; page = 0; }), true, {}, false, sp == span });
			}
			all.push_back(kit::button{ "table", words(state, table ? "alice_history_as_chart" : "alice_history_as_table"), again([this]() { table = !table; page = 0; }) });
			s.buttons(all, true);
		}

		auto c = std::make_shared<kit::chart>();
		c->unit = chosen->kind;
		std::vector<kit::button> legend;
		for(auto& m : history::list_metrics(state)) {
			if(chosen->ideology ? !m.ideology : m.key != metric)
				continue;
			auto v = history::look(state, n, m.key, span);
			if(m.ideology && std::none_of(v.points.begin(), v.points.end(), [](history::point const& p) { return p.value > 0.0f; }))
				continue;
			auto name = m.ideology ? name_of_ideology(state, m.ideology) : text::produce_simple_string(state, m.name);
			auto color = m.ideology ? color_of_ideology(state, m.ideology) : kit::look.bright;
			bool out = std::find(hidden.begin(), hidden.end(), m.key) != hidden.end();
			if(m.ideology)
				legend.push_back(kit::button{ "line:" + m.key, name + (v.points.empty() ? std::string() : "  " + kit::exact(m.kind, v.points.back().value)), again([this, k = m.key]() {
					if(auto it = std::find(hidden.begin(), hidden.end(), k); it != hidden.end())
						hidden.erase(it);
					else
						hidden.push_back(k);
				}), true, {}, false, !out, true, color });
			if(!out)
				c->lines.push_back(kit::chart_line{ m.key, name, std::move(v), color });
		}
		c->fit();
		size_t points = 0;
		for(auto& l : c->lines)
			points += l.data.points.size();
		if(!chosen->ideology) { // one value: what it is, and what has become of it
			auto live = history::value_now(state, n, *chosen);
			s.words(kit::exact(chosen->kind, live), kit::face::heading);
			static std::vector<history::point> const none;
			auto& p = c->lines.empty() ? none : c->lines[0].data.points;
			if(p.size() >= 2) {
				auto d = p.back().value - p.front().value;
				s.words(fit(state, chosen->kind == history::unit::percent ? "alice_history_points_since" : "alice_history_change_since", kit::change(chosen->kind, d), kit::day(state, p.front().day), kit::day(state, p.back().day)), kit::face::body, kit::tone::normal);
			}
			if(!p.empty() && (p.back().day != state.current_date.value || std::abs(p.back().value - live) >= (chosen->kind == history::unit::percent ? 0.05f : 2.0f)))
				s.words(fit(state, "alice_history_live_differs", kit::day(state, p.back().day), kit::exact(chosen->kind, p.back().value)), kit::face::small, kit::tone::warn);
		} else {
			s.buttons(legend);
		}
		if(points == 0) {
			s.words(words(state, "alice_history_nothing"), kit::face::body, kit::tone::dim);
			return;
		}
		bool monthly = std::any_of(c->lines.begin(), c->lines.end(), [](kit::chart_line const& l) { return l.data.monthly; });
		if(!table) {
			s.graph(c, std::max(190.0f, float(base_data.size.y) * 0.46f));
			s.words(words(state, "alice_history_chart_hint"), kit::face::small, kit::tone::dim);
		} else {
			build_table(state, s, *c, again);
		}
		s.words(words(state, monthly ? "alice_history_monthly" : "alice_history_daily"), kit::face::small, kit::tone::dim);
		if(auto b = c->lines.empty() ? uint16_t(0) : c->lines[0].data.begins; b > 2)
			s.words(fit(state, "alice_history_begins", kit::day(state, b)), kit::face::small, kit::tone::dim);
		static std::vector<history::mark> const no_marks;
		auto& marks = c->lines.empty() ? no_marks : c->lines[0].data.marks;
		if(!marks.empty()) {
			s.section(words(state, "alice_history_events"));
			for(size_t i = marks.size(); i-- > 0 && marks.size() - i <= 12;) {
				static constexpr char const* kinds[] = { "alice_history_mark_government", "alice_history_mark_party", "alice_history_mark_reform", "alice_history_mark_project" };
				s.row("mark:" + std::to_string(i), marks[i].words, {}, words(state, kinds[std::min<int32_t>(3, int32_t(marks[i].kind))]), kit::day(state, marks[i].day), kit::tone::gold);
			}
			s.words(words(state, "alice_history_not_a_cause"), kit::face::small, kit::tone::dim);
		}
	}
	template<typename F>
	void build_table(sys::state& state, kit::sheet& s, kit::chart const& c, F const& again) {
		std::vector<uint16_t> days;
		for(auto& l : c.lines) {
			for(auto& p : l.data.points)
				days.push_back(p.day);
		}
		std::sort(days.begin(), days.end(), std::greater<>());
		days.erase(std::unique(days.begin(), days.end()), days.end());
		constexpr size_t on_a_page = 31;
		page = std::min(page, (days.size() - 1) / on_a_page);
		for(size_t i = page * on_a_page; i < std::min(days.size(), (page + 1) * on_a_page); ++i) {
			std::string value, moved;
			for(auto& l : c.lines) {
				auto it = std::find_if(l.data.points.begin(), l.data.points.end(), [&](history::point const& p) { return p.day == days[i]; });
				if(it == l.data.points.end())
					continue;
				value += (value.empty() ? "" : "   ") + (c.lines.size() > 1 ? l.name + " " : std::string()) + kit::exact(c.unit, it->value);
				if(c.lines.size() == 1 && it != l.data.points.begin() && !l.data.gap_after(size_t(it - l.data.points.begin()) - 1))
					moved = kit::change(c.unit, it->value - (it - 1)->value);
			}
			s.row("day:" + std::to_string(days[i]), kit::day(state, days[i]), value, {}, moved, moved.empty() || moved[0] == '0' ? kit::tone::dim : moved[0] == '-' ? kit::tone::bad : kit::tone::good);
		}
		if(days.size() > on_a_page)
			s.buttons({ kit::button{ "newer", words(state, "alice_history_newer"), again([this]() { --page; }), page > 0, words(state, "alice_history_no_newer") },
				kit::button{ "older", words(state, "alice_history_older"), again([this]() { ++page; }), (page + 1) * on_a_page < days.size(), words(state, "alice_history_no_older") } });
	}
	void build_foot(sys::state& state, kit::sheet& s) override {
		s.buttons({ kit::button{ "reset", words(state, "alice_kit_reset_layout"), [this](sys::state& st) {
			kit::prefs().reset_layout();
			st.game_state_updated.store(true, std::memory_order::release);
			set_visible(st, false);
			open(st);
		} } });
	}
};
history_window* the_history = nullptr;

} // namespace

std::unique_ptr<element_base> make_history_window(sys::state& state) {
	auto w = std::make_unique<history_window>();
	w->name = "history";
	w->usual = xy_pair{ 760, 620 };
	w->smallest = xy_pair{ 380, 300 };
	w->flags |= element_base::is_invisible_mask;
	the_history = w.get();
	return w;
}
void show_history(sys::state& state, std::string const& metric) {
	if(!the_history || !history::find_metric(state, metric))
		return;
	the_history->metric = metric;
	the_history->hidden.clear();
	the_history->page = 0;
	the_history->scroll = 0.0f;
	the_history->back = [](sys::state& st) { // what it was opened from still lies where it was
		the_history->close(st);
		return true;
	};
	the_history->open(state);
}
bool history_is_open() {
	return the_history && the_history->is_visible();
}

// From the hotkeys, before the game looks at them. Only a window of ours that is open may take a key
bool kit_key(sys::state& state, sys::virtual_key k, sys::key_modifiers mods) {
	auto history_takes = [&]() {
		if(!history_is_open())
			return false;
		if(k == sys::virtual_key::ESCAPE || k == sys::virtual_key::BACK) {
			the_history->close(state);
			return true;
		}
		return the_history->key(state, k, mods);
	};
	bool history_first = history_is_open() && the_history->raised > explain::raised(); // what came last is asked first
	if(history_first && history_takes())
		return true;
	if(explain::key(state, k, mods))
		return true;
	if(!history_first && history_takes())
		return true;
	if(auto p = project_surface(); p && p->key(state, k, mods))
		return true;
	return false;
}

} // namespace ui
