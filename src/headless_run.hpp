#pragma once
// -headless -years N: runs N game years with no speed cap, prints seconds per game year, and with -dump DIR
// writes monthly CSVs (nations.csv, prices.csv, provinces.csv) on the 1st of each month.
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <unordered_map>

#include "explain.hpp"
#include "history.hpp"
#include "commands.hpp"
#include "construction.hpp"
#include "economy.hpp"
#include "economy_templates.hpp"
#include "price.hpp"
#include "national_budget.hpp"
#include "economy_stats.hpp"
#include "demographics.hpp"
#include "effects.hpp"
#include "events.hpp"
#include "ai.hpp"
#include "demographics_templates.hpp"
#include "province.hpp"
#include "fronts.hpp"
#include "focus_tree.hpp"
#include "fleets.hpp"
#include "gui_battle_bubbles.hpp"
#include "military.hpp"
#include "nations.hpp"

namespace headless {

inline std::string ymd_str(sys::year_month_day d) {
	char buf[16];
	snprintf(buf, sizeof(buf), "%04d-%02d-%02d", d.year, int(d.month), int(d.day));
	return std::string(buf);
}
inline std::string ymd_of(sys::state& state) {
	return ymd_str(state.current_date.to_ymd(state.start_date));
}

inline std::string tag_of(sys::state& state, dcon::nation_id n) {
	if(!n)
		return "";
	return nations::int_to_tag(
			state.world.national_identity_get_identifying_int(state.world.nation_get_identity_from_identity_holder(n)));
}

// -watch TAG PREFIX: with -headless -years, reports once a month when a country flag starting with PREFIX is set or cleared, and the
// government of that country when it changes
struct flag_watch {
	std::string tag;
	std::string prefix;
	std::vector<std::string> known;
	std::string government;

	void check(sys::state& state) {
		if(tag.empty())
			return;
		state.world.for_each_nation([&](dcon::nation_id n) {
			if(tag_of(state, n) != tag || state.world.nation_get_owned_province_count(n) == 0)
				return;
			std::vector<std::string> now;
			for(uint32_t i = 0; i < state.national_definitions.num_allocated_national_flags; ++i) {
				dcon::national_flag_id f{ dcon::national_flag_id::value_base_t(i) };
				if(!state.world.nation_get_flag_variables(n, f))
					continue;
				auto name = std::string(state.to_string_view(state.national_definitions.flag_variable_names[f]));
				if(name.starts_with(prefix))
					now.push_back(name);
			}
			for(auto& f : now) {
				if(std::find(known.begin(), known.end(), f) == known.end())
					printf("%s +%s\n", ymd_of(state).c_str(), f.c_str());
			}
			for(auto& f : known) {
				if(std::find(now.begin(), now.end(), f) == now.end())
					printf("%s -%s\n", ymd_of(state).c_str(), f.c_str());
			}
			known = now;
			auto gov = text::produce_simple_string(state, state.world.government_type_get_name(state.world.nation_get_government_type(n)));
			auto party = text::produce_simple_string(state, state.world.political_party_get_name(state.world.nation_get_ruling_party(n)));
			if(gov + " / " + party != government) {
				government = gov + " / " + party;
				printf("%s GOV %s\n", ymd_of(state).c_str(), government.c_str());
			}
		});
	}
};
inline flag_watch watch;

// -forecast: with -headless -years, compares the chance that the battle bubbles show on the third day of a land battle with its outcome
struct battle_forecast {
	struct entry {
		ui::battle_outlook seen;
		sys::date start;
		std::vector<dcon::army_id> attackers;
		std::vector<dcon::army_id> defenders;
	};
	bool on = false;
	std::vector<entry> running;
	int32_t battles[10] = {};
	int32_t won[10] = {};
	int32_t unclear = 0;

	void check(sys::state& state) {
		if(!on)
			return;
		for(size_t i = running.size(); i-- > 0;) {
			auto& e = running[i];
			if(ui::still_fought(state, e.seen) && ui::battle_start(state, e.seen) == e.start)
				continue;
			auto holds = [&](std::vector<dcon::army_id> const& armies) {
				return std::any_of(armies.begin(), armies.end(), [&](dcon::army_id a) {
					return state.world.army_is_valid(a) && !state.world.army_get_is_retreating(a) && state.world.army_get_location_from_army_location(a) == e.seen.place;
				});
			};
			bool attacker = holds(e.attackers), defender = holds(e.defenders);
			if(attacker == defender) {
				++unclear;
			} else {
				auto group = std::clamp(int32_t(e.seen.attacker_chance * 10.0f), 0, 9);
				++battles[group];
				won[group] += attacker ? 1 : 0;
			}
			running.erase(running.begin() + i);
		}
		for(auto b : state.world.in_land_battle) {
			if(state.current_date.value - b.get_start_date().value != 2)
				continue;
			entry e{ ui::assess_battle(state, b.id), b.get_start_date(), {}, {} };
			for(auto par : b.get_army_battle_participation())
				(military::is_attacker_in_battle(state, par.get_army()) ? e.attackers : e.defenders).push_back(par.get_army());
			running.push_back(std::move(e));
		}
	}
	void report() const {
		if(!on)
			return;
		for(int32_t i = 0; i < 10; ++i)
			printf("FORECAST %d-%d%%: %d battles, attacker won %.0f%%\n", i * 10, i * 10 + 10, battles[i], battles[i] > 0 ? 100.0 * won[i] / battles[i] : 0.0);
		printf("FORECAST unclear=%d\n", unclear);
	}
};
inline battle_forecast forecast;

inline void dump_month(sys::state& state, FILE* nations_csv, FILE* prices_csv, FILE* provinces_csv, std::string const& date) {
	// province index is Alice's own (land provinces first), not the Vic2 definition.csv number
	for(int32_t i = 0; i < state.province_definitions.first_sea_province.index(); ++i) {
		dcon::province_id p{dcon::province_id::value_base_t(i)};
		fprintf(provinces_csv, "%s,%d,%s,%s,%.6g\n", date.c_str(), i,
				tag_of(state, state.world.province_get_nation_from_province_ownership(p)).c_str(),
				tag_of(state, state.world.province_get_nation_from_province_control(p)).c_str(),
				state.world.province_get_demographics(p, demographics::total));
	}
	state.world.for_each_nation([&](dcon::nation_id n) {
		if(state.world.nation_get_owned_province_count(n) == 0)
			return;
		fprintf(nations_csv, "%s,%s,%.6g,%.6g,%.6g,%d,%d,%d,%.6g,%.6g,%d,%.6g,%.6g\n", date.c_str(), tag_of(state, n).c_str(),
				state.world.nation_get_prestige(n), float(state.world.nation_get_industrial_score(n)),
				float(state.world.nation_get_military_score(n)), int(state.world.nation_get_rank(n)),
				int(state.world.nation_get_is_great_power(n)), int(state.world.nation_get_is_civilized(n)),
				state.world.nation_get_treasury(n), state.world.nation_get_demographics(n, demographics::total),
				int(state.world.nation_get_owned_province_count(n)), state.world.nation_get_infamy(n),
				state.world.nation_get_war_exhaustion(n));
	});
	state.world.for_each_commodity([&](dcon::commodity_id c) {
		if(c == economy::money)
			return;
		float supply = 0.f;
		state.world.for_each_market([&](dcon::market_id m) { supply += state.world.market_get_supply(m, c); });
		// price = supply-weighted mean over the per-state markets; median_price = median over markets
		fprintf(prices_csv, "%s,%s,%.6g,%.6g,%.6g\n", date.c_str(),
				text::produce_simple_string(state, state.world.commodity_get_name(c)).c_str(), economy::price_slow(state, c),
				economy::median_price_slow(state, c), supply);
	});
}

inline void run(sys::state& state, int years, std::string const& dump_dir) {
	using clock = std::chrono::steady_clock;
	FILE* nations_csv = nullptr;
	FILE* prices_csv = nullptr;
	FILE* provinces_csv = nullptr;
	if(!dump_dir.empty()) {
		std::filesystem::create_directories(dump_dir);
		nations_csv = fopen((dump_dir + "/nations.csv").c_str(), "w");
		prices_csv = fopen((dump_dir + "/prices.csv").c_str(), "w");
		provinces_csv = fopen((dump_dir + "/provinces.csv").c_str(), "w");
		fprintf(provinces_csv, "date,province,owner,controller,population\n");
		fprintf(nations_csv, "date,tag,prestige,industrial_score,military_score,rank,is_gp,is_civilized,treasury,population,provinces,infamy,war_exhaustion\n");
		fprintf(prices_csv, "date,good,price,median_price,world_supply\n");
	}

	auto start = state.current_date.to_ymd(state.start_date);
	int const end_year = start.year + years;
	int year = start.year;
	printf("HEADLESS start=%s years=%d seed=%u pops=%u\n", ymd_str(start).c_str(), years, state.game_seed, state.world.pop_size());
	fflush(stdout);
	if(nations_csv)
		dump_month(state, nations_csv, prices_csv, provinces_csv, ymd_str(start));

	state.user_settings.autosaves = sys::autosave_frequency::none; // parallel runs would share one autosave slot set
	auto t_start = clock::now();
	auto t_year = t_start;
	while(years > 0) {
		command::execute_pending_commands(state);
		state.single_game_tick();
		forecast.check(state);
		auto ymd = state.current_date.to_ymd(state.start_date);
		if(ymd.day == 1)
			watch.check(state);
		if(ymd.day == 1 && nations_csv) {
			dump_month(state, nations_csv, prices_csv, provinces_csv, ymd_str(ymd));
			fflush(nations_csv);
			fflush(prices_csv);
			fflush(provinces_csv);
		}
		if(ymd.year != year) {
			auto now = clock::now();
			printf("YEAR %d secs=%.3f pops=%u wars=%u\n", year, std::chrono::duration<double>(now - t_year).count(),
					state.world.pop_size(), state.world.war_size());
			fflush(stdout);
			t_year = now;
			year = ymd.year;
		}
		if(ymd.year >= end_year)
			break;
	}
	forecast.report();
	printf("TOTAL years=%d secs=%.3f\n", years, std::chrono::duration<double>(clock::now() - t_start).count());
	fflush(stdout);
	if(nations_csv) {
		fclose(nations_csv);
		fclose(prices_csv);
		fclose(provinces_csv);
	}
}

// -headless -story TAG PREFIX YEARS SEED [VICTIM]: runs only events and ai decisions, without the economy or wars, so that long event chains can be
// played through in minutes. The mood of the country (militancy, war exhaustion) is rolled anew every few years. The starting capital of VICTIM
// is handed to the country halfway through, for stories that depend on a conquest.
inline int run_story(sys::state& state, std::string const& tag, std::string const& prefix, int years, uint32_t seed, std::string const& victim) {
	watch.tag = tag;
	watch.prefix = prefix;
	state.game_seed = seed;
	dcon::nation_id us;
	dcon::province_id conquest;
	state.world.for_each_nation([&](dcon::nation_id n) {
		if(state.world.nation_get_owned_province_count(n) == 0)
			return;
		if(tag_of(state, n) == tag)
			us = n;
		if(tag_of(state, n) == victim)
			conquest = state.world.nation_get_capital(n);
	});
	std::vector<bool> seen(state.world.free_national_event_size(), false);
	uint32_t rng = seed * 2654435761u + 1u;
	auto roll = [&](uint32_t below) {
		rng = rng * 1664525u + 1013904223u;
		return (rng >> 8) % below;
	};
	int32_t next_mood = 0;
	bool at_war = false;
	auto first_year = state.current_date.to_ymd(state.start_date).year;
	for(int32_t day = 0; day < years * 365; ++day) {
		state.current_date += 1;
		if(day == next_mood) {
			next_mood = day + 365 + int32_t(roll(365 * 4));
			auto mood = float(roll(100)) / 10.0f;
			at_war = roll(4) == 0 || std::getenv("STORY_WAR") != nullptr;
			for(auto po : state.world.nation_get_province_ownership(us)) {
				for(auto pl : po.get_province().get_pop_location()) {
					pop_demographics::set_militancy(state, dcon::pop_id{ pl.get_pop().id }, mood);
					if(day > years * 365 / 2)
						pop_demographics::set_literacy(state, pl.get_pop(), 0.6f);
				}
			}
			demographics::regenerate_from_pop_data_full(state);
			state.world.nation_set_war_exhaustion(us, float(roll(30)));
			state.world.nation_set_infamy(us, 0.0f);
			state.world.nation_set_treasury(us, 1000000.0f);
			if(conquest && day > years * 365 / 2) {
				province::change_province_owner(state, conquest, us);
				conquest = dcon::province_id{};
			}
		}
		for(auto i : state.world.in_ideology) {
			if(!i.get_enabled() && i.get_activation_date() && i.get_activation_date() <= state.current_date)
				i.set_enabled(true);
		}
		state.world.nation_set_is_at_war(us, at_war); // wars never end here because nobody fights them, so peace is rolled as well
		event::update_future_events(state);
		event::update_events(state);
		ai::take_ai_decisions(state);
		watch.check(state);
		if(day % 30 == 0) {
			for(uint32_t i = 0; i < seen.size(); ++i) {
				dcon::free_national_event_id e{ dcon::free_national_event_id::value_base_t(i) };
				if(!seen[i] && state.world.free_national_event_get_has_been_triggered(e)) {
					seen[i] = true;
					printf("%s EVENT %s\n", ymd_of(state).c_str(), text::produce_simple_string(state, state.world.free_national_event_get_name(e)).c_str());
				}
			}
		}
	}
	printf("STORY END %d-%d\n", first_year, first_year + years);
	return 0;
}

// -headless -fire TAG KEYPREFIX YEAR: executes every choice of every event whose title key starts with KEYPREFIX on the country, one after another,
// runs a game day after each, and prints the resulting government. Finds choices that crash or do not do what they say.
inline int run_fire_all(sys::state& state, std::string const& tag, std::string const& key_prefix, int year) {
	watch.tag = tag;
	watch.prefix = "\x01"; // government only
	dcon::nation_id us;
	state.world.for_each_nation([&](dcon::nation_id n) {
		if(tag_of(state, n) == tag && state.world.nation_get_owned_province_count(n) > 0)
			us = n;
	});
	state.current_date += (year - state.current_date.to_ymd(state.start_date).year) * 365;
	int32_t count = 0;
	auto fire = [&](dcon::text_key name, auto const& options) {
		auto key = std::string(state.to_string_view(name));
		std::transform(key.begin(), key.end(), key.begin(), [](char ch) { return char(std::tolower(ch)); });
		if(!key.starts_with(key_prefix))
			return;
		for(uint32_t i = 0; i < options.size(); ++i) {
			if(!event::is_valid_option(options[i]))
				continue;
			printf("FIRE %s option %u\n", text::produce_simple_string(state, name).c_str(), i + 1);
			fflush(stdout);
			if(options[i].effect)
				effect::execute(state, options[i].effect, trigger::to_generic(us), trigger::to_generic(us), 0, uint32_t(state.current_date.value), i);
			for(int32_t d = 0; d < 3; ++d) {
				command::execute_pending_commands(state);
				state.single_game_tick();
			}
			watch.check(state);
			++count;
		}
	};
	state.world.for_each_free_national_event([&](dcon::free_national_event_id e) { fire(state.world.free_national_event_get_name(e), state.world.free_national_event_get_options(e)); });
	state.world.for_each_national_event([&](dcon::national_event_id e) { fire(state.world.national_event_get_name(e), state.world.national_event_get_options(e)); });
	printf("FIRED %d choices\n", count);
	return count > 0 ? 0 : 1;
}

// -headless -invasion-test ATTACKER DEFENDER DAYS [NATIVE PORT 0/1]: lands on the defender's coast and prints how it goes. Exits with 1 if nobody got ashore.
inline int run_invasion_test(sys::state& state, std::string const& attacker, std::string const& defender, int days, int capital_beach) {
	dcon::nation_id us, them;
	state.world.for_each_nation([&](dcon::nation_id n) {
		if(state.world.nation_get_owned_province_count(n) == 0)
			return;
		if(tag_of(state, n) == attacker) us = n;
		if(tag_of(state, n) == defender) them = n;
	});
	if(!us || !them) {
		printf("INVASION nation not found\n");
		return 1;
	}
	state.local_player_nation = us;
	state.world.nation_set_is_player_controlled(us, true);
	state.world.force_create_player_nation(us, state.local_player_id);
	state.user_settings.autosaves = sys::autosave_frequency::none;
	state.single_game_tick();
	dcon::cb_type_id cb;
	state.world.for_each_cb_type([&](dcon::cb_type_id t) {
		if(!cb && (state.world.cb_type_get_type_bits(t) & military::cb_flag::po_annex) != 0)
			cb = t;
	});
	military::create_war(state, us, them, cb, dcon::state_definition_id{}, dcon::national_identity_id{}, dcon::nation_id{});

	auto capital = state.world.nation_get_capital(them);
	dcon::province_id beach;
	float nearest = 1000000.0f;
	for(auto pc : state.world.nation_get_province_control(them)) {
		auto p = pc.get_province().id;
		auto d = p == capital ? 0.0f : province::direct_distance_km(state, p, capital);
		if(state.world.province_get_is_coast(p) && d < nearest) {
			nearest = d;
			beach = p;
		}
	}
	auto name = [&](dcon::province_id p) { return p ? text::produce_simple_string(state, state.world.province_get_name(p)) : std::string("nowhere"); };
	auto f = military::fronts::create_invasion(state, { beach }, {});
	if(!f) {
		printf("INVASION could not be ordered against %s\n", name(beach).c_str());
		return 1;
	}
	auto s = military::fronts::get_invasion_state(state, f);
	printf("INVASION of %s from %s: %d armies, transports %d, largest army needs %d, route of %d provinces\n", name(beach).c_str(), name(state.world.battle_front_get_anchor(f)).c_str(),
		s.armies, s.transports, s.transports_needed, int(military::fronts::invasion_route(state, f).size()));
	static constexpr char const* phases[] = { "gathering", "no ships", "awaiting ships", "ready", "boarding", "at sea", "landing", "called off" };
	bool ashore = false;
	int last_phase = -1;
	for(int d = 0; d < days; ++d) {
		if(d == 30)
			military::fronts::toggle_execute(state, f);
		if(state.world.battle_front_is_valid(f) && military::fronts::is_invasion(state, f)) {
			s = military::fronts::get_invasion_state(state, f);
			if(int(s.phase) != last_phase) {
				printf("DAY %d: %s, %d of %d in place%s\n", d, phases[int(s.phase)], s.in_place, s.armies, state.world.battle_front_get_executing(f) ? ", go" : "");
				last_phase = int(s.phase);
			}
			ashore = ashore || s.phase == military::fronts::invasion_phase::landing;
		} else if(last_phase != 99) {
			printf("DAY %d: the invasion order is complete\n", d);
			last_phase = 99;
		}
		military::fronts::update_all(state);
		command::execute_pending_commands(state);
		state.single_game_tick();
	}
	for(auto o : military::fronts::list_fronts(state)) {
		auto sum = military::fronts::summarize(state, o);
		printf("INVASION at the end: %s front with %d armies, line of %d provinces\n", military::fronts::is_invasion(state, o) ? "invasion" : "land", sum.armies, sum.line_length);
	}
	int32_t taken = 0;
	for(auto po : state.world.nation_get_province_ownership(them))
		taken += po.get_province().get_nation_from_province_control() == us ? 1 : 0;
	printf("INVASION RESULT ashore=%d beach_ours=%d provinces_taken=%d at_war=%d\n", int(ashore), int(state.world.province_get_nation_from_province_control(beach) == us), taken, int(military::are_at_war(state, us, them)));
	return ashore ? 0 : 1;
}

inline std::string describe_fronts(sys::state& state) {
	std::string r;
	state.world.for_each_battle_front([&](dcon::battle_front_id f) {
		r += tag_of(state, state.world.battle_front_get_target(f)) + " stance " + std::to_string(state.world.battle_front_get_stance(f)) + " anchor "
			+ std::to_string(state.world.battle_front_get_anchor(f).id.index()) + " executing " + std::to_string(int(state.world.battle_front_get_executing(f)))
			+ " replaces " + std::to_string(int(state.world.battle_front_get_replace_losses(f))) + " muster " + std::to_string(state.world.battle_front_get_muster(f).id.index())
			+ " wants " + std::to_string(state.world.battle_front_get_wanted_infantry(f)) + "/" + std::to_string(state.world.battle_front_get_wanted_artillery(f)) + "/" + std::to_string(state.world.battle_front_get_wanted_cavalry(f)) + " targets";
		for(auto p : state.world.battle_front_get_offensive_targets(f))
			r += " " + std::to_string(p.index());
		r += " fallback";
		for(auto p : state.world.battle_front_get_fallback_line(f))
			r += " " + std::to_string(p.index());
		r += " armies";
		for(auto m : state.world.battle_front_get_battle_front_membership(f))
			r += " " + std::to_string(m.get_army().id.index()) + ":" + std::to_string(int(m.get_army().get_planning()));
		r += "; ";
	});
	return r;
}

// after -front-test, in a new process: what the other one wrote must be there
inline int run_front_reload_test(sys::state& state) {
	bool loaded = sys::try_read_save_file(state, NATIVE("front_test.bin")).has_value();
	std::string wanted;
	if(FILE* in = fopen("/tmp/front_test.txt", "r"); in) {
		char part[4096];
		while(auto n = fread(part, 1, sizeof(part), in))
			wanted.append(part, n);
		fclose(in);
	}
	auto found = describe_fronts(state);
	bool same = loaded && !wanted.empty() && found == wanted;
	printf("FRONT RELOAD loaded=%d identical=%d\n  %s\n", int(loaded), int(same), found.c_str());
	return same ? 0 : 1;
}

// -headless -history-test TAG DAYS: every recorded point against the value the game had on that day, across months, years and a save. The save stays
// behind for -history-reload-test, which must find the same in a new process.
inline std::string history_as_text(sys::state& state, dcon::nation_id n) {
	std::string r;
	for(auto& m : history::list_metrics(state)) {
		for(auto sp : { history::span::year, history::span::campaign }) {
			auto v = history::look(state, n, m.key, sp);
			uint32_t h = 2166136261u;
			for(auto& p : v.points) {
				uint32_t bits;
				memcpy(&bits, &p.value, 4);
				h = (h ^ p.day) * 16777619u;
				h = (h ^ bits) * 16777619u;
			}
			r += m.key + " " + std::to_string(v.points.size()) + (v.monthly ? "m " : "d ") + std::to_string(h) + " marks " + std::to_string(v.marks.size()) + "; ";
		}
	}
	return r;
}
inline int run_history_test(sys::state& state, std::string const& tag, int days) {
	dcon::nation_id us;
	state.world.for_each_nation([&](dcon::nation_id n) {
		if(tag_of(state, n) == tag && state.world.nation_get_owned_province_count(n) > 0)
			us = n;
	});
	if(!us)
		return 1;
	state.local_player_nation = us;
	state.world.nation_set_is_player_controlled(us, true);
	state.world.force_create_player_nation(us, state.local_player_id);
	state.user_settings.autosaves = sys::autosave_frequency::none;
	auto all = history::list_metrics(state);
	std::vector<std::vector<history::point>> truth(all.size());
	int32_t bad = 0;
	auto check = [&](bool ok, std::string const& what) {
		printf("HISTORY %s: %s\n", ok ? "ok  " : "FAIL", what.c_str());
		bad += ok ? 0 : 1;
	};
	auto note = [&]() {
		for(size_t i = 0; i < all.size(); ++i)
			truth[i].push_back(history::point{ state.current_date.value, history::value_now(state, us, all[i]) });
	};
	history::record_day(state); // as the game's loop does before the first day
	note();
	double spent = 0.0;
	for(int d = 0; d < days; ++d) {
		command::execute_pending_commands(state);
		state.single_game_tick();
		note();
		auto before = history::points_kept();
		auto t = std::chrono::steady_clock::now();
		history::record_day(state); // again on the same day, as after a pause
		spent += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t).count();
		if(history::points_kept() != before)
			check(false, "a second call on one day adds nothing");
	}
	auto compare = [&](char const* when) {
		int32_t wrong = 0, missing = 0, twice = 0, points = 0;
		for(size_t i = 0; i < all.size(); ++i) {
			for(auto sp : { history::span::month, history::span::year, history::span::five_years, history::span::campaign }) {
				auto v = history::look(state, us, all[i].key, sp);
				for(size_t k = 0; k < v.points.size(); ++k) {
					++points;
					auto& p = v.points[k];
					auto it = std::find_if(truth[i].begin(), truth[i].end(), [&](history::point const& t) { return t.day == p.day; });
					wrong += it == truth[i].end() || it->value != p.value ? 1 : 0;
					twice += k > 0 && v.points[k - 1].day >= p.day ? 1 : 0;
					missing += v.gap_after(k) ? 1 : 0;
				}
				if(sp == history::span::month && int(v.points.size()) != std::min(31, days + 1))
					++missing;
				if(sp == history::span::year && int(v.points.size()) != std::min(366, days + 1))
					++missing;
			}
		}
		check(wrong == 0 && twice == 0 && missing == 0 && points > 0, std::string(when) + ": " + std::to_string(points) + " points, " + std::to_string(wrong) + " wrong, " + std::to_string(twice) + " twice, " + std::to_string(missing) + " missing");
	};
	compare("after the game");
	auto text = history_as_text(state, us);
	sys::write_save_file(state, sys::save_type::normal, "history test", "history_test");
	if(FILE* out = fopen("/tmp/history_test.txt", "w"); out) {
		fputs(text.c_str(), out);
		fclose(out);
	}
	printf("HISTORY size: %d points, %d bytes before packing, a second call takes %.1f us\n", int(history::points_kept()), int(history::size_in_save()), spent / std::max(1, days));
	history::forget();
	check(history_as_text(state, us) != text, "forgotten");
	check(sys::try_read_save_file(state, NATIVE("history_test.bin")).has_value(), "the save loads");
	check(history_as_text(state, us) == text, "the same after loading");
	compare("after loading");
	for(int d = 0; d < 3; ++d) { // and it goes on without a hole
		state.single_game_tick();
		note();
	}
	compare("three days later");
	// pictures are only made from it: nothing may change when it is damaged
	std::vector<uint8_t> packed(history::size_in_save());
	history::write(packed.data());
	check(!history::read(packed.data(), packed.data() + packed.size() / 2), "half a record is refused");
	check(history::read(packed.data(), packed.data() + packed.size()), "the whole one is read");
	printf("HISTORY RESULT %s\n", bad == 0 ? "passed" : "FAILED");
	return bad == 0 ? 0 : 1;
}
inline int run_history_reload_test(sys::state& state, std::string const& tag) {
	bool loaded = sys::try_read_save_file(state, NATIVE("history_test.bin")).has_value();
	dcon::nation_id us;
	state.world.for_each_nation([&](dcon::nation_id n) {
		if(tag_of(state, n) == tag)
			us = n;
	});
	std::string wanted;
	if(FILE* in = fopen("/tmp/history_test.txt", "r"); in) {
		char part[4096];
		while(auto n = fread(part, 1, sizeof(part), in))
			wanted.append(part, n);
		fclose(in);
	}
	bool same = loaded && !wanted.empty() && history_as_text(state, us) == wanted;
	printf("HISTORY RELOAD loaded=%d identical=%d\n", int(loaded), int(same));
	return same ? 0 : 1;
}
// -headless -needs-test TAG OTHER: what the page of a project says, against the rule that decides. TAG has a tree, OTHER has none
inline int run_needs_test(sys::state& state, std::string const& tag, std::string const& other) {
	auto named = [&](std::string const& t) {
		dcon::nation_id r;
		state.world.for_each_nation([&](dcon::nation_id n) {
			if(tag_of(state, n) == t && state.world.nation_get_owned_province_count(n) > 0)
				r = n;
		});
		return r;
	};
	int32_t bad = 0, good = 0;
	auto check = [&](bool ok, std::string const& what) {
		if(!ok)
			printf("NEEDS FAIL: %s\n", what.c_str());
		ok ? ++good : ++bad;
	};
	focus_tree::load(state);
	auto us = named(tag);
	if(!us)
		return 1;
	state.local_player_nation = us;
	state.world.nation_set_is_player_controlled(us, true);
	state.world.force_create_player_nation(us, state.local_player_id);
	auto tree = us ? focus_tree::tree_of(state, us) : nullptr;
	if(!tree)
		return 1;
	state.local_player_nation = us;
	auto before = state.get_mp_state_checksum();
	auto slot = trigger::to_generic(us);
	auto agree = [&](std::string const& when) { // the rows together say exactly what the rule says
		for(size_t i = 0; i < tree->boxes.size(); ++i) {
			auto& b = tree->boxes[i];
			auto rows = ui::requirements_of(state, *tree, int32_t(i));
			bool all = true;
			for(size_t k = b.after.size() + b.any.size(); k < rows.size(); ++k)
				all = all && rows[k].met;
			auto allow = state.world.decision_get_allow(b.start);
			check(all == (!allow || trigger::evaluate(state, allow, slot, slot, -1)), b.key + " " + when);
			for(auto& q : rows)
				check(ui::explain::exists(state, q.subject), q.subject + " leads nowhere");
		}
	};
	agree("at the start");
	auto from = std::chrono::steady_clock::now();
	for(int32_t round = 0; round < 100; ++round) {
		for(size_t i = 0; i < tree->boxes.size(); ++i)
			ui::requirements_of(state, *tree, int32_t(i));
	}
	printf("NEEDS the requirements of one project take %.1f microseconds\n", std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - from).count() / 100.0 / double(tree->boxes.size()));
	for(auto& m : history::list_metrics(state))
		check(ui::explain::exists(state, "metric:" + m.key), m.key + " has no explanation");
	check(!ui::explain::exists(state, "box:no_such_thing") && !ui::explain::exists(state, "need:no_such_thing:0") && !ui::explain::exists(state, ""), "an unknown subject opens something");
	check(before.is_equal(state.get_mp_state_checksum()), "looking changed the game");
	// around every limit
	for(size_t i = 0; i < tree->boxes.size(); ++i) {
		auto count = ui::requirements_of(state, *tree, int32_t(i)).size();
		for(size_t k = 0; k < count; ++k) {
			auto q = ui::requirements_of(state, *tree, int32_t(i))[k];
			if(q.metric.empty())
				continue;
			auto m = history::find_metric(state, q.metric);
			if(!m || (q.metric != "treasury" && !m->ideology))
				continue;
			bool money = q.metric == "treasury";
			auto digits = std::string();
			for(char c : q.rule)
				if((c >= '0' && c <= '9') || c == '.')
					digits += c;
			auto limit = std::atof(digits.c_str());
			auto old = money ? state.world.nation_get_treasury(us) : state.world.nation_get_upper_house(us, m->ideology);
			std::vector<double> around = money ? std::vector<double>{ -2500.0, -1.0, -0.25, 0.0, 1.0 } : std::vector<double>{ -0.4, -0.04, -0.004, 0.0, 0.1 };
			bool below = q.rule.find("below") != std::string::npos;
			for(auto d : around) {
				auto v = float(limit + d);
				if(money)
					state.world.nation_set_treasury(us, v);
				else
					state.world.nation_set_upper_house(us, m->ideology, v);
				auto now = ui::requirements_of(state, *tree, int32_t(i))[k];
				printf("NEEDS %-16s %-34s at %.3f: shows %-10s %-16s %s\n", tree->boxes[i].key.c_str(), now.name.c_str(), double(v), now.now.c_str(), now.rule.c_str(), now.verdict.c_str());
				check(now.met == (below ? d < 0.0 : d >= 0.0), tree->boxes[i].key + " " + q.metric + " is judged wrongly");
				check(d >= 0.0 || now.now.find(digits + "%") != 0 || now.now.size() > digits.size() + 2, "a number on the wrong side is shown as the limit");
				agree("near a limit");
			}
			if(money)
				state.world.nation_set_treasury(us, old);
			else
				state.world.nation_set_upper_house(us, m->ideology, old);
		}
	}
	check(before.is_equal(state.get_mp_state_checksum()), "the state was not put back");
	// a country without a tree has the same treasury card and history
	auto them = named(other);
	check(bool(them) && !focus_tree::tree_of(state, them), other + " is expected to have no tree");
	state.local_player_nation = them;
	check(ui::explain::exists(state, "metric:treasury") && ui::explain::exists(state, "metric:population"), "nothing to explain without a tree");
	check(!ui::explain::exists(state, "box:" + tree->boxes[0].key), "a project of another country can be seen");
	state.local_player_nation = us;
	printf("NEEDS checked=%d wrong=%d\n", good + bad, bad);
	return bad ? 1 : 0;
}
// any save at all: does it load, and with what history? For saves from before, and for new ones in old versions
inline int run_save_test(sys::state& state, std::string const& file) {
	bool loaded = sys::try_read_save_file(state, simple_fs::utf8_to_native(file)).has_value();
	printf("SAVE %s loaded=%d date=%d history points=%d fronts=%d fleets with orders=%d\n", file.c_str(), int(loaded), int(state.current_date.value), int(history::points_kept()), int(state.world.battle_front_size()), int(military::fleets::any_orders()));
	return loaded ? 0 : 1;
}

// -headless -threads 1 -plan-test ATTACKER DEFENDER DAYS MODE: the same war with the same orders, run in different ways. The DAY lines of all modes
// must be the same: what the staff orders may not depend on whether, or how fast, anything is drawn.
//   0 day by day without a window   1 the same while another thread asks for everything the interface shows, as fast as it can, and the map has
//   drawn a list of visible provinces that is out of date   2 by the game's own loop at full speed, nobody drawing   3 the same with a slow interface
inline int run_plan_test(sys::state& state, std::string const& attacker, std::string const& defender, int days, int mode) {
	dcon::nation_id us, them;
	state.world.for_each_nation([&](dcon::nation_id n) {
		if(state.world.nation_get_owned_province_count(n) == 0)
			return;
		if(tag_of(state, n) == attacker)
			us = n;
		if(tag_of(state, n) == defender)
			them = n;
	});
	if(!us || !them)
		return 1;
	state.local_player_nation = us;
	state.world.nation_set_is_player_controlled(us, true);
	state.world.force_create_player_nation(us, state.local_player_id);
	state.user_settings.autosaves = sys::autosave_frequency::none;
	state.single_game_tick();
	if(!military::are_at_war(state, us, them)) {
		dcon::cb_type_id cb{ 0 };
		military::create_war(state, us, them, cb, dcon::state_definition_id{}, dcon::national_identity_id{}, dcon::nation_id{});
	}
	std::vector<dcon::battle_front_id> all_fronts;
	for(int32_t i = 0; i < state.province_definitions.first_sea_province.index() && all_fronts.size() < 3; ++i) {
		dcon::province_id p{ dcon::province_id::value_base_t(i) };
		if(state.world.province_get_nation_from_province_control(p) != us)
			continue;
		bool touches = false;
		for(auto adj : state.world.province_get_province_adjacency_as_connected_provinces(p)) {
			auto o = adj.get_connected_provinces(adj.get_connected_provinces(0) == p ? 1 : 0);
			touches = touches || (o.get_nation_from_province_control() == them && (adj.get_type() & (province::border::impassible_bit | province::border::coastal_bit)) == 0);
		}
		if(!touches || std::any_of(all_fronts.begin(), all_fronts.end(), [&](dcon::battle_front_id f) { auto l = military::fronts::compute_front_line(state, f); return std::find(l.begin(), l.end(), p) != l.end(); }))
			continue;
		if(auto f = military::fronts::create_front(state, p); f) {
			state.world.battle_front_set_target(f, them);
			military::fronts::set_stance(state, f, military::fronts::stance::aggressive);
			all_fronts.push_back(f);
		}
	}
	if(all_fronts.empty())
		return 1;
	size_t next = 0;
	std::vector<dcon::army_id> armies;
	for(auto a : state.world.nation_get_army_control(us))
		armies.push_back(a.get_army());
	for(auto a : armies)
		military::fronts::add_army(state, all_fronts[next++ % all_fronts.size()], a);
	for(auto f : all_fronts) {
		military::fronts::set_offensive(state, f, { state.world.nation_get_capital(them) }, false);
		military::fronts::toggle_replace_losses(state, f);
		state.world.battle_front_set_executing(f, true);
	}
	for(auto nc : state.world.nation_get_navy_control(us)) { // and a fleet with an order
		auto here = state.world.navy_get_location_from_navy_location(nc.get_navy());
		auto sea = here.index() < state.province_definitions.first_sea_province.index() ? state.world.province_get_port_to(here) : here;
		if(military::fleets::set_patrol(state, { nc.get_navy() }, { sea }))
			break;
	}
	command::execute_pending_commands(state);
	printf("PLAN TEST mode %d: %d fronts, %d armies, fleets with orders %d\n", mode, int(all_fronts.size()), int(armies.size()), int(military::fleets::any_orders()));

	std::atomic<bool> stop{ false };
	std::atomic<int64_t> looks{ 0 };
	std::thread interface;
	if(mode == 1 || mode == 3) {
		state.map_state.visible_provinces.assign(state.world.province_size() + 1, false);
		interface = std::thread([&]() {
			while(!stop.load()) {
				for(auto f : military::fronts::list_fronts(state)) {
					auto line = military::fronts::compute_front_line(state, f);
					military::fronts::compute_offensive(state, f, line);
					military::fronts::summarize(state, f);
				}
				military::fronts::list_free_armies(state);
				++looks;
				if(mode == 3)
					std::this_thread::sleep_for(std::chrono::milliseconds(300));
			}
		});
	}
	std::thread loop;
	if(mode >= 2) {
		state.pause_on.store(state.current_date.value, std::memory_order::release);
		state.actual_game_speed.store(5, std::memory_order::release);
		loop = std::thread([&]() { state.game_loop(); });
	}
	auto describe = [&](int d) {
		auto key = state.get_mp_state_checksum();
		uint32_t h = 2166136261u;
		for(auto b : key.key)
			h = (h ^ uint32_t(b)) * 16777619u;
		auto plan = describe_fronts(state);
		uint32_t p = 2166136261u;
		for(auto c : plan)
			p = (p ^ uint8_t(c)) * 16777619u;
		int32_t moving = 0, taken = 0;
		for(auto a : state.world.nation_get_army_control(us))
			moving += a.get_army().get_path().size() > 0 ? 1 : 0;
		for(auto po : state.world.nation_get_province_ownership(them))
			taken += po.get_province().get_nation_from_province_control() == us ? 1 : 0;
		printf("DAY %d world %08x plans %08x moving %d taken %d\n", d, h, p, moving, taken);
		fflush(stdout);
	};
	auto begin = std::chrono::steady_clock::now();
	auto first = state.current_date.value;
	for(int d = 0; d < days; d += 10) {
		if(mode < 2) {
			for(int i = 0; i < 10; ++i) { // as in the game's own loop
				command::execute_pending_commands(state);
				military::fronts::update_all(state);
				state.single_game_tick();
				military::fronts::update_all(state);
			}
		} else {
			state.pause_on.store(uint16_t(first + d + 10), std::memory_order::release);
			while(military::fronts::planned_day().value < first + d + 10) // the date changes early in a day, the staff comes last
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
		std::lock_guard plans{ military::fronts::plan_lock() };
		describe(d + 10);
	}
	auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
	stop = true;
	state.quit_signaled.store(true, std::memory_order::release);
	if(interface.joinable())
		interface.join();
	if(loop.joinable())
		loop.join();
	printf("PLAN RESULT %d days in %d ms, the interface looked %d times\n", days, int(ms), int(looks.load()));
	return 0;
}

// -headless -front-test ATTACKER DEFENDER DAYS [STANCE 0-3, 9 = leave it to the ai for comparison] [MODE 1 = drive on the capital, 2 = fall back on day 90]: gives ATTACKER to the front line system (nobody else commands it), starts a
// war, puts every army on a front and prints the state of the front every 10 days. Exits with 1 if the front never did anything.
inline int run_front_test(sys::state& state, std::string const& attacker, std::string const& defender, int days, int stance, int mode) {
	auto find_nation = [&](std::string const& tag) {
		dcon::nation_id result;
		state.world.for_each_nation([&](dcon::nation_id n) {
			if(tag_of(state, n) == tag && state.world.nation_get_owned_province_count(n) > 0)
				result = n;
		});
		return result;
	};
	auto us = find_nation(attacker);
	auto them = find_nation(defender);
	if(!us || !them) {
		printf("FRONT nation not found\n");
		return 1;
	}
	state.local_player_nation = us;
	state.world.nation_set_is_player_controlled(us, stance != 9);
	state.world.force_create_player_nation(us, state.local_player_id); // commands are checked against this link
	state.user_settings.autosaves = sys::autosave_frequency::none;
	state.single_game_tick();

	auto controlled = [&](dcon::nation_id owner, dcon::nation_id controller) {
		int32_t count = 0;
		for(auto po : state.world.nation_get_province_ownership(owner)) {
			if(po.get_province().get_nation_from_province_control() == controller)
				++count;
		}
		return count;
	};

	if(!military::are_at_war(state, us, them)) {
		dcon::cb_type_id cb;
		state.world.for_each_cb_type([&](dcon::cb_type_id t) {
			if(!cb && (state.world.cb_type_get_type_bits(t) & military::cb_flag::po_annex) != 0)
				cb = t;
		});
		if(!cb)
			cb = dcon::cb_type_id{ 0 };
		military::create_war(state, us, them, cb, dcon::state_definition_id{}, dcon::national_identity_id{}, dcon::nation_id{});
	}

	if(stance == 9) {
		int32_t peak = 0;
		for(int d = 0; d < days && military::are_at_war(state, us, them); ++d) {
			command::execute_pending_commands(state);
			state.single_game_tick();
			peak = std::max(peak, controlled(them, us));
		}
		printf("FRONT AI COMPARISON peak_occupied=%d own_lost=%d\n", peak, controlled(us, them));
		return 0;
	}

	// one front per separate stretch of the border
	std::vector<dcon::battle_front_id> all_fronts;
	std::vector<dcon::province_id> covered;
	for(int32_t i = 0; i < state.province_definitions.first_sea_province.index(); ++i) {
		dcon::province_id p{ dcon::province_id::value_base_t(i) };
		if(state.world.province_get_nation_from_province_control(p) != us || std::find(covered.begin(), covered.end(), p) != covered.end())
			continue;
		bool touches = false;
		for(auto adj : state.world.province_get_province_adjacency_as_connected_provinces(p)) {
			auto o = adj.get_connected_provinces(adj.get_connected_provinces(0) == p ? 1 : 0);
			touches = touches || (o.get_nation_from_province_control() == them && (adj.get_type() & (province::border::impassible_bit | province::border::coastal_bit)) == 0);
		}
		if(!touches)
			continue;
		dcon::province_id enemy;
		if(auto f = military::fronts::create_front(state, p); f) {
			state.world.battle_front_set_target(f, them);
			auto line = military::fronts::compute_front_line(state, f);
			covered.insert(covered.end(), line.begin(), line.end());
			state.world.battle_front_set_stance(f, uint8_t(stance));
			all_fronts.push_back(f);
			printf("FRONT %d: %d provinces\n", int(all_fronts.size()), int(line.size()));
		}
	}
	if(all_fronts.empty()) {
		printf("FRONT no common border\n");
		return 1;
	}
	size_t next = 0;
	std::vector<dcon::army_id> armies;
	for(auto a : state.world.nation_get_army_control(us))
		armies.push_back(a.get_army());
	for(auto a : armies)
		military::fronts::add_army(state, all_fronts[next++ % all_fronts.size()], a);
	printf("FRONT %d armies assigned to %d fronts, stance %d\n", int(armies.size()), int(all_fronts.size()), stance);

	auto capital = state.world.nation_get_capital(them);
	if(mode == 1 || mode == 3) { // 1 = ordinary offensive, 3 = spearhead
		for(auto f : all_fronts) {
			military::fronts::set_offensive(state, f, { capital }, mode == 3);
			auto plan = military::fronts::compute_offensive(state, f, military::fronts::compute_front_line(state, f));
			printf("FRONT objective: capital, route of %d provinces, area of %d\n", int(plan.route.size()), int(plan.area.size()));
		}
	} else if(mode == 4) { // a line: every hostile province two steps behind the border
		for(auto f : all_fronts) {
			auto line = military::fronts::compute_front_line(state, f);
			std::vector<dcon::province_id> first, second;
			auto grow = [&](std::vector<dcon::province_id> const& from, std::vector<dcon::province_id>& to) {
				for(auto p : from) {
					for(auto adj : state.world.province_get_province_adjacency_as_connected_provinces(p)) {
						auto o = adj.get_connected_provinces(adj.get_connected_provinces(0) == p ? 1 : 0);
						if((adj.get_type() & (province::border::impassible_bit | province::border::coastal_bit)) == 0 && o.get_nation_from_province_control() == them
								&& std::find(first.begin(), first.end(), o.id) == first.end() && std::find(to.begin(), to.end(), o.id) == to.end())
							to.push_back(o);
					}
				}
			};
			grow(line, first);
			grow(first, second);
			military::fronts::set_offensive(state, f, second, false);
			auto plan = military::fronts::compute_offensive(state, f, line);
			printf("FRONT offensive line: %d provinces, area of %d\n", int(second.size()), int(plan.area.size()));
		}
	} else if(mode == 2) {
		for(auto f : all_fronts) {
			std::vector<dcon::province_id> behind;
			auto line = military::fronts::compute_front_line(state, f);
			for(auto p : line) {
				for(auto adj : state.world.province_get_province_adjacency_as_connected_provinces(p)) {
					auto o = adj.get_connected_provinces(adj.get_connected_provinces(0) == p ? 1 : 0);
					if(o.get_nation_from_province_control() == us && std::find(line.begin(), line.end(), o.id) == line.end())
						behind.push_back(o);
				}
			}
			military::fronts::set_fallback(state, f, behind);
			printf("FRONT fallback line: %d provinces\n", int(state.world.battle_front_get_fallback_line(f).size()));
		}
	}

	if(mode == 5) { // a field marshal over the first front
		auto marshal = military::fronts::appoint_marshal(state, all_fronts[0]);
		all_fronts = military::fronts::fronts_of_marshal(state, marshal);
		auto leader = military::fronts::marshal_leader(state, marshal);
		printf("FRONT marshal %d, %d fronts, leader %s\n", marshal, int(all_fronts.size()), leader ? std::string(state.to_string_view(state.world.leader_get_name(leader))).c_str() : "none");
		std::vector<dcon::province_id> seen;
		for(auto f : all_fronts) {
			auto line = military::fronts::compute_front_line(state, f);
			int doubled = 0;
			for(auto p : line)
				doubled += std::find(seen.begin(), seen.end(), p) != seen.end() ? 1 : 0;
			seen.insert(seen.end(), line.begin(), line.end());
			printf("FRONT   front %d: %d armies, %d provinces, %d shared with others\n", f.index(), int(military::fronts::list_armies(state, f).size()), int(line.size()), doubled);
		}
		military::fronts::set_marshal_offensive(state, marshal, { capital }, false);
	}

	int32_t battles_seen = 0;
	int32_t peak_occupied = 0;
	float peak_planning = 0.0f;
	for(int d = 0; d < days; ++d) {
		if(d == 45) {
			for(auto f : all_fronts)
				state.world.battle_front_set_executing(f, true);
			printf("DAY %d: execute plan\n", d);
		}
		if(mode == 2 && d == 90) {
			for(auto f : all_fronts)
				military::fronts::toggle_fall_back(state, f);
			printf("DAY %d: fall back\n", d);
		}
		if((mode == 1 || mode == 3) && state.world.province_get_nation_from_province_control(capital) == us) {
			printf("DAY %d: capital taken\n", d);
			mode = 0;
		}
		military::fronts::update_all(state);
		command::execute_pending_commands(state);
		state.single_game_tick();
		int32_t in_battle = 0;
		for(auto f : all_fronts) {
			if(state.world.battle_front_is_valid(f)) {
				auto s = military::fronts::summarize(state, f);
				in_battle += s.armies_in_battle;
				peak_planning = std::max(peak_planning, s.average_planning);
			}
		}
		battles_seen += in_battle > 0 ? 1 : 0;
		auto occupied = controlled(them, us);
		peak_occupied = std::max(peak_occupied, occupied);
		if(d % 10 == 0) {
			int32_t on_line = 0, total = 0, stacked = 0, on_fallback = 0;
			for(auto f : all_fronts) {
				if(!state.world.battle_front_is_valid(f))
					continue;
				auto line = military::fronts::compute_front_line(state, f);
				std::vector<dcon::province_id> held;
				for(auto m : state.world.battle_front_get_battle_front_membership(f)) {
					++total;
					auto loc = m.get_army().get_location_from_army_location().id;
					on_fallback += state.world.battle_front_get_fallback_line(f).contains(loc) ? 1 : 0;
					if(std::find(line.begin(), line.end(), loc) != line.end()) {
						++on_line;
						if(std::find(held.begin(), held.end(), loc) == held.end())
							held.push_back(loc);
						else
							++stacked;
					}
				}
				auto s = military::fronts::summarize(state, f);
				printf("DAY %d line=%d held=%d armies=%d battle=%d planning=%.0f%% ours=%.1f enemy=%.1f\n", d, s.line_length, int(held.size()), s.armies, s.armies_in_battle,
						s.average_planning * 100.0f, s.own_strength, s.enemy_strength);
			}
			printf("DAY %d TOTAL on_line=%d/%d on_fallback=%d stacked=%d enemy_provinces_taken=%d own_lost=%d at_war=%d\n", d, on_line, total, on_fallback, stacked, occupied, controlled(us, them),
					int(military::are_at_war(state, us, them)));
			fflush(stdout);
		}
		if(!military::are_at_war(state, us, them)) {
			printf("DAY %d: war over\n", d);
			break;
		}
	}
	printf("FRONT RESULT days_with_battles=%d peak_occupied=%d peak_planning=%.0f%%\n", battles_seen, peak_occupied, peak_planning * 100.0f);

	// fronts, their orders and army planning must survive a save and load
	auto describe = [&]() { return describe_fronts(state); };
	state.world.for_each_battle_front([&](dcon::battle_front_id f) { // nothing may be at its default, or the comparison proves nothing
		state.world.battle_front_set_replace_losses(f, true);
		state.world.battle_front_set_wanted_infantry(f, uint16_t(7));
		state.world.battle_front_set_wanted_artillery(f, uint16_t(5));
		state.world.battle_front_set_wanted_cavalry(f, uint16_t(3));
		if(!state.world.battle_front_get_muster(f))
			state.world.battle_front_set_muster(f, state.world.nation_get_capital(us));
	});
	auto before = describe();
	sys::write_save_file(state, sys::save_type::normal, "front test", "front_test");
	if(FILE* out = fopen("/tmp/front_test.txt", "w"); out) { // for -front-reload-test, in a new process
		fputs(before.c_str(), out);
		fclose(out);
	}
	for(auto f : all_fronts) {
		if(state.world.battle_front_is_valid(f))
			state.world.delete_battle_front(f);
	}
	for(auto a : state.world.in_army)
		a.set_planning(0);
	printf("FRONT SAVE after wiping: \"%s\"\n", describe().c_str());
	bool loaded = sys::try_read_save_file(state, NATIVE("front_test.bin")).has_value();
	auto after = describe();
	printf("FRONT SAVE loaded=%d identical=%d\n  %s\n", int(loaded), int(before == after), after.c_str());
	if(!loaded || before != after)
		return 1;
	return battles_seen > 0 || peak_occupied > 0 || stance == 0 ? 0 : 1;
}

// both tests below play US without the ai, in a war against THEM
inline bool begin_orders_test(sys::state& state, std::string const& tag, std::string const& enemy, dcon::nation_id& us, dcon::nation_id& them) {
	state.world.for_each_nation([&](dcon::nation_id n) {
		if(state.world.nation_get_owned_province_count(n) == 0)
			return;
		if(tag_of(state, n) == tag) us = n;
		if(tag_of(state, n) == enemy) them = n;
	});
	if(!us || !them || us == them) {
		printf("ORDERS nation not found\n");
		return false;
	}
	state.local_player_nation = us;
	state.world.nation_set_is_player_controlled(us, true);
	state.world.force_create_player_nation(us, state.local_player_id);
	state.user_settings.autosaves = sys::autosave_frequency::none;
	state.single_game_tick();
	if(!military::are_at_war(state, us, them)) {
		dcon::cb_type_id cb;
		state.world.for_each_cb_type([&](dcon::cb_type_id t) {
			if(!cb && (state.world.cb_type_get_type_bits(t) & military::cb_flag::po_annex) != 0)
				cb = t;
		});
		military::create_war(state, us, them, cb, dcon::state_definition_id{}, dcon::national_identity_id{}, dcon::nation_id{});
	}
	return true;
}
inline std::string province_label(sys::state& state, dcon::province_id p) {
	return p ? text::produce_simple_string(state, state.world.province_get_name(p)) : std::string("nowhere");
}

// -headless -garrison-test TAG ENEMY DAYS: the nearest armies of TAG guard its states along the border with ENEMY, or all coastal states if
// there is no border. Exits with 1 if no post was ever held or the order did not survive a save.
// -headless -focus-test TAG YEARS : plays the country's focus tree through ordinary commands and checks the rules, then lets the ai play it
inline int run_focus_test(sys::state& state, std::string const& tag, int years) {
	using focus_tree::status;
	dcon::nation_id us;
	state.world.for_each_nation([&](dcon::nation_id n) {
		if(tag_of(state, n) == tag && state.world.nation_get_owned_province_count(n) > 0)
			us = n;
	});
	int failed = 0;
	auto check = [&](bool ok, std::string const& what) {
		printf("FOCUS %s: %s\n", ok ? "ok  " : "FAIL", what.c_str());
		fflush(stdout);
		failed += ok ? 0 : 1;
	};
	focus_tree::load(state);
	state.local_player_nation = us;
	state.world.nation_set_is_player_controlled(us, true);
	state.world.force_create_player_nation(us, state.local_player_id);
	state.user_settings.autosaves = sys::autosave_frequency::none;
	auto t = focus_tree::tree_of(state, us);
	if(!t) {
		printf("FOCUS no tree for %s\n", tag.c_str());
		return 1;
	}
	auto find = [&](std::string const& name) {
		for(size_t i = 0; i < t->boxes.size(); ++i) {
			if(t->boxes[i].key == "foc_" + t->id + "_" + name)
				return int32_t(i);
		}
		printf("FOCUS no box %s\n", name.c_str());
		return 0;
	};
	auto st = [&](int32_t i) { return focus_tree::status_of(state, us, *t, i); };
	auto days = [&](int n) {
		for(int i = 0; i < n; ++i)
			state.single_game_tick();
	};
	auto money = [&]() { return state.world.nation_get_treasury(us); };
	auto rich = [&]() { state.world.nation_set_treasury(us, 1000000.0f); };
	auto start = [&](int32_t i) { command::take_decision(state, us, t->boxes[i].start); command::take_decision(state, us, t->boxes[i].start); command::execute_pending_commands(state); };
	auto run_to_end = [&](std::string const& name) {
		auto i = find(name);
		rich();
		start(i);
		if(st(i) != status::running)
			check(false, name + " would not start");
		days(t->boxes[i].days + 1);
		if(st(i) != status::done)
			check(false, name + " is not done in time");
	};
	days(2);
	rich();
	auto a = find("iron_road");
	check(st(a) == status::available, "the first box can begin");
	check(st(find("crown_builds")) == status::locked, "the second row waits for it");
	check(st(find("investors")) == status::hidden, "the hidden box is hidden");
	auto before = money();
	start(a);
	check(st(a) == status::running, "it runs");
	check(std::abs(before - money() - 10000.0f) < 1.0f, "it was paid once, though ordered twice: " + std::to_string(before - money()));
	check(!focus_tree::any_available(state, us, *t), "nothing else can begin meanwhile");
	auto d = focus_tree::finish_date(state, us, t->boxes[a]);
	check(d && int(d.value) - int(state.current_date.value) == t->boxes[a].days, "days left: " + std::to_string(int(d.value) - int(state.current_date.value)));
	days(40);
	command::take_decision(state, us, t->cancel);
	command::execute_pending_commands(state);
	check(st(a) == status::available, "stopped after 40 days, can begin again");
	days(10);
	start(a);
	days(45); // the first clock runs out here
	check(st(a) == status::running, "the clock of the stopped attempt does not finish the new one");
	days(t->boxes[a].days - 45 - 1);
	check(st(a) == status::running, "still running the day before");
	days(1);
	check(st(a) == status::done, "finished on the day");
	check(state.pending_n_event.empty() || std::none_of(state.pending_n_event.begin(), state.pending_n_event.end(), [&](event::pending_human_n_event const& e) { return e.e == t->boxes[a].finish; }), "no empty event window");

	auto c = find("crown_builds"), p = find("private_capital");
	rich();
	state.world.nation_set_administrative_spending(us, int8_t(100));
	start(c);
	check(st(c) == status::running, "crown_builds runs");
	days(80);
	sys::write_save_file(state, sys::save_type::normal, "focus test", "focus_test");
	auto left = int(focus_tree::finish_date(state, us, t->boxes[c]).value) - int(state.current_date.value);
	days(5);
	bool loaded = sys::try_read_save_file(state, NATIVE("focus_test.bin")).has_value();
	state.fill_unsaved_data();
	state.world.nation_set_is_player_controlled(us, true);
	focus_tree::load(state);
	t = focus_tree::tree_of(state, us);
	check(loaded && st(c) == status::running && int(focus_tree::finish_date(state, us, t->boxes[c]).value) - int(state.current_date.value) == left, "saved and loaded while running, " + std::to_string(left) + " days left");
	state.world.nation_set_administrative_spending(us, int8_t(100));
	days(left);
	check(st(c) == status::done, "done after loading");
	check(!(t->boxes[c].lapsed_flag && state.world.nation_get_flag_variables(us, t->boxes[c].lapsed_flag)), "the budget was kept, the good result came");
	check(st(p) == status::closed, "the other way is closed for good");
	check(st(find("american_expertise")) != status::locked, "one of two ways is enough for the next box");
	run_to_end("american_expertise");
	run_to_end("military_steam");
	run_to_end("serf_labour");
	run_to_end("nobility");
	check(st(find("kiselev")) == status::closed, "nobility closes kiselev");

	// the ai, from here on and in the same campaign
	state.world.nation_set_is_player_controlled(us, false);
	int32_t done_before = 0, done_after = 0;
	for(auto& b : t->boxes)
		done_before += focus_tree::is_done(state, us, b) ? 1 : 0;
	rich();
	days(365 * years);
	for(size_t i = 0; i < t->boxes.size(); ++i) {
		done_after += focus_tree::is_done(state, us, t->boxes[i]) ? 1 : 0;
		printf("  %-28s %d\n", t->boxes[i].key.c_str(), int(st(int32_t(i))));
	}
	check(done_after > done_before, "the ai went on: " + std::to_string(done_before) + " -> " + std::to_string(done_after));
	printf("FOCUS RESULT %s\n", failed == 0 ? "passed" : "FAILED");
	return failed == 0 ? 0 : 1;
}

// -headless -focus-clock-test TAG PARTS (such as 123): the tree with eras. First nobody does anything and every deadline has to be paid for exactly once,
// then (from a save of the first day) a careful player always takes the most urgent project and pays for nothing, then the ai plays it.
inline int run_focus_clock_test(sys::state& state, std::string const& tag, std::string const& parts) {
	using focus_tree::status;
	dcon::nation_id us;
	state.world.for_each_nation([&](dcon::nation_id n) {
		if(tag_of(state, n) == tag && state.world.nation_get_owned_province_count(n) > 0)
			us = n;
	});
	int failed = 0;
	auto check = [&](bool ok, std::string const& what) {
		printf("CLOCK %s: %s\n", ok ? "ok  " : "FAIL", what.c_str());
		fflush(stdout);
		failed += ok ? 0 : 1;
	};
	auto day = [&]() {
		auto d = state.current_date.to_ymd(state.start_date);
		return std::to_string(d.year) + "." + std::to_string(d.month) + "." + std::to_string(d.day);
	};
	state.user_settings.autosaves = sys::autosave_frequency::none;
	sys::write_save_file(state, sys::save_type::normal, "clock test", "clock_test");
	focus_tree::tree const* t = nullptr;
	auto begin = [&](bool player) {
		state.clear_unsaved_data(); // as the game itself does before it loads
		sys::try_read_save_file(state, NATIVE("clock_test.bin"));
		state.fill_unsaved_data();
		state.local_player_nation = player ? us : dcon::nation_id{};
		state.world.nation_set_is_player_controlled(us, player);
		if(player)
			state.world.force_create_player_nation(us, state.local_player_id);
		state.local_player_nation = dcon::nation_id{}; // nobody listens: there is no sound here to announce peace with
		focus_tree::load(state);
		state.world.nation_set_is_player_controlled(us, true); // the ai has its own decision and sees no tree
		t = focus_tree::tree_of(state, us);
		state.world.nation_set_is_player_controlled(us, player);
	};
	auto look = [&]() {
		std::vector<status> s;
		for(size_t i = 0; i < t->boxes.size(); ++i)
			s.push_back(focus_tree::status_of(state, us, *t, int32_t(i)));
		return s;
	};
	auto flag = [&](dcon::national_flag_id f) { return f && state.world.nation_get_flag_variables(us, f); };
	auto end = [&]() { return t->eras.back().until + 40; };
	std::string governed;
	auto report = [&]() { // once a year: how the question of the tree stands
		auto d = state.current_date.to_ymd(state.start_date);
		auto now = text::produce_simple_string(state, state.world.ideology_get_name(state.world.political_party_get_ideology(state.world.nation_get_ruling_party(us)))) + ", " + text::produce_simple_string(state, state.world.government_type_get_name(state.world.nation_get_government_type(us)));
		for(auto i : state.culture_definitions.political_issues)
			now += ", " + text::produce_simple_string(state, state.world.issue_option_get_name(state.world.nation_get_issues(us, i)));
		if(now != governed)
			printf("  %d.%d.%d government: %s\n", d.year, d.month, d.day, now.c_str());
		governed = now;
		if(d.month != 1 || d.day != 1 || t->meters.empty())
			return;
		printf("  %d", d.year);
		for(auto& m : t->meters)
			printf("  %s %d", m.key.c_str(), focus_tree::value_of(state, us, m));
		for(auto i : state.world.in_ideology) { // the factions: seats, and the people behind them
			if(auto u = state.world.nation_get_upper_house(us, i); u > 0.5f)
				printf("  %s %.0f/%.0f", text::produce_simple_string(state, i.get_name()).c_str(), u, 100.0f * state.world.nation_get_demographics(us, demographics::to_key(state, i.id)) / std::max(1.0f, state.world.nation_get_demographics(us, demographics::total)));
		}
		for(auto& f : t->factions) { // what the story has brought them
			if(f.lasting)
				printf("  %c%+.1f", f.color, state.world.nation_get_variables(us, f.lasting));
		}
		if(auto p = state.world.nation_get_ruling_party(us); p)
			printf("  rule %s", text::produce_simple_string(state, state.world.ideology_get_name(state.world.political_party_get_ideology(p))).c_str());
		for(auto& i : t->ties) {
			if(flag(i.flag))
				printf("  %s", i.key.c_str());
		}
		printf("\n");
	};
	// the careful player's road: r frees the serfs, n stands by the nobility, without either he takes what is most urgent
	auto avoided = [&](std::string const& key) {
		auto ends = [&](std::initializer_list<std::string_view> names) { return std::any_of(names.begin(), names.end(), [&](std::string_view s) { return key.ends_with(s); }); };
		return (parts.find('r') != std::string::npos && ends({ "_third_section", "_potato_decree", "_tsar_alone", "_nobility_rights", "_nobility_land" }))
			|| (parts.find('n') != std::string::npos && ends({ "_petitions", "_potato_seed", "_council_experts", "_obligated", "_land_settlement", "_end_serfdom" }));
	};
	begin(true);
	if(!t || t->eras.empty()) {
		printf("CLOCK no tree with eras for %s\n", tag.c_str());
		return 1;
	}
	// 1: idle
	std::vector<bool> paid(t->boxes.size(), false);
	bool first = parts.find('1') != std::string::npos, second = parts.find('2') != std::string::npos, third = parts.find('3') != std::string::npos;
	while(first && state.current_date < end()) {
		report();
		if(auto d = state.current_date.to_ymd(state.start_date); d.month == 1 && d.day == 1)
			printf("  %d treasury %.0f, unrest %.2f\n", d.year, state.world.nation_get_treasury(us), state.world.nation_get_demographics(us, demographics::militancy) / std::max(1.0f, state.world.nation_get_demographics(us, demographics::total)));
		state.single_game_tick();
		for(size_t i = 0; i < t->boxes.size(); ++i) {
			auto& b = t->boxes[i];
			if(!paid[i] && flag(b.missed_flag)) {
				paid[i] = true;
				auto after = int32_t(state.current_date.value) - int32_t(b.closes.value);
				check(b.kind != focus_tree::penalty::none && after > 0 && after <= 33, day() + " missed " + b.key + ", " + std::to_string(after) + " days after its deadline");
			}
		}
	}
	auto s = look();
	for(size_t i = 0; first && i < s.size(); ++i) {
		auto& b = t->boxes[i];
		if(b.kind != focus_tree::penalty::none && !paid[i])
			check(flag(b.void_flag), b.key + " was not paid for" + (flag(b.void_flag) ? ", its deadline no longer counted" : ""));
		if(b.kind == focus_tree::penalty::none && (s[i] == status::available || s[i] == status::missed))
			check(false, b.key + " should be over");
	}
	// 2: careful
	if(first && second)
		begin(true);
	int32_t idle = 0;
	std::string log;
	auto favor = [&]() { // w, t, s: every favor of the year to one faction
		for(auto& a : t->actions) {
			if(!a.ideology)
				continue;
			auto name = state.to_string_view(state.world.ideology_get_name(a.ideology));
			auto letter = name == "liberal" ? 'w' : name == "reactionary" ? 't' : 's';
			if(parts.find(letter) != std::string::npos && command::can_take_decision(state, us, a.decision)) {
				command::take_decision(state, us, a.decision);
				command::execute_pending_commands(state);
			}
		}
	};
	bool own_money = parts.find('m') != std::string::npos; // the real treasury of a country that nobody looks after
	if(own_money)
		economy::set_starting_budget(state, us); // as a campaign does for a player
	int32_t ready_days = 0, too_strong = 0, too_poor = 0, short_of_money = 0;
	dcon::ideology_id tsarists;
	for(auto i : state.world.in_ideology) {
		if(state.to_string_view(i.get_name()) == "reactionary")
			tsarists = i.id;
	}
	auto goal_ready = [&]() {
		if(t->goal < 0)
			return false;
		auto& g = t->boxes[t->goal];
		auto st = focus_tree::status_of(state, us, *t, t->goal);
		return (st == status::waiting || st == status::available) && state.current_date <= g.closes;
	};
	bool quick = parts.find('q') != std::string::npos; // only two years, with many friends for the favored faction
	if(quick) {
		for(auto& f : t->factions) {
			if(f.lasting && parts.find(f.color == 'B' ? 'w' : f.color == 'O' ? 't' : 's') != std::string::npos)
				state.world.nation_set_variables(us, f.lasting, 30.0f);
		}
	}
	while(second && state.current_date < (quick ? sys::date(sys::year_month_day{ 1838, 1, 2 }, state.start_date) : end())) {
		report();
		if(auto d = state.current_date.to_ymd(state.start_date); own_money && d.day == 1 && (d.month == 1 || d.month == 7)) {
			int32_t finished = 0;
			for(auto& b : t->boxes)
				finished += focus_tree::is_done(state, us, b) ? 1 : 0;
			printf("  MONEY %d-%02d treasury %.0f, projects done %d\n", d.year, d.month, state.world.nation_get_treasury(us), finished);
			fflush(stdout);
		}
		for(auto e : std::vector<event::pending_human_f_n_event>(state.pending_f_n_event)) {
			auto key = std::string(state.to_string_view(state.world.free_national_event_get_name(e.e)));
			if(e.n != us || (key != "FOC952_T" && key != "FOC953_T" && key != "FOC954_T"))
				continue;
			bool give = parts.find('g') != std::string::npos; // whoever asks for the government gets it
			printf("  %s asks: %s, %s\n", day().c_str(), key.c_str(), give ? "given" : "refused");
			command::make_event_choice(state, e, give ? uint8_t(1) : uint8_t(0));
			command::execute_pending_commands(state);
		}
		favor();
		if(goal_ready()) { // why the last step cannot be taken on this day
			++ready_days;
			too_strong += state.world.nation_get_upper_house(us, tsarists) >= 40.0f ? 1 : 0;
			for(auto& q : ui::requirements_of(state, *t, t->goal)) // whatever it costs by now
				too_poor += q.metric == "treasury" && !q.met ? 1 : 0;
		}
		if(focus_tree::running(state, us, *t) < 0) {
			if(!own_money)
				state.world.nation_set_treasury(us, 1000000.0f);
			s = look();
			auto times = focus_tree::timings(state, us, *t, s, 0);
			int32_t best = -1;
			auto rank = [&](int32_t i) { return std::min(times[i].days, int32_t(t->boxes[i].closes.value) - t->boxes[i].days - int32_t(state.current_date.value)); };
			for(size_t i = 0; i < s.size(); ++i) {
				if(s[i] == status::available && (t->boxes[i].reveal.empty() || parts.find('r') != std::string::npos) && !avoided(t->boxes[i].key) && (best < 0 || rank(int32_t(i)) < rank(best)))
					best = int32_t(i);
			}
			if(best < 0 && own_money) { // would anything begin if only there were money?
				for(size_t i = 0; i < s.size(); ++i) {
					if(s[i] != status::waiting && s[i] != status::available)
						continue;
					bool only_money = false, other = false;
					for(auto& q : ui::requirements_of(state, *t, int32_t(i))) {
						if(!q.met)
							(q.metric == "treasury" ? only_money : other) = true;
					}
					if(only_money && !other && state.current_date >= t->boxes[i].opens && state.current_date <= t->boxes[i].closes) {
						++short_of_money;
						break;
					}
				}
			}
			if(best >= 0) {
				command::take_decision(state, us, t->boxes[best].start);
				command::execute_pending_commands(state);
				check(focus_tree::running(state, us, *t) == best, day() + " begins " + t->boxes[best].key + ", " + (times[best].days == focus_tree::no_hurry ? std::string("no deadline") : std::to_string(times[best].days) + " days to spare"));
			} else {
				++idle;
			}
		}
		state.single_game_tick();
	}
	int32_t done = 0;
	for(auto& b : t->boxes) {
		done += focus_tree::is_done(state, us, b) ? 1 : 0;
		if(second && (flag(b.missed_flag) || flag(b.late_flag)))
			check(false, b.key + (flag(b.late_flag) ? " was late" : " was missed"));
	}
	if(second) {
		std::string left; // what the scenes on the way have set
		for(uint32_t i = 0; i < state.national_definitions.flag_variable_names.size(); ++i) {
			dcon::national_flag_id f{ dcon::national_flag_id::value_base_t(i) };
			auto name = std::string(state.to_string_view(state.national_definitions.flag_variable_names[f]));
			if(name.starts_with("foc_") && flag(f) && !name.ends_with("_done"))
				left += " " + name;
		}
		printf("  flags:%s\n", left.c_str());
	}
	if(second && t->goal >= 0) {
		bool reached = focus_tree::is_done(state, us, t->boxes[t->goal]);
		printf("  the end of the question: %s. %d days it could have begun but for the council or the treasury: Tsarists too strong on %d, too poor on %d. Days without any project for want of money: %d\n", reached ? "reached" : "NOT reached", ready_days, too_strong, too_poor, short_of_money);
		if(parts.find('e') != std::string::npos)
			check(reached, t->boxes[t->goal].key + " is done");
	}
	check(done >= 40 || !second || own_money || quick, "a careful player finishes " + std::to_string(done) + " projects and waits " + std::to_string(idle) + " days");
	// 4: late, missed and repaired (only when asked for)
	if(parts.find('4') != std::string::npos) {
		auto find = [&](std::string const& name) {
			for(size_t i = 0; i < t->boxes.size(); ++i) {
				if(t->boxes[i].key == "foc_" + t->id + "_" + name)
					return int32_t(i);
			}
			return 0;
		};
		auto until = [&](int32_t y, int32_t m, int32_t d) {
			sys::date to(sys::year_month_day{ y, uint16_t(m), uint16_t(d) }, state.start_date);
			while(state.current_date < to)
				state.single_game_tick();
		};
		auto start = [&](int32_t i) {
			state.world.nation_set_treasury(us, 1000000.0f);
			command::take_decision(state, us, t->boxes[i].start);
			command::execute_pending_commands(state);
			check(focus_tree::running(state, us, *t) == i, day() + " begins " + t->boxes[i].key);
		};
		auto has_modifier = [&](std::string_view name) {
			for(auto& m : state.world.nation_get_current_modifiers(us)) {
				if(text::produce_simple_string(state, state.world.modifier_get_name(m.mod_id)) == name)
					return true;
			}
			return false;
		};
		until(1842, 3, 1);
		auto silver = find("silver_rouble"), again = find("silver_again"), road = find("iron_road");
		check(look()[silver] == status::missed && has_modifier("Paper money"), "the silver rouble is missed and paper money hurts");
		start(again);
		until(1842, 9, 25);
		check(focus_tree::is_done(state, us, t->boxes[again]) && !has_modifier("Paper money"), "repaired: paper money no longer hurts");
		until(1842, 12, 10);
		start(road);
		until(1843, 2, 10);
		check(look()[road] == status::running, "the road still runs after its deadline and is not missed");
		until(1843, 3, 1);
		check(focus_tree::is_done(state, us, t->boxes[road]) && flag(t->boxes[road].late_flag) && !flag(t->boxes[road].missed_flag) && has_modifier("Investors in doubt"), "it came late, and that has its price");
		until(1844, 3, 1);
		check(has_modifier("The question nobody answered"), "nobody answered the peasants");
	}
	// 5: somebody else does it, before, during and after our own work
	if(parts.find('5') != std::string::npos) {
		auto find = [&](std::string const& name) {
			for(size_t i = 0; i < t->boxes.size(); ++i) {
				if(t->boxes[i].key == "foc_" + t->id + "_" + name)
					return int32_t(i);
			}
			return 0;
		};
		auto named = [&](std::string_view name) {
			for(uint32_t i = 0; i < state.national_definitions.flag_variable_names.size(); ++i) {
				dcon::national_flag_id f{ dcon::national_flag_id::value_base_t(i) };
				if(state.to_string_view(state.national_definitions.flag_variable_names[f]) == name)
					return f;
			}
			return dcon::national_flag_id{};
		};
		auto set = [&](std::string const& name) { state.world.nation_set_flag_variables(us, named(name), true); };
		auto begin_box = [&](int32_t i) { effect::execute(state, state.world.decision_get_effect(t->boxes[i].start), trigger::to_generic(us), trigger::to_generic(us), 0, 0, 0); };
		auto wait = [&](int32_t d) {
			for(; d > 0; --d)
				state.single_game_tick();
		};
		auto lasting = [&]() {
			std::vector<float> r;
			for(auto& f : t->factions)
				r.push_back(f.lasting ? state.world.nation_get_variables(us, f.lasting) : 0.0f);
			return r;
		};
		auto busy = named("foc_" + t->id + "_busy");
		auto freedom = find("end_serfdom"), fleet = find("black_sea_fleet"), rails = find("rails_moscow"), late = find("rails_late"), crown = find("crown_builds"), investors = find("private_capital");
		begin(true); // abolition while ours runs
		wait(3);
		begin_box(freedom);
		wait(5);
		check(focus_tree::running(state, us, *t) == freedom, "freedom is under way");
		set("serfdom_abolished_generic");
		wait(40); // events without a call are looked at about once a month
		check(focus_tree::is_done(state, us, t->boxes[freedom]) && flag(t->boxes[freedom].forced_flag) && !flag(t->boxes[freedom].run_flag) && !flag(busy), "others end serfdom: ours stops and the slot is free");
		auto then = lasting();
		auto d0 = state.current_date;
		wait(200);
		begin_box(fleet); // the old clock of freedom strikes while this one runs
		wait(100);
		check(flag(t->boxes[fleet].run_flag) || focus_tree::is_done(state, us, t->boxes[fleet]), "another project goes on");
		wait(80);
		auto now = lasting();
		bool less = true;
		for(size_t i = 0; i < now.size(); ++i)
			less = less && std::abs(now[i]) <= std::abs(then[i]) + 1.5f; // the fleet moves nobody, and a year only takes away
		check(less, "the old clock pays nothing more");
		begin(true); // abolition while something else runs
		wait(3);
		begin_box(fleet);
		wait(3);
		set("serfdom_abolished_generic");
		wait(40); // events without a call are looked at about once a month
		check(focus_tree::running(state, us, *t) == fleet && flag(busy), "a project that has nothing to do with it is left alone");
		begin(true); // the railway: investors chosen, our deadline missed, then the other mod builds it while the repair runs
		wait(3);
		set("foc_rus_iron_road_done");
		set("foc_rus_private_capital_done");
		set("foc_rus_rails_moscow_missed");
		begin_box(late);
		wait(3);
		set("build_the_smr");
		wait(40); // events without a call are looked at about once a month
		check(focus_tree::is_done(state, us, t->boxes[rails]) && focus_tree::is_done(state, us, t->boxes[late]) && flag(t->boxes[late].forced_flag) && !flag(busy), "the line is open: the repair stops");
		check(!focus_tree::is_done(state, us, t->boxes[crown]) && focus_tree::is_done(state, us, t->boxes[investors]), "the investors keep what they paid for");
		begin(true); // the same, before the repair has begun
		wait(3);
		set("foc_rus_iron_road_done");
		set("foc_rus_private_capital_done");
		set("foc_rus_rails_moscow_missed");
		set("build_the_smr");
		wait(40); // events without a call are looked at about once a month
		auto k = state.world.decision_get_potential(t->boxes[late].start);
		sys::date in_time(sys::year_month_day{ 1852, 6, 1 }, state.start_date);
		auto today = state.current_date;
		state.current_date = in_time;
		check(!trigger::evaluate(state, k, trigger::to_generic(us), trigger::to_generic(us), 0), "nobody offers to finish a line that is open");
		state.world.nation_set_flag_variables(us, t->boxes[rails].done_flag, false);
		state.world.nation_set_flag_variables(us, named("build_the_smr"), false);
		check(trigger::evaluate(state, k, trigger::to_generic(us), trigger::to_generic(us), 0), "but a line that is not open can be finished");
		state.current_date = today;
		(void)d0;
	}
	// 3: the ai
	begin(false);
	while(third && state.current_date < end())
		state.single_game_tick();
	int32_t missed = 0;
	std::vector<std::string> counted; // rivals share one deadline
	done = 0;
	for(auto& b : t->boxes) {
		done += focus_tree::is_done(state, us, b) ? 1 : 0;
		if(flag(b.missed_flag) && std::find(counted.begin(), counted.end(), b.penalty_of) == counted.end()) {
			counted.push_back(b.penalty_of);
			++missed;
		}
		if(flag(b.missed_flag) || flag(b.late_flag))
			printf("  the ai %s %s\n", flag(b.late_flag) ? "was late with" : "missed", b.key.c_str());
	}
	check(done >= 20 || !third, "the ai finishes " + std::to_string(done) + " and misses " + std::to_string(missed) + " deadlines");
	printf("CLOCK RESULT %s\n", failed == 0 ? "passed" : "FAILED");
	return failed == 0 ? 0 : 1;
}

// Where the money of TAG goes, day by day, with a player who touches nothing. SET: ADMIN,INVEST,CONSTRUCTION,SOCIAL,STOCKPILE in percent, or -
inline int run_budget_test(sys::state& state, std::string const& tag, int32_t days, std::string const& set) {
	dcon::nation_id us;
	state.world.for_each_nation([&](dcon::nation_id n) {
		if(tag_of(state, n) == tag)
			us = n;
	});
	if(!us)
		return 1;
	state.local_player_nation = dcon::nation_id{};
	state.world.nation_set_is_player_controlled(us, true);
	int32_t v[6] = { -1, -1, -1, -1, -1, 0 };
	if(set != "-")
		sscanf(set.c_str(), "%d,%d,%d,%d,%d,%d", v, v + 1, v + 2, v + 3, v + 4, v + 5);
	economy::price_properties::commodity::ceiling = float(v[5]); // the last one: how many times its cost a good may reach
	auto apply = [&]() {
		if(v[0] >= 0) state.world.nation_set_administrative_spending(us, int8_t(v[0]));
		if(v[1] >= 0) state.world.nation_set_domestic_investment_spending(us, int8_t(v[1]));
		if(v[2] >= 0) state.world.nation_set_construction_spending(us, int8_t(v[2]));
		if(v[3] >= 0) state.world.nation_set_social_spending(us, int8_t(v[3]));
		if(v[4] >= 0) state.world.nation_set_stockpile_spending(us, int8_t(v[4]));
	};
	auto works = [&]() {
		int32_t ours = 0, privately = 0;
		economy::for_each_construction(state, [&](auto con) {
			if(economy::construction_get_controller(state, con) != us)
				return;
			if(economy::construction_is_privately_owned(state, con)) ++privately; else ++ours;
		});
		return std::to_string(ours) + " of the state, " + std::to_string(privately) + " private";
	};
	economy::set_starting_budget(state, us); // as a campaign does for a player
	apply();
	printf("BUDGET sliders: admin %d, military wages %d, education %d, social %d, investment %d, construction %d, stockpile %d, land %d, naval %d, overseas %d, subsidies %d, taxes %d/%d/%d\n", state.world.nation_get_administrative_spending(us),
		state.world.nation_get_military_spending(us), state.world.nation_get_education_spending(us), state.world.nation_get_social_spending(us), state.world.nation_get_domestic_investment_spending(us), state.world.nation_get_construction_spending(us), state.world.nation_get_stockpile_spending(us),
		state.world.nation_get_land_spending(us), state.world.nation_get_naval_spending(us), state.world.nation_get_overseas_spending(us), state.world.nation_get_subsidies_spending(us), state.world.nation_get_poor_tax(us), state.world.nation_get_middle_tax(us), state.world.nation_get_rich_tax(us));
	printf("day,treasury,change,admin,diplomacy,social,soldiers,education,investment,overseas,subsidy,construction,land,naval,stockpile,total  | constructions: %s\n", works().c_str());
	auto prices = [&](int32_t day) { // every good against its base price: in the capital, and over all markets, weighted by what is bought
		auto m = state.world.state_instance_get_market_from_local_market(state.world.province_get_state_membership(state.world.nation_get_capital(us)));
		printf("PRICES day %d: good, base, capital x, world median x, world supply, world demand\n", day);
		state.world.for_each_commodity([&](dcon::commodity_id c) {
			auto base = state.world.commodity_get_cost(c);
			if(base <= 0.0f || state.world.commodity_get_money_rgo(c))
				return;
			std::vector<float> all;
			float supply = 0.0f, demand = 0.0f;
			state.world.for_each_market([&](dcon::market_id k) {
				all.push_back(state.world.market_get_price(k, c) / base);
				supply += state.world.market_get_aggregated_supply_history(k, c);
				demand += state.world.market_get_aggregated_demand_history(k, c);
			});
			std::sort(all.begin(), all.end());
			printf("  PRICE %d %s, %.2f, %.2f, %.2f, %.1f, %.1f%s\n", day, text::produce_simple_string(state, state.world.commodity_get_name(c)).c_str(), base, state.world.market_get_price(m, c) / base, all.empty() ? 0.0f : all[all.size() / 2], supply, demand, state.world.commodity_get_is_available_from_start(c) ? "" : " (later)");
		});
	};
	prices(0);
	float before = state.world.nation_get_treasury(us);
	for(int32_t d = 0; d <= days; ++d) {
		if(d > 0 && d % 360 == 0)
			prices(d);
		auto t = state.world.nation_get_treasury(us);
		if(d < 30 || d % 30 == 0) {
			auto b = economy::national_budget::estimate_budget_detailed(state, us, economy::estimate_next_budget(state, us));
			printf("%d,%.0f,%+.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f%%%s\n", d, t, t - before, b.administration_wages.actual_spending, b.diplomacy.actual_spending, b.social.actual_spending, b.military_wages.actual_spending,
				b.education_wages.actual_spending, b.domestic_investments.actual_spending, b.overseas_penalty.actual_spending, b.subsidy.actual_spending, b.construction_supplies.actual_spending, b.military_supplies_land.actual_spending,
				b.military_supplies_navy.actual_spending, b.stockpile.actual_spending, b.total_actual_spending, state.world.nation_get_spending_level(us) * 100.0f, d % 30 == 0 ? ("  | " + works()).c_str() : "");
		}
		if(d % 15 == 0) { // the goods of the overseas upkeep, where they are bought
			auto m = state.world.state_instance_get_market_from_local_market(state.world.province_get_state_membership(state.world.nation_get_capital(us)));
			state.world.for_each_commodity([&](dcon::commodity_id c) {
				if(state.world.commodity_get_overseas_penalty(c))
					printf("    overseas: %d provinces of %d, %s price %.3f (base %.3f), supply %.2f, demand %.2f, bought %.0f%%\n", state.world.nation_get_owned_province_count(us) - state.world.nation_get_central_province_count(us), state.world.nation_get_owned_province_count(us),
						text::produce_simple_string(state, state.world.commodity_get_name(c)).c_str(), state.world.market_get_price(m, c), state.world.commodity_get_cost(c), state.world.market_get_aggregated_supply_history(m, c), state.world.market_get_aggregated_demand_history(m, c),
						state.world.market_get_actual_probability_to_buy(m, c) * 100.0f);
			});
		}
		before = t;
		apply();
		state.single_game_tick();
	}
	return 0;
}

inline int run_garrison_test(sys::state& state, std::string const& tag, std::string const& enemy, int days) {
	dcon::nation_id us, them;
	if(!begin_orders_test(state, tag, enemy, us, them))
		return 1;
	std::vector<dcon::province_id> border, coast;
	for(auto pc : state.world.nation_get_province_control(us)) {
		auto p = pc.get_province();
		if(p.get_is_coast())
			coast.push_back(p);
		for(auto adj : p.get_province_adjacency_as_connected_provinces()) {
			auto o = adj.get_connected_provinces(adj.get_connected_provinces(0) == p ? 1 : 0);
			if(o.get_nation_from_province_control() == them && (adj.get_type() & (province::border::impassible_bit | province::border::coastal_bit)) == 0) {
				border.push_back(p);
				break;
			}
		}
	}
	auto& chosen = border.empty() ? coast : border;
	if(chosen.empty()) {
		printf("GARRISON nothing to guard\n");
		return 1;
	}
	std::vector<std::pair<float, dcon::army_id>> by_distance;
	for(auto a : military::fronts::list_free_armies(state)) {
		auto at = state.world.army_get_location_from_army_location(a);
		by_distance.emplace_back(at == chosen[0] ? 0.0f : province::direct_distance_km(state, at, chosen[0]), a);
	}
	std::sort(by_distance.begin(), by_distance.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
	std::vector<dcon::army_id> units;
	for(size_t i = 0; i < by_distance.size() && i < 10; ++i)
		units.push_back(by_distance[i].second);
	auto f = military::fronts::create_army(state, units);
	if(!military::fronts::set_garrison(state, f, chosen)) {
		printf("GARRISON order refused\n");
		return 1;
	}
	printf("GARRISON %d units, %d states, %d provinces, has_line=%d marshal_possible=%d executable=%d front_line=%d\n", int(units.size()), int(state.world.battle_front_get_fallback_line(f).size()),
		int(military::fronts::garrison_area(state, f).size()), int(military::fronts::has_line(state, f)), int(military::fronts::can_have_marshal(state, f)),
		int(military::fronts::can_execute(state, f)), int(military::fronts::compute_front_line(state, f).size()));

	std::unordered_map<int32_t, dcon::province_id> going_to;
	std::unordered_map<int32_t, bool> was_fighting;
	int32_t moves = 0, battles = 0, best_held = 0;
	for(int d = 0; d < days && state.world.battle_front_is_valid(f); ++d) {
		military::fronts::update_all(state);
		command::execute_pending_commands(state);
		for(auto a : military::fronts::list_armies(state, f)) {
			auto path = state.world.army_get_path(a);
			auto to = path.size() > 0 ? path[0] : dcon::province_id{};
			if(to && going_to[a.index()] != to)
				++moves;
			going_to[a.index()] = to;
		}
		state.single_game_tick();
		if(!state.world.battle_front_is_valid(f))
			break;
		for(auto a : military::fronts::list_armies(state, f)) {
			bool fighting = bool(state.world.army_get_battle_from_army_battle_participation(a));
			battles += fighting && !was_fighting[a.index()] ? 1 : 0;
			was_fighting[a.index()] = fighting;
		}
		auto g = military::fronts::get_garrison_state(state, f);
		best_held = std::max(best_held, g.held);
		if(d % 10 == 0) {
			int32_t lost = 0;
			for(auto p : military::fronts::garrison_area(state, f))
				lost += state.world.province_get_nation_from_province_control(p) == us ? 0 : 1;
			printf("DAY %d posts=%d/%d area=%d lost=%d fighting=%d hunting=%d retaking=%d enemy=%.1f battles=%d moves=%d at_war=%d\n", d, g.held, g.posts, g.provinces, lost, g.fighting, g.hunting,
				g.retaking, g.enemy_strength, battles, moves, int(military::are_at_war(state, us, them)));
			for(auto p : military::fronts::garrison_posts(f)) {
				int32_t here = 0;
				for(auto a : military::fronts::list_armies(state, f))
					here += state.world.army_get_location_from_army_location(a) == p ? 1 : 0;
				printf("  %s: %d\n", province_label(state, p).c_str(), here);
			}
			fflush(stdout);
		}
	}
	printf("GARRISON RESULT best_held=%d battles=%d moves=%d\n", best_held, battles, moves);
	auto describe = [&]() {
		std::string r;
		state.world.for_each_battle_front([&](dcon::battle_front_id o) {
			r += "garrison " + std::to_string(int(military::fronts::is_garrison(state, o))) + " options " + std::to_string(int(state.world.battle_front_get_stance(o)))
				+ " area " + std::to_string(military::fronts::garrison_area(state, o).size()) + " units " + std::to_string(military::fronts::list_armies(state, o).size()) + "; ";
		});
		return r;
	};
	auto before = describe();
	sys::write_save_file(state, sys::save_type::normal, "garrison test", "garrison_test");
	if(state.world.battle_front_is_valid(f))
		state.world.delete_battle_front(f);
	bool loaded = sys::try_read_save_file(state, NATIVE("garrison_test.bin")).has_value();
	auto after = describe();
	printf("GARRISON SAVE loaded=%d identical=%d\n  %s\n", int(loaded), int(before == after), after.c_str());
	return best_held > 0 && loaded && before == after ? 0 : 1;
}

// -headless -fleet-test TAG ENEMY DAYS: the largest fleet of TAG patrols off its best port, the second one blockades the nearest coast of
// ENEMY. With a single fleet, it does the one until half time and then the other. Exits with 1 if none of them ever reached its station.
inline int run_fleet_test(sys::state& state, std::string const& tag, std::string const& enemy, int days) {
	dcon::nation_id us, them;
	if(!begin_orders_test(state, tag, enemy, us, them))
		return 1;
	auto size_of = [&](dcon::navy_id n) {
		auto m = state.world.navy_get_navy_membership(n);
		return int32_t(m.end() - m.begin());
	};
	std::vector<dcon::navy_id> navies;
	for(auto nc : state.world.nation_get_navy_control(us))
		navies.push_back(nc.get_navy());
	std::sort(navies.begin(), navies.end(), [&](dcon::navy_id a, dcon::navy_id b) { return size_of(a) != size_of(b) ? size_of(a) > size_of(b) : a.index() < b.index(); });
	dcon::province_id home; // the port with the largest base
	int32_t best_base = -1;
	for(auto pc : state.world.nation_get_province_control(us)) {
		auto p = pc.get_province().id;
		auto base = int32_t(state.world.province_get_building_level(p, uint8_t(economy::province_building_type::naval_base)));
		if(state.world.province_get_port_to(p) && base > best_base) {
			best_base = base;
			home = p;
		}
	}
	if(navies.empty() || !home) {
		printf("FLEET no fleet or no port\n");
		return 1;
	}
	std::vector<dcon::province_id> route{ state.world.province_get_port_to(home) };
	for(size_t i = 0; i < route.size() && route.size() < 4; ++i) {
		for(auto adj : state.world.province_get_province_adjacency_as_connected_provinces(route[i])) {
			auto o = adj.get_connected_provinces(adj.get_connected_provinces(0) == route[i] ? 1 : 0).id;
			if(route.size() < 4 && o.index() >= state.province_definitions.first_sea_province.index() && std::find(route.begin(), route.end(), o) == route.end())
				route.push_back(o);
		}
	}
	dcon::province_id target;
	float nearest = 1000000.0f;
	for(auto pc : state.world.nation_get_province_control(them)) {
		auto p = pc.get_province().id;
		if(auto d = province::direct_distance_km(state, p, home); state.world.province_get_port_to(p) && d < nearest) {
			nearest = d;
			target = p;
		}
	}
	bool patrolling = military::fleets::set_patrol(state, { navies[0] }, route);
	bool blockading = navies.size() > 1 && military::fleets::set_blockade(state, { navies[1] }, { target });
	printf("FLEET patrol off %s with %d points ordered=%d, blockade of %s ordered=%d\n", province_label(state, home).c_str(), int(route.size()), int(patrolling), province_label(state, target).c_str(), int(blockading));

	static constexpr char const* activities[] = { "waiting", "sailing", "on station", "engaging", "fighting", "retreating", "to port", "repairing", "sheltering", "following", "by hand", "carrying", "invading" };
	using military::fleets::activity;
	std::unordered_map<int32_t, activity> last;
	int32_t engagements = 0, repairs = 0, on_station = 0, most_blockaded = 0;
	for(int d = 0; d < days; ++d) {
		if(d == days / 2 && !blockading)
			blockading = military::fleets::set_blockade(state, { navies[0] }, { target });
		military::fronts::update_all(state);
		for(auto n : navies) {
			auto s = military::fleets::get_state(state, n);
			if(s.kind == military::fleets::order::none)
				continue;
			engagements += s.doing == activity::fighting && last[n.index()] != activity::fighting ? 1 : 0;
			repairs += s.doing == activity::repairing && last[n.index()] != activity::repairing ? 1 : 0;
			on_station += s.doing == activity::on_station ? 1 : 0;
			last[n.index()] = s.doing;
		}
		command::execute_pending_commands(state);
		state.single_game_tick();
		int32_t blockaded = 0, ports = 0;
		for(auto pc : state.world.nation_get_province_control(them)) {
			if(state.world.province_get_port_to(pc.get_province())) {
				++ports;
				blockaded += military::province_is_blockaded(state, pc.get_province()) ? 1 : 0;
			}
		}
		most_blockaded = std::max(most_blockaded, blockaded);
		if(d % 10 == 0) {
			printf("DAY %d enemy ports blockaded=%d/%d engagements=%d repairs=%d at_war=%d\n", d, blockaded, ports, engagements, repairs, int(military::are_at_war(state, us, them)));
			for(auto n : navies) {
				auto s = military::fleets::get_state(state, n);
				if(s.kind != military::fleets::order::none)
					printf("  fleet %d (%d ships, strength %.2f) order %d in %s: %s %s\n", n.index(), size_of(n), military::unit_get_strength(state, n) / float(std::max(1, size_of(n))), int(s.kind),
						province_label(state, state.world.navy_get_location_from_navy_location(n)).c_str(), activities[int(s.doing)], province_label(state, s.place).c_str());
			}
			fflush(stdout);
		}
	}
	printf("FLEET RESULT days_on_station=%d engagements=%d repairs=%d most_ports_blockaded=%d\n", on_station, engagements, repairs, most_blockaded);
	{ // the orders are in the save, and the fleets know what they were doing
		auto orders = military::fleets::write(state);
		sys::write_save_file(state, sys::save_type::normal, "fleet test", "fleet_test");
		military::fleets::forget();
		bool gone = !military::fleets::any_orders();
		bool loaded = sys::try_read_save_file(state, NATIVE("fleet_test.bin")).has_value();
		bool same = military::fleets::write(state) == orders && !orders.empty();
		printf("FLEET SAVE forgotten=%d loaded=%d identical=%d, %d bytes\n", int(gone), int(loaded), int(same), int(orders.size()));
		if(!gone || !loaded || !same)
			return 1;
	}
	return on_station > 0 ? 0 : 1;
}

} // namespace headless
