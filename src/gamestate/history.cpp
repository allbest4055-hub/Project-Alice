#include "history.hpp"
#include "demographics.hpp"
#include "focus_tree.hpp"
#include "nations.hpp"
#include "system_state.hpp"
#include "text.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace history {

namespace {

constexpr size_t days_kept = 366;
constexpr size_t months_kept = 2400;
constexpr size_t countries_kept = 8;
constexpr size_t marks_kept = 1000;
constexpr uint32_t format = 1;

struct series {
	std::string key;
	std::vector<point> days;
	std::vector<point> months;
};
struct country {
	uint32_t tag = 0; // of the national identity: the country may vanish and come back as another entry
	uint16_t begins = 0;
	std::vector<series> all;
	std::vector<mark> marks;
};
std::mutex lock; // written by the game, read by the interface
std::vector<country> countries;

// what marks are made from: compared with the day before, never saved
struct yesterday {
	uint32_t load = 0xffffffff;
	uint32_t seed = 0;
	dcon::nation_id nation;
	uint16_t day = 0;
	dcon::government_type_id government;
	dcon::political_party_id party;
	std::vector<dcon::issue_option_id> options;
	std::vector<bool> projects;
} before;

uint32_t tag_of(sys::state& state, dcon::nation_id n) {
	auto i = state.world.nation_get_identity_from_identity_holder(n);
	return i ? state.world.national_identity_get_identifying_int(i) : 0;
}
country* find_country(uint32_t tag) {
	for(auto& c : countries) {
		if(c.tag == tag)
			return &c;
	}
	return nullptr;
}
series* find_series(country& c, std::string_view key) {
	for(auto& s : c.all) {
		if(s.key == key)
			return &s;
	}
	return nullptr;
}
int32_t month_of(sys::state const& state, uint16_t day) {
	sys::date d;
	d.value = day;
	auto ymd = d.to_ymd(state.start_date);
	return ymd.year * 12 + int32_t(ymd.month);
}

std::vector<mark> what_happened(sys::state& state, dcon::nation_id n) {
	yesterday now;
	now.load = focus_tree::games_loaded.load();
	now.seed = state.game_seed;
	now.nation = n;
	now.day = state.current_date.value;
	now.government = state.world.nation_get_government_type(n);
	now.party = state.world.nation_get_ruling_party(n);
	state.world.for_each_issue([&](dcon::issue_id i) { now.options.push_back(state.world.nation_get_issues(n, i)); });
	auto tree = focus_tree::tree_of(state, n);
	if(tree) {
		for(auto& b : tree->boxes)
			now.projects.push_back(focus_tree::is_done(state, n, b));
	}
	std::vector<mark> r;
	bool same_game = before.load == now.load && before.seed == now.seed && before.nation == n && before.day < now.day && now.day - before.day < 32;
	if(same_game) {
		auto add = [&](mark_kind k, dcon::text_key name) {
			r.push_back(mark{ now.day, k, text::produce_simple_string(state, name) });
		};
		if(now.government != before.government && now.government)
			add(mark_kind::government, state.world.government_type_get_name(now.government));
		if(now.party != before.party && now.party)
			add(mark_kind::party, state.world.political_party_get_name(now.party));
		for(size_t i = 0; i < now.options.size() && i < before.options.size(); ++i) {
			if(now.options[i] != before.options[i] && now.options[i])
				add(mark_kind::reform, state.world.issue_option_get_name(now.options[i]));
		}
		for(size_t i = 0; i < now.projects.size() && now.projects.size() == before.projects.size(); ++i) {
			if(now.projects[i] && !before.projects[i])
				add(mark_kind::project, tree->boxes[i].name);
		}
	}
	before = std::move(now);
	return r;
}

// the last point of a month stays when the month is over
void add_point(sys::state const& state, series& s, point p) {
	if(!s.days.empty()) {
		auto last = s.days.back();
		if(last.day >= p.day)
			return; // this day is written already
		if(month_of(state, last.day) != month_of(state, p.day) && (s.months.empty() || s.months.back().day < last.day)) {
			s.months.push_back(last);
			if(s.months.size() > months_kept)
				s.months.erase(s.months.begin());
		}
	}
	s.days.push_back(p);
	auto old = std::find_if(s.days.begin(), s.days.end(), [&](point const& o) { return int32_t(p.day) - int32_t(o.day) < int32_t(days_kept); });
	s.days.erase(s.days.begin(), old);
}

float treasury(sys::state& state, dcon::nation_id n, dcon::ideology_id) {
	return nations::get_treasury(state, n);
}
float population(sys::state& state, dcon::nation_id n, dcon::ideology_id) {
	return state.world.nation_get_demographics(n, demographics::total);
}
float prestige(sys::state& state, dcon::nation_id n, dcon::ideology_id) {
	return nations::prestige_score(state, n);
}
float literacy(sys::state& state, dcon::nation_id n, dcon::ideology_id) {
	return 100.0f * state.world.nation_get_demographics(n, demographics::literacy) / std::max(1.0f, state.world.nation_get_demographics(n, demographics::total));
}
float council(sys::state& state, dcon::nation_id n, dcon::ideology_id i) {
	return state.world.nation_get_upper_house(n, i);
}

} // namespace

bool view::gap_after(size_t i) const {
	if(i + 1 >= points.size())
		return false;
	return int32_t(points[i + 1].day) - int32_t(points[i].day) > (monthly ? 31 : 1);
}

std::vector<metric> list_metrics(sys::state& state) {
	std::vector<metric> r;
	auto add = [&](std::string key, unit kind, auto* read) {
		r.push_back(metric{ key, kind, state.lookup_key("alice_history_" + key), state.lookup_key("alice_history_" + key + "_about"), dcon::ideology_id{}, read });
	};
	add("treasury", unit::money, &treasury);
	add("population", unit::whole, &population);
	add("literacy", unit::percent, &literacy);
	add("prestige", unit::whole, &prestige);
	for(auto i : state.world.in_ideology) { // those that do not exist yet have no seats, but may get some
		r.push_back(metric{ "council:" + std::string(state.to_string_view(i.get_name())), unit::percent, i.get_name(), state.lookup_key("alice_history_council_about"), i, &council });
	}
	return r;
}
std::optional<metric> find_metric(sys::state& state, std::string_view key) {
	for(auto& m : list_metrics(state)) {
		if(m.key == key)
			return m;
	}
	return {};
}
float value_now(sys::state& state, dcon::nation_id n, metric const& m) {
	return m.read(state, n, m.ideology);
}

void record_day(sys::state& state) {
	auto n = state.local_player_nation;
	if(!n || state.world.nation_get_owned_province_count(n) == 0)
		return;
	auto today = state.current_date.value;
	if(before.day == today && before.nation == n && before.seed == state.game_seed && before.load == focus_tree::games_loaded.load())
		return;
	auto tag = tag_of(state, n);
	if(!tag)
		return;
	auto happened = what_happened(state, n);
	auto metrics = list_metrics(state);
	std::lock_guard guard{ lock };
	auto c = find_country(tag);
	if(!c) {
		if(countries.size() >= countries_kept)
			countries.erase(countries.begin());
		countries.push_back(country{});
		c = &countries.back();
		c->tag = tag;
		c->begins = today;
	}
	c->marks.insert(c->marks.end(), happened.begin(), happened.end());
	if(c->marks.size() > marks_kept)
		c->marks.erase(c->marks.begin(), c->marks.end() - marks_kept);
	for(auto& m : metrics) {
		auto v = value_now(state, n, m);
		if(!std::isfinite(v))
			continue; // better a gap than a lie
		auto s = find_series(*c, m.key);
		if(!s) {
			c->all.push_back(series{ m.key, {}, {} });
			s = &c->all.back();
		}
		add_point(state, *s, point{ today, v });
	}
}

view look(sys::state& state, dcon::nation_id n, std::string_view key, span sp) {
	view r;
	std::lock_guard guard{ lock };
	auto c = find_country(tag_of(state, n));
	auto s = c ? find_series(*c, key) : nullptr;
	if(!s || s->days.empty())
		return r;
	r.begins = c->begins;
	auto last = int32_t(s->days.back().day);
	auto from = sp == span::month ? last - 30 : sp == span::year ? last - 365 : sp == span::five_years ? last - 5 * 365 - 1 : 0;
	bool days_reach = s->months.empty() || int32_t(s->days.front().day) <= std::max(from, int32_t(c->begins));
	r.monthly = (sp == span::five_years || sp == span::campaign) && !days_reach;
	if(r.monthly) {
		for(auto& p : s->months) {
			if(int32_t(p.day) >= from)
				r.points.push_back(p);
		}
		if(r.points.empty() || r.points.back().day < s->days.back().day)
			r.points.push_back(s->days.back());
	} else {
		for(auto& p : s->days) {
			if(int32_t(p.day) >= from)
				r.points.push_back(p);
		}
	}
	for(auto& m : c->marks) {
		if(!r.points.empty() && m.day >= r.points.front().day && m.day <= r.points.back().day)
			r.marks.push_back(m);
	}
	return r;
}

std::optional<point> last_change(sys::state& state, dcon::nation_id n, std::string_view key, float* was) {
	std::lock_guard guard{ lock };
	auto c = find_country(tag_of(state, n));
	auto s = c ? find_series(*c, key) : nullptr;
	if(!s)
		return {};
	for(size_t i = s->days.size(); i-- > 1;) {
		if(s->days[i].day - s->days[i - 1].day == 1 && s->days[i].value != s->days[i - 1].value) {
			if(was)
				*was = s->days[i - 1].value;
			return s->days[i];
		}
	}
	return {};
}

namespace {
template<typename T>
void put(std::vector<uint8_t>& to, T const& v) {
	auto p = reinterpret_cast<uint8_t const*>(&v);
	to.insert(to.end(), p, p + sizeof(T));
}
void put(std::vector<uint8_t>& to, std::string const& s) {
	auto n = uint16_t(std::min<size_t>(s.size(), 400));
	put(to, n);
	to.insert(to.end(), s.begin(), s.begin() + n);
}
void put(std::vector<uint8_t>& to, std::vector<point> const& v) {
	put(to, uint32_t(v.size()));
	for(auto& p : v) {
		put(to, p.day);
		put(to, p.value);
	}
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
	std::string words() {
		auto n = get<uint16_t>();
		if(size_t(end - at) < n) {
			good = false;
			return {};
		}
		std::string s(reinterpret_cast<char const*>(at), n);
		at += n;
		return s;
	}
	std::vector<point> points(size_t most) {
		auto n = get<uint32_t>();
		std::vector<point> r;
		if(n > most || size_t(end - at) < size_t(n) * 6) {
			good = false;
			return r;
		}
		for(uint32_t i = 0; i < n; ++i) {
			auto d = get<uint16_t>();
			auto v = get<float>();
			if(!std::isfinite(v) || (!r.empty() && r.back().day >= d))
				good = false;
			r.push_back(point{ d, v });
		}
		return r;
	}
};
std::vector<uint8_t> pack() {
	std::vector<uint8_t> r;
	std::lock_guard guard{ lock };
	if(countries.empty())
		return r;
	put(r, format);
	put(r, uint32_t(countries.size()));
	for(auto& c : countries) {
		put(r, c.tag);
		put(r, c.begins);
		put(r, uint32_t(c.all.size()));
		for(auto& s : c.all) {
			put(r, s.key);
			put(r, s.days);
			put(r, s.months);
		}
		put(r, uint32_t(c.marks.size()));
		for(auto& m : c.marks) {
			put(r, m.day);
			put(r, uint8_t(m.kind));
			put(r, m.words);
		}
	}
	return r;
}
} // namespace

size_t size_in_save() {
	return pack().size();
}
uint8_t* write(uint8_t* to) {
	auto p = pack();
	std::copy(p.begin(), p.end(), to);
	return to + p.size();
}
void forget() {
	std::lock_guard guard{ lock };
	countries.clear();
}
bool read(uint8_t const* from, uint8_t const* end) {
	reader in{ from, end };
	std::vector<country> found;
	if(in.get<uint32_t>() != format)
		return false;
	auto n = in.get<uint32_t>();
	if(n > countries_kept)
		return false;
	for(uint32_t i = 0; i < n && in.good; ++i) {
		country c;
		c.tag = in.get<uint32_t>();
		c.begins = in.get<uint16_t>();
		auto how_many = in.get<uint32_t>();
		for(uint32_t k = 0; k < how_many && in.good; ++k) {
			series s;
			s.key = in.words();
			s.days = in.points(days_kept);
			s.months = in.points(months_kept);
			c.all.push_back(std::move(s));
		}
		auto marks = in.get<uint32_t>();
		for(uint32_t k = 0; k < marks && in.good; ++k) {
			mark m;
			m.day = in.get<uint16_t>();
			m.kind = mark_kind(in.get<uint8_t>());
			m.words = in.words();
			c.marks.push_back(std::move(m));
		}
		found.push_back(std::move(c));
	}
	if(!in.good)
		return false;
	std::lock_guard guard{ lock };
	countries = std::move(found);
	return true;
}
size_t points_kept() {
	std::lock_guard guard{ lock };
	size_t r = 0;
	for(auto& c : countries) {
		for(auto& s : c.all)
			r += s.days.size() + s.months.size();
	}
	return r;
}

} // namespace history
