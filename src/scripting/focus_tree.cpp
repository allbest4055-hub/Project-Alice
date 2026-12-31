#include "focus_tree.hpp"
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

static void read_layout(std::string_view content, tree& t) {
	std::vector<std::pair<size_t, std::vector<std::vector<std::string>>>> links; // names are known only at the end
	auto index_of = [&](std::string_view key) {
		for(size_t i = 0; i < t.boxes.size(); ++i) {
			if(t.boxes[i].key == key)
				return int32_t(i);
		}
		return -1;
	};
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
		if(w[0] == "tree" && w.size() > 1) {
			t.id = std::string(w[1]);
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
			else if(w[0] == "settles")
				b.settles = true;
			else if(w[0] == "reviews" && w.size() > 3) {
				b.review_every = number(w[1]);
				b.review_times = number(w[2]);
				b.review_needed = number(w[3]);
			}
		}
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
			read_layout(std::string_view(content.data, content.file_size), t);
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
		for(auto& b : t.boxes) {
			b.start = decision(b.key);
			b.settle = decision(b.key + "_settle");
			if(auto it = events.find(b.key + "_finish"); it != events.end())
				b.finish = it->second;
			b.run_flag = flag(b.key + "_run");
			b.done_flag = flag(b.key + "_done");
			b.settled_flag = flag(b.key + "_settled");
			b.lapsed_flag = flag(b.key + "_lapsed");
			for(auto& r : b.reveal)
				b.reveal_flags.push_back(flag(r));
			for(auto& r : b.hint)
				b.hint_flags.push_back(flag(r));
			b.name = state.lookup_key(b.key + "_title");
			b.description = state.lookup_key(b.key + "_desc");
			b.result = state.lookup_key(b.key + "_result");
			b.hint_text = state.lookup_key(b.key + "_hint");
		}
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
static bool allowed(sys::state& state, dcon::nation_id n, dcon::decision_id d) {
	if(!d)
		return false;
	auto potential = state.world.decision_get_potential(d);
	if(potential && !trigger::evaluate(state, potential, trigger::to_generic(n), trigger::to_generic(n), 0))
		return false;
	auto allow = state.world.decision_get_allow(d);
	return !allow || trigger::evaluate(state, allow, trigger::to_generic(n), trigger::to_generic(n), 0);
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

tree const* tree_of(sys::state& state, dcon::nation_id n) {
	if(!n)
		return nullptr;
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
	bool ready = std::all_of(b.after.begin(), b.after.end(), [&](int32_t i) { return is_done(state, n, t.boxes[i]); });
	for(auto& g : b.any)
		ready = ready && std::any_of(g.begin(), g.end(), [&](int32_t i) { return is_done(state, n, t.boxes[i]); });
	if(!ready)
		return status::locked;
	return allowed(state, n, b.start) || allowed(state, n, b.settle) ? status::available : status::waiting;
}

bool any_available(sys::state& state, dcon::nation_id n, tree const& t) {
	for(size_t i = 0; i < t.boxes.size(); ++i) {
		if(status_of(state, n, t, int32_t(i)) == status::available)
			return true;
	}
	return false;
}

sys::date finish_date(sys::state& state, dcon::nation_id n, box const& b) {
	static sys::date last;
	static dcon::national_event_id last_event;
	std::unique_lock lock(state.ugly_ui_game_interaction_hack, std::try_to_lock);
	if(lock.owns_lock()) {
		sys::date found;
		for(auto& e : state.future_n_event) {
			if(e.e == b.finish && e.n == n && (!found || e.date > found))
				found = e.date;
		}
		last = found;
		last_event = b.finish;
		return found;
	}
	return last_event == b.finish ? last : sys::date{};
}

} // namespace focus_tree
