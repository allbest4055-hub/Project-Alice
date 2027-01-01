#include "focus_tree.hpp"
#include "demographics.hpp"
#include "simple_fs.hpp"
#include "system_state.hpp"
#include "triggers.hpp"
#include <charconv>
#include <mutex>

namespace focus_tree {

static std::vector<tree> trees;
static std::vector<bool> focus_decisions;

static std::vector<std::string_view> split(std::string_view line) {
	std::vector<std::string_view> out;
	size_t i = 0;
	while(i < line.size()) {
		while(i < line.size() && uint8_t(line[i]) <= ' ')
			++i;
		auto from = i;
		while(i < line.size() && uint8_t(line[i]) > ' ')
			++i;
		if(i > from)
			out.push_back(line.substr(from, i - from));
	}
	return out;
}
static int32_t number(std::string_view s) {
	int32_t v = 0;
	std::from_chars(s.data(), s.data() + s.size(), v);
	return v;
}

static void read_layout(sys::state& state, std::string_view content, tree& t) {
	auto index_of = [&](std::string_view key) {
		for(size_t i = 0; i < t.boxes.size(); ++i) {
			if(t.boxes[i].key == key)
				return int32_t(i);
		}
		return -1;
	};
	auto ideology = [&](std::string_view name) {
		for(auto i : state.world.in_ideology) {
			if(state.to_string_view(i.get_name()) == name)
				return i.id;
		}
		return dcon::ideology_id{};
	};
	std::string goal;
	struct link { size_t box; int32_t kind; std::vector<std::string> names; };
	std::vector<link> found;
	size_t pos = 0;
	while(pos < content.size()) {
		auto end = content.find('\n', pos);
		auto line = content.substr(pos, end == std::string_view::npos ? std::string_view::npos : end - pos);
		pos = end == std::string_view::npos ? content.size() : end + 1;
		auto w = split(line);
		if(w.empty() || w[0][0] == '#')
			continue;
		auto day = [&](size_t at, bool last) { // a month is written as two words; an end is its last day
			sys::year_month_day d{ number(w[at]), uint16_t(number(w[at + 1])), 1 };
			if(!last)
				return sys::date(d, state.start_date);
			if(++d.month > 12) {
				d.month = 1;
				++d.year;
			}
			return sys::date(d, state.start_date) + -1;
		};
		if(w[0] == "tree" && w.size() > 1) {
			t.id = std::string(w[1]);
		} else if(w[0] == "era" && w.size() > 5) {
			t.eras.push_back(era{ std::string(w[1]), day(2, false), day(4, true), state.lookup_key(w[1]), 0 });
		} else if(w[0] == "branch" && w.size() > 3) {
			t.branches.push_back(branch{ std::string(w[1]), number(w[2]), number(w[3]), state.lookup_key(w[1]) });
		} else if(w[0] == "question" && w.size() > 1) {
			t.question = std::string(w[1]);
		} else if(w[0] == "meter" && w.size() > 3) {
			meter m;
			m.key = std::string(w[1]);
			m.start = number(w[2]);
			m.breaks = std::max(1, number(w[3]));
			t.meters.push_back(std::move(m));
		} else if(w[0] == "action" && w.size() > 1) {
			action a;
			a.key = std::string(w[1]);
			a.ideology = w.size() > 2 ? ideology(w[2]) : dcon::ideology_id{};
			t.actions.push_back(std::move(a));
		} else if(w[0] == "goal" && w.size() > 1) {
			goal = std::string(w[1]);
		} else if(w[0] == "council" && w.size() > 1) {
			t.council_name = state.lookup_key(w[1]);
			t.council_about = state.lookup_key(std::string(w[1]) + "_tt");
		} else if(w[0] == "faction" && w.size() > 3) { // key, ideology, color, outside
			faction f;
			f.key = std::string(w[1]);
			f.ideology = ideology(w[2]);
			f.color = w[3][0];
			f.outside = w.size() > 4;
			if(f.ideology)
				t.factions.push_back(std::move(f));
		} else if(w[0] == "tie" && w.size() > 1) { // key, then the decisions that show its line
			tie i;
			i.key = std::string(w[1]);
			for(size_t k = 2; k < w.size(); ++k) {
				state.world.for_each_decision([&](dcon::decision_id d) {
					if(state.to_string_view(state.world.decision_get_name(d)) == std::string(w[k]) + "_title")
						i.decisions.push_back(d);
				});
			}
			t.ties.push_back(std::move(i));
		} else if(w[0] == "focus" && w.size() > 3) {
			box b;
			b.key = std::string(w[1]);
			b.x = number(w[2]);
			b.y = number(w[3]);
			for(size_t i = 4; i + 1 < w.size(); i += 2) {
				if(w[i] == "icon")
					b.icon = number(w[i + 1]);
				else if(w[i] == "days")
					b.days = number(w[i + 1]);
			}
			t.boxes.push_back(std::move(b));
		} else if(!t.boxes.empty()) {
			auto& b = t.boxes.back();
			std::vector<std::string> names(w.begin() + 1, w.end());
			if(w[0] == "after")
				found.push_back(link{ t.boxes.size() - 1, 0, names });
			else if(w[0] == "any")
				found.push_back(link{ t.boxes.size() - 1, 1, names });
			else if(w[0] == "excludes")
				found.push_back(link{ t.boxes.size() - 1, 2, names });
			else if(w[0] == "reveal")
				b.reveal = names;
			else if(w[0] == "hint")
				b.hint = names;
			else if(w[0] == "event")
				b.starts_event = true;
			else if(w[0] == "time" && w.size() > 5) {
				b.opens = day(1, false);
				b.closes = day(3, true);
				b.era = number(w[5]);
			} else if(w[0] == "deadline" && w.size() > 2) {
				b.kind = w[1] == "lasting" ? penalty::lasting : w[1] == "setback" ? penalty::setback : penalty::trouble;
				b.penalty_of = std::string(w[2]);
			} else if(w[0] == "settles")
				b.settles = true;
			else if(w[0] == "reviews" && w.size() > 3) {
				b.review_every = number(w[1]);
				b.review_times = number(w[2]);
				b.review_needed = number(w[3]);
			}
		}
	}
	for(size_t e = 0; e < t.eras.size(); ++e) {
		int32_t row = 1000;
		for(auto& b : t.boxes) {
			if(b.era == int32_t(e))
				row = std::min(row, b.y);
		}
		t.eras[e].first_row = row;
	}
	for(auto& l : found) {
		std::vector<int32_t> to;
		for(auto& n : l.names) {
			if(auto i = index_of(n); i >= 0)
				to.push_back(i);
		}
		auto& b = t.boxes[l.box];
		if(l.kind == 0)
			b.after = to;
		else if(l.kind == 1)
			b.any.push_back(to);
		else
			b.excludes = to;
	}
	if(!goal.empty())
		t.goal = index_of(goal);
}

void load(sys::state& state) {
	trees.clear();
	focus_decisions.assign(state.world.decision_size(), false);
	ankerl::unordered_dense::map<std::string, dcon::decision_id> decisions;
	for(uint32_t i = 0; i < state.world.decision_size(); ++i) {
		dcon::decision_id d{ dcon::decision_id::value_base_t(i) };
		auto name = state.to_string_view(state.world.decision_get_name(d));
		if(name.starts_with("foc_")) {
			focus_decisions[i] = true;
			decisions.insert_or_assign(std::string(name), d);
		}
	}
	if(decisions.empty())
		return;

	auto folder = simple_fs::open_directory(simple_fs::get_root(state.common_fs), NATIVE("focus"));
	for(auto& f : simple_fs::list_files(folder, NATIVE(".txt"))) {
		if(!simple_fs::native_to_utf8(simple_fs::get_file_name(f)).ends_with("_layout.txt"))
			continue;
		if(auto file = simple_fs::open_file(f); file) {
			auto content = simple_fs::view_contents(*file);
			tree t;
			read_layout(state, std::string_view(content.data, content.file_size), t);
			if(!t.boxes.empty())
				trees.push_back(std::move(t));
		}
	}

	ankerl::unordered_dense::map<std::string, dcon::national_flag_id> flags;
	for(size_t i = 0; i < state.national_definitions.flag_variable_names.size(); ++i) {
		dcon::national_flag_id f{ dcon::national_flag_id::value_base_t(i) };
		flags.insert_or_assign(std::string(state.to_string_view(state.national_definitions.flag_variable_names[f])), f);
	}
	ankerl::unordered_dense::map<std::string, dcon::national_event_id> events;
	for(uint32_t i = 0; i < state.world.national_event_size(); ++i) {
		dcon::national_event_id e{ dcon::national_event_id::value_base_t(i) };
		auto name = state.to_string_view(state.world.national_event_get_name(e));
		if(name.starts_with("foc_"))
			events.insert_or_assign(std::string(name), e);
	}
	auto flag = [&](std::string const& s) {
		auto it = flags.find(s);
		return it != flags.end() ? it->second : dcon::national_flag_id{};
	};
	auto decision = [&](std::string const& s) {
		auto it = decisions.find(s + "_title");
		return it != decisions.end() ? it->second : dcon::decision_id{};
	};
	for(auto& t : trees) {
		t.cancel = decision("foc_" + t.id + "_cancel");
		t.name = state.lookup_key("foc_" + t.id + "_tree");
		t.question_name = state.lookup_key(t.question);
		t.question_about = state.lookup_key(t.question + "_tt");
		for(auto& m : t.meters) {
			for(size_t i = 0; i < state.national_definitions.variable_names.size(); ++i) {
				dcon::national_variable_id v{ dcon::national_variable_id::value_base_t(i) };
				if(state.to_string_view(state.national_definitions.variable_names[v]) == m.key)
					m.variable = v;
			}
			m.name = state.lookup_key(m.key);
			m.about = state.lookup_key(m.key + "_tt");
			m.breaking = state.lookup_key(m.key + "_breaks");
			for(int32_t i = 0; i < 6; ++i)
				m.words[i] = state.lookup_key(m.key + "_" + std::to_string(i));
		}
		std::erase_if(t.meters, [](meter const& m) { return !m.variable; }); // an old scenario does not know it
		for(auto& f : t.factions) {
			for(size_t i = 0; i < state.national_definitions.variable_names.size(); ++i) {
				dcon::national_variable_id v{ dcon::national_variable_id::value_base_t(i) };
				if(state.to_string_view(state.national_definitions.variable_names[v]) == "foc_seats_" + std::string(state.to_string_view(state.world.ideology_get_name(f.ideology))))
					f.lasting = v;
			}
			f.name = state.lookup_key(f.key);
			f.about = state.lookup_key(f.key + "_tt");
		}
		for(auto& i : t.ties) {
			i.flag = flag(i.key);
			i.line = state.lookup_key(i.key + "_tt");
			i.in_short = state.lookup_key(i.key + "_line");
		}
		for(auto& a : t.actions) {
			a.decision = decision(a.key);
			a.name = state.lookup_key(a.key + "_title");
			a.about = state.lookup_key(a.key + "_desc");
		}
		std::erase_if(t.actions, [](action const& a) { return !a.decision; });
		for(auto& b : t.boxes) {
			b.start = decision(b.key);
			b.settle = decision(b.key + "_settle");
			b.unless = decision((b.penalty_of.empty() ? b.key : b.penalty_of) + "_unless");
			if(auto it = events.find(b.key + "_finish"); it != events.end())
				b.finish = it->second;
			b.run_flag = flag(b.key + "_run");
			b.done_flag = flag(b.key + "_done");
			b.settled_flag = flag(b.key + "_settled");
			b.lapsed_flag = flag(b.key + "_lapsed");
			b.missed_flag = flag(b.key + "_missed");
			b.late_flag = flag(b.key + "_late");
			b.void_flag = flag(b.key + "_void");
			b.forced_flag = flag(b.key + "_forced");
			for(auto& r : b.reveal)
				b.reveal_flags.push_back(flag(r));
			for(auto& r : b.hint)
				b.hint_flags.push_back(flag(r));
			b.name = state.lookup_key(b.key + "_title");
			b.description = state.lookup_key(b.key + "_desc");
			b.result = state.lookup_key(b.key + "_result");
			b.hint_text = state.lookup_key(b.key + "_hint");
			b.penalty_text = state.lookup_key(b.penalty_of + "_penalty");
			b.late_text = state.lookup_key(b.penalty_of + "_late_text");
			if(!state.key_is_localized(b.late_text))
				b.late_text = b.penalty_text;
			for(size_t i = 0; i < t.boxes.size(); ++i) {
				auto short_name = t.boxes[i].key.substr(std::min(t.boxes[i].key.size(), t.id.size() + 5)); // without foc_<tree>_
				if(auto k = state.lookup_key(b.key + "_desc_without_" + short_name); state.key_is_localized(k))
					b.without.emplace_back(int32_t(i), k);
			}
		}
		t.opening_name = state.lookup_key("foc_" + t.id + "_opening_title");
		t.opening_text = state.lookup_key("foc_" + t.id + "_opening");
		t.opening_button = state.lookup_key("foc_" + t.id + "_opening_button");
	}
	// a layout without its rules, as after an update with an old scenario, is no tree
	std::erase_if(trees, [](tree const& t) { return std::none_of(t.boxes.begin(), t.boxes.end(), [](box const& b) { return bool(b.start) && bool(b.run_flag); }); });
}

bool is_focus(sys::state& state, dcon::decision_id d) {
	return size_t(d.index()) < focus_decisions.size() && focus_decisions[d.index()];
}

static bool has(sys::state& state, dcon::nation_id n, dcon::national_flag_id f) {
	return f && state.world.nation_get_flag_variables(n, f);
}
dcon::text_key description_of(sys::state& state, dcon::nation_id n, tree const& t, int32_t index) {
	for(auto& [other, text] : t.boxes[index].without) {
		if(!is_done(state, n, t.boxes[other]))
			return text;
	}
	return t.boxes[index].description;
}
static bool allowed(sys::state& state, dcon::nation_id n, dcon::decision_id d) {
	if(!d)
		return false;
	auto potential = state.world.decision_get_potential(d);
	if(potential && !trigger::evaluate(state, potential, trigger::to_generic(n), trigger::to_generic(n), 0))
		return false;
	auto allow = state.world.decision_get_allow(d);
	return !allow || trigger::evaluate(state, allow, trigger::to_generic(n), trigger::to_generic(n), 0);
}

int32_t value_of(sys::state& state, dcon::nation_id n, meter const& m) {
	return std::clamp(int32_t(std::lround(state.world.nation_get_variables(n, m.variable))) + m.start, 0, m.breaks);
}
float share_of(sys::state& state, dcon::nation_id n, faction const& f) {
	if(!f.outside)
		return state.world.nation_get_upper_house(n, f.ideology);
	return 100.0f * state.world.nation_get_demographics(n, demographics::to_key(state, f.ideology)) / std::max(1.0f, state.world.nation_get_demographics(n, demographics::total));
}
static tree const* council_of(sys::state& state, dcon::nation_id n) {
	auto t = tree_of(state, n);
	return t && !t->factions.empty() ? t : nullptr;
}
faction const* faction_of(sys::state& state, dcon::nation_id n, dcon::ideology_id i) {
	if(auto t = council_of(state, n); t) {
		for(auto& f : t->factions) {
			if(f.ideology == i && !f.outside)
				return &f;
		}
	}
	return nullptr;
}
tie const* tie_of(sys::state& state, dcon::nation_id n, dcon::decision_id d) {
	if(auto t = council_of(state, n); t) {
		for(auto& i : t->ties) {
			if(std::find(i.decisions.begin(), i.decisions.end(), d) != i.decisions.end())
				return &i;
		}
	}
	return nullptr;
}
int32_t level_of(meter const& m, int32_t value) {
	return value >= m.breaks ? 5 : std::clamp(value * 5 / m.breaks, 0, 4);
}

bool is_done(sys::state& state, dcon::nation_id n, box const& b) {
	return has(state, n, b.done_flag);
}

int32_t running(sys::state& state, dcon::nation_id n, tree const& t) {
	for(size_t i = 0; i < t.boxes.size(); ++i) {
		if(has(state, n, t.boxes[i].run_flag))
			return int32_t(i);
	}
	return -1;
}

static tree const* find_tree(sys::state& state, dcon::nation_id n) {
	for(auto& t : trees) {
		for(auto& b : t.boxes) { // a tree is ours if any of its boxes is still open to us, or was ours
			if(is_done(state, n, b) || has(state, n, b.run_flag))
				return &t;
			if(auto p = b.start ? state.world.decision_get_potential(b.start) : dcon::trigger_key{}; p && trigger::evaluate(state, p, trigger::to_generic(n), trigger::to_generic(n), 0))
				return &t;
		}
	}
	return nullptr;
}
tree const* tree_of(sys::state& state, dcon::nation_id n) {
	if(!n || trees.empty())
		return nullptr;
	// Every line of a tooltip asks for it, and for a country without a tree that means every box. Only an answer "none" is kept, for a day
	static thread_local dcon::nation_id none_for;
	static thread_local sys::date none_on;
	static thread_local uint32_t none_in = 0;
	if(none_for == n && none_on == state.current_date && none_in == games_loaded.load())
		return nullptr;
	auto t = find_tree(state, n);
	if(!t) {
		none_for = n;
		none_on = state.current_date;
		none_in = games_loaded.load();
	}
	return t;
}

static bool no_longer_counts(sys::state& state, dcon::nation_id n, box const& b) {
	if(has(state, n, b.void_flag))
		return true;
	auto k = b.unless ? state.world.decision_get_potential(b.unless) : dcon::trigger_key{};
	return k && trigger::evaluate(state, k, trigger::to_generic(n), trigger::to_generic(n), 0);
}

status status_of(sys::state& state, dcon::nation_id n, tree const& t, int32_t index) {
	auto& b = t.boxes[index];
	if(has(state, n, b.settled_flag))
		return status::settled;
	if(is_done(state, n, b))
		return status::done;
	if(has(state, n, b.run_flag))
		return status::running;
	auto all = [&](std::vector<dcon::national_flag_id> const& v) { return std::all_of(v.begin(), v.end(), [&](dcon::national_flag_id f) { return has(state, n, f); }); };
	if(!b.reveal_flags.empty() && !all(b.reveal_flags))
		return !b.hint_flags.empty() && all(b.hint_flags) ? status::hinted : status::hidden;
	for(auto e : b.excludes) {
		if(is_done(state, n, t.boxes[e]))
			return status::closed;
	}
	if(has(state, n, b.missed_flag))
		return status::missed;
	bool rival_runs = std::any_of(b.excludes.begin(), b.excludes.end(), [&](int32_t e) { return has(state, n, t.boxes[e].run_flag); });
	if(b.closes && state.current_date > b.closes)
		return !rival_runs && b.kind != penalty::none && !no_longer_counts(state, n, b) ? status::missed : status::expired;
	bool ready = std::all_of(b.after.begin(), b.after.end(), [&](int32_t i) { return is_done(state, n, t.boxes[i]); });
	for(auto& g : b.any)
		ready = ready && std::any_of(g.begin(), g.end(), [&](int32_t i) { return is_done(state, n, t.boxes[i]); });
	if(!ready)
		return status::locked;
	if(b.opens && state.current_date < b.opens)
		return status::early;
	return allowed(state, n, b.start) || allowed(state, n, b.settle) ? status::available : status::waiting;
}

bool any_available(sys::state& state, dcon::nation_id n, tree const& t) {
	for(size_t i = 0; i < t.boxes.size(); ++i) {
		if(status_of(state, n, t, int32_t(i)) == status::available)
			return true;
	}
	return false;
}

int32_t era_now(sys::state& state, tree const& t) {
	int32_t now = -1;
	for(size_t i = 0; i < t.eras.size(); ++i) {
		if(state.current_date >= t.eras[i].from)
			now = int32_t(i);
	}
	return now;
}

std::vector<timing> timings(sys::state& state, dcon::nation_id n, tree const& t, std::vector<status> const& states, int32_t busy_for) {
	std::vector<timing> r(t.boxes.size());
	auto to_do = [&](size_t i) {
		auto s = states[i];
		return s == status::locked || s == status::waiting || s == status::available || s == status::early;
	};
	auto over = [&](int32_t i) { return states[i] == status::closed || states[i] == status::expired || states[i] == status::missed; };
	for(size_t i = 0; i < t.boxes.size(); ++i) {
		auto& b = t.boxes[i];
		bool no_way = std::any_of(b.after.begin(), b.after.end(), over) || std::any_of(b.any.begin(), b.any.end(), [&](std::vector<int32_t> const& g) { return std::all_of(g.begin(), g.end(), over); });
		bool rival_runs = std::any_of(b.excludes.begin(), b.excludes.end(), [&](int32_t e) { return states[e] == status::running; });
		if(no_way || rival_runs) // nothing the player could do about it any more, or he is doing it
			continue;
		if(to_do(i) && b.kind != penalty::none && b.closes && !no_longer_counts(state, n, b))
			r[i] = timing{ int32_t(b.closes.value) - b.days - int32_t(state.current_date.value), int32_t(i) };
	}
	// from the last rows to the first ones: what comes first has to leave time for what follows
	std::vector<int32_t> order(t.boxes.size());
	for(size_t i = 0; i < order.size(); ++i)
		order[i] = int32_t(i);
	std::stable_sort(order.begin(), order.end(), [&](int32_t a, int32_t b) { return t.boxes[a].y > t.boxes[b].y; });
	for(int32_t round = 0; round < 3; ++round) { // links along a row or upwards are rare
		for(auto i : order) {
			if(r[i].days == no_hurry)
				continue;
			auto pass_on = [&](int32_t to) {
				auto days = r[i].days - t.boxes[to].days;
				if(to_do(to) && days < r[to].days)
					r[to] = timing{ days, r[i].because_of };
			};
			for(auto p : t.boxes[i].after)
				pass_on(p);
			for(auto& g : t.boxes[i].any) {
				if(std::none_of(g.begin(), g.end(), [&](int32_t p) { return is_done(state, n, t.boxes[p]) || states[p] == status::running; })) {
					for(auto p : g)
						pass_on(p);
				}
			}
		}
	}
	// One runs at a time, so they also have to leave time for each other: from the latest day back to the earliest
	std::vector<int32_t> hurried;
	for(size_t i = 0; i < r.size(); ++i) {
		if(r[i].days != no_hurry)
			hurried.push_back(int32_t(i));
	}
	auto done_by = [&](int32_t i) { return r[i].days + t.boxes[i].days; };
	std::stable_sort(hurried.begin(), hurried.end(), [&](int32_t a, int32_t b) { return done_by(a) > done_by(b); });
	int32_t next = no_hurry;
	std::vector<int32_t> counted;
	for(auto i : hurried) {
		auto& b = t.boxes[i];
		auto rival = std::find_if(counted.begin(), counted.end(), [&](int32_t c) { return std::find(b.excludes.begin(), b.excludes.end(), c) != b.excludes.end(); });
		if(rival != counted.end()) { // only one of them will be done
			r[i].days = r[*rival].days;
			continue;
		}
		counted.push_back(i);
		auto begin = std::min(next, done_by(i)) - b.days;
		if(b.opens)
			begin = std::max(begin, int32_t(b.opens.value) - int32_t(state.current_date.value));
		r[i].days = next = std::min(begin, r[i].days);
	}
	for(auto i : hurried) {
		if(r[i].days < busy_for) // what runs now ends too late for it
			r[i].days = -1;
	}
	return r;
}

sys::date finish_date(sys::state& state, dcon::nation_id n, box const& b) {
	static sys::date last;
	static dcon::national_event_id last_event;
	static dcon::nation_id last_nation;
	static uint32_t last_load = 0;
	std::unique_lock lock(state.ugly_ui_game_interaction_hack, std::try_to_lock);
	if(lock.owns_lock()) {
		sys::date found;
		for(auto& e : state.future_n_event) {
			if(e.e == b.finish && e.n == n && (!found || e.date > found))
				found = e.date;
		}
		last = found;
		last_event = b.finish;
		last_nation = n;
		last_load = games_loaded.load();
		return found;
	}
	return last_event == b.finish && last_nation == n && last_load == games_loaded.load() ? last : sys::date{};
}

} // namespace focus_tree
