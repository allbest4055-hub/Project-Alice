#include "gui_kit.hpp"
#include "explain.hpp"
#include "gui_element_types.hpp"
#include "simple_fs.hpp"
#include "sound.hpp"
#include "system_state.hpp"
#include <algorithm>
#include <cmath>

namespace ui::kit {

palette const look{};

ogl::color3f color_of(tone t) {
	switch(t) {
	case tone::dim: return look.dim;
	case tone::gold: return look.gold;
	case tone::good: return look.good;
	case tone::warn: return look.warn;
	case tone::bad: return look.bad;
	default: return look.words;
	}
}
void fill(sys::state const& state, float x, float y, float w, float h, ogl::color3f c, float alpha) {
	ogl::render_alpha_colored_rect(state, x, y, w, h, c.r, c.g, c.b, alpha);
}
void frame(sys::state const& state, float x, float y, float w, float h, ogl::color3f edge, ogl::color3f inside) {
	fill(state, x, y, w, h, edge);
	fill(state, x + 1.0f, y + 1.0f, w - 2.0f, h - 2.0f, inside);
}

// ---------------------------------------------------------------- what the player prefers

static constexpr auto preferences_file = NATIVE("interface_kit.txt");
preferences& prefs() {
	static preferences p = []() {
		preferences fresh;
		fresh.load();
		return fresh;
	}();
	return p;
}
void preferences::load() {
	auto f = simple_fs::open_file(simple_fs::get_or_create_settings_directory(), preferences_file);
	if(!f)
		return;
	auto c = simple_fs::view_contents(*f);
	std::string all(c.data, c.data + c.file_size);
	size_t at = 0;
	while(at < all.size()) {
		auto end = std::min(all.find('\n', at), all.size());
		auto line = all.substr(at, end - at);
		at = end + 1;
		char name[64] = {};
		float v = 0.0f;
		int32_t i = 0;
		place p;
		if(sscanf(line.c_str(), "text %f", &v) == 1)
			text = std::clamp(v, 1.0f, 1.5f);
		else if(sscanf(line.c_str(), "delay %d", &i) == 1)
			delay = std::clamp(i, 0, 3000);
		else if(sscanf(line.c_str(), "window %63s %d %d %d %d", name, &p.x, &p.y, &p.w, &p.h) == 5)
			places[name] = p;
	}
	++revision;
}
void preferences::save() {
	auto s = "text " + std::to_string(text) + "\ndelay " + std::to_string(delay) + "\n";
	for(auto& [name, p] : places)
		s += "window " + name + " " + std::to_string(p.x) + " " + std::to_string(p.y) + " " + std::to_string(p.w) + " " + std::to_string(p.h) + "\n";
	simple_fs::write_file(simple_fs::get_or_create_settings_directory(), preferences_file, s.data(), uint32_t(s.size()));
}
void preferences::reset_layout() {
	places.clear();
	text = 1.0f;
	delay = 450;
	++revision;
	save();
}
void preferences::next_text_size() {
	text = text < 1.1f ? 1.25f : text < 1.4f ? 1.5f : 1.0f;
	++revision;
	save();
}

// ---------------------------------------------------------------- numbers

static std::string grouped(int64_t v) {
	auto s = std::to_string(v < 0 ? -v : v);
	for(int32_t i = int32_t(s.size()) - 3; i > 0; i -= 3)
		s.insert(size_t(i), ",");
	return s;
}
std::string exact_money(float v) {
	auto n = int64_t(std::floor(double(v))); // never more than there is: with £29,999.75 something for £30,000 cannot be bought
	return (n < 0 ? "-£" : "£") + grouped(n);
}
std::string share(float v) {
	return text::format_float(v, 1) + "%";
}
std::string share(float v, float limit) {
	auto s = share(v);
	if(v != limit && s == share(limit)) { // rounded onto the limit: the difference is what matters here
		for(size_t digits = 2; digits <= 4; ++digits) {
			auto finer = text::format_float(v, digits);
			if(finer != text::format_float(limit, digits))
				return finer + "%";
		}
		return std::string(v < limit ? "<" : ">") + s; // closer than any digits show
	}
	return s;
}
std::string exact(history::unit u, float v) {
	switch(u) {
	case history::unit::money: return exact_money(v);
	case history::unit::percent: return share(v);
	default: return grouped(int64_t(std::llround(double(v))));
	}
}
std::string change(history::unit u, float v) {
	std::string sign = v > 0.0f ? "+" : "";
	switch(u) {
	case history::unit::money: return sign + exact_money(v);
	case history::unit::percent: return sign + text::format_float(v, 1);
	default: return sign + (v < 0.0f ? "-" : "") + grouped(int64_t(std::llround(double(v))));
	}
}
std::string day(sys::state& state, uint16_t value) {
	sys::date d;
	d.value = value;
	return text::date_to_string(state, d);
}

// ---------------------------------------------------------------- words

static uint16_t font_of(sys::state& state, face f) {
	bool head = f == face::heading || f == face::title;
	return text::make_font_id(state, head, std::min(63.0f, std::round(look.size[int32_t(f)] * prefs().text) * (head ? 1.34f : 1.0f)));
}
float line_height(sys::state& state, face f) {
	return float(state.font_collection.line_height(state, font_of(state, f)));
}
static void measure(sys::state& state, label& l) {
	l.w = 0.0f;
	for(auto& t : l.lines.contents)
		l.w = std::max(l.w, t.x + float(t.width));
	l.h = float(l.lines.number_of_lines) * float(state.font_collection.line_height(state, l.font));
}
void label::write(sys::state& state, std::string const& s, face f, float width, bool centered) {
	auto id = font_of(state, f);
	if(s == written && id == font && width == limit)
		return;
	written = s;
	font = id;
	limit = width;
	lines = text::layout{};
	if(s.empty()) {
		w = h = 0.0f;
		return;
	}
	auto contents = text::create_endless_layout(state, lines, text::layout_parameters{ 0, 0, int16_t(width), 30000, id, 0, centered ? text::alignment::center : text::alignment::left, text::text_color::white, false });
	auto box = text::open_layout_box(contents);
	text::add_unparsed_text_to_layout_box(state, contents, box, s);
	text::close_layout_box(contents, box);
	measure(state, *this);
}
void label::write(sys::state& state, std::function<void(text::endless_layout&)> const& content, face f, float width) {
	font = font_of(state, f);
	limit = width;
	written.clear();
	lines = text::layout{};
	auto contents = text::create_endless_layout(state, lines, text::layout_parameters{ 0, 0, int16_t(width), 30000, font, 0, text::alignment::left, text::text_color::white, false });
	content(contents);
	measure(state, *this);
}
void label::draw(sys::state& state, float x, float y, ogl::color3f c, bool own_colors) {
	for(auto& t : lines.contents) {
		auto color = own_colors && t.color != text::text_color::white && t.color != text::text_color::black ? get_text_color(state, t.color) : c;
		render_text_chunk(state, t, x + t.x, y + float(t.y), font, color, ogl::color_modification::none);
	}
}

// ---------------------------------------------------------------- charts

void chart::fit() {
	first = 0xffff;
	last = 0;
	low = 1e30f;
	high = -1e30f;
	for(auto& l : lines) {
		for(auto& p : l.data.points) {
			first = std::min(first, p.day);
			last = std::max(last, p.day);
			low = std::min(low, p.value);
			high = std::max(high, p.value);
		}
	}
	steps.clear();
	if(low > high) {
		low = 0.0f;
		high = 1.0f;
		return;
	}
	auto spread = high - low;
	if(spread < std::max(std::abs(high) * 0.001f, 0.1f)) // flat: a line in the middle and no mountains out of nothing
		spread = std::max(std::abs(high) * 0.1f, 1.0f);
	auto raw = spread / 4.0f;
	auto size = std::pow(10.0f, std::floor(std::log10(raw)));
	auto step = raw / size <= 1.0f ? size : raw / size <= 2.0f ? 2.0f * size : raw / size <= 5.0f ? 5.0f * size : 10.0f * size;
	auto middle = (low + high) / 2.0f;
	low = std::floor(std::min(low, middle - spread / 2.0f) / step) * step;
	high = std::ceil(std::max(high, middle + spread / 2.0f) / step) * step;
	if(unit != history::unit::money)
		low = std::max(low, 0.0f);
	for(auto v = low; v <= high + step * 0.01f && steps.size() < 12; v += step)
		steps.push_back(v);
}
static std::string axis_words(history::unit u, float v) {
	if(u == history::unit::percent)
		return text::format_float(v, v == std::floor(v) ? 0 : 1) + "%";
	if(u == history::unit::money)
		return exact_money(v);
	return text::prettify(int64_t(v));
}

// ---------------------------------------------------------------- a page from top to bottom

piece& sheet::add(piece::kind k, std::string id, float h) {
	pieces.push_back(piece{});
	auto& p = pieces.back();
	p.what = k;
	p.id = std::move(id);
	p.y = at;
	p.w = width;
	p.h = h;
	at += h;
	return p;
}
void sheet::words(std::string const& s, face f, tone t, bool centered) {
	label l;
	l.write(state, s, f, width, centered);
	auto& p = add(piece::kind::words, {}, l.h);
	p.a = std::move(l);
	p.color = t;
	gap(look.gap * 0.5f);
}
void sheet::rich(std::function<void(text::endless_layout&)> const& content, face f) {
	label l;
	l.write(state, content, f, width);
	if(l.lines.contents.empty())
		return;
	auto& p = add(piece::kind::words, {}, l.h);
	p.a = std::move(l);
	p.rich = true;
	gap(look.gap * 0.5f);
}
bool sheet::rich_section(std::string const& title, std::function<void(text::endless_layout&)> const& content, face f) {
	label l;
	l.write(state, content, f, width);
	bool any = false;
	for(auto& c : l.lines.contents)
		any = any || c.width > 0;
	if(!any) // a heading with nothing under it only raises questions
		return false;
	section(title);
	rich(content, f);
	return true;
}
void sheet::section(std::string const& s) {
	gap();
	words(s, face::small, tone::gold);
	auto& p = add(piece::kind::rule, {}, 1.0f);
	p.color = tone::dim;
	gap();
}
void sheet::row(std::string id, std::string const& name, std::string const& value, std::string const& rule, std::string const& verdict, tone t, std::string subject) {
	constexpr float between = 12.0f;
	label v, r, d;
	d.write(state, verdict, face::body);
	v.write(state, value, face::body);
	r.write(state, rule, face::small, width);
	auto rest = width - 12.0f - d.w - v.w - r.w - 3.0f * between;
	auto comfortable = 120.0f * prefs().text;
	label n;
	n.write(state, name, face::body, 2000.0f);
	bool stacked = rest < std::min(n.w, comfortable);
	auto line = line_height(state, face::body);
	float h;
	if(!stacked) {
		n.write(state, name, face::body, std::max(rest, 40.0f));
		h = std::max(n.h, line);
	} else {
		n.write(state, name, face::body, std::max(60.0f, width - 12.0f - v.w - between));
		r.write(state, rule, face::small, std::max(60.0f, width - 12.0f - d.w - between));
		h = std::max(n.h, line) + std::max({ r.h, d.h, 0.0f });
	}
	auto& p = add(piece::kind::row, std::move(id), h + 6.0f);
	p.a = std::move(n);
	p.b = std::move(v);
	p.c = std::move(r);
	p.d = std::move(d);
	p.color = t;
	p.subject = std::move(subject);
	p.stacked = stacked;
	gap(2.0f);
}
void sheet::buttons(std::vector<button> const& all, bool as_tabs) {
	auto h = line_height(state, face::small) + 12.0f;
	float x = 0.0f;
	for(auto& b : all) {
		label l;
		l.write(state, b.words, face::small, width - 20.0f);
		auto mark = b.has_swatch ? 16.0f : 0.0f;
		auto w = std::min(width, l.w + 22.0f + mark);
		if(x > 0.0f && x + w > width) {
			x = 0.0f;
			at += h + look.gap;
		}
		auto keep = at;
		auto& p = add(piece::kind::button, b.id, std::max(h, l.h + 10.0f));
		at = keep;
		p.x = x;
		p.w = w;
		p.a = std::move(l);
		p.run = b.run;
		p.enabled = b.enabled;
		p.why = b.why;
		p.primary = b.primary;
		p.selected = b.selected;
		p.tab = as_tabs;
		p.has_swatch = b.has_swatch;
		p.swatch = b.swatch;
		x += w + look.gap;
	}
	if(!all.empty())
		at += h;
	gap();
}
void sheet::wide_button(button const& b) {
	label l;
	l.write(state, b.words, face::body, width - 16.0f, true);
	auto& p = add(piece::kind::button, b.id, l.h + 14.0f);
	p.a = std::move(l);
	p.run = b.run;
	p.enabled = b.enabled;
	p.why = b.why;
	p.primary = b.primary;
	p.selected = b.selected;
	p.tab = false;
	p.stacked = true; // its words fill the whole width
	gap();
}
void sheet::progress(float part, tone t) {
	auto& p = add(piece::kind::bar, {}, 8.0f);
	p.part = std::clamp(part, 0.0f, 1.0f);
	p.color = t;
	gap();
}
void sheet::emblem(int32_t icon, float side, bool faded) {
	auto& p = add(piece::kind::emblem, {}, side);
	p.x = (width - side) / 2.0f;
	p.w = side;
	p.icon = icon;
	p.faded = faded;
	gap();
}
void sheet::graph(std::shared_ptr<chart> c, float h) {
	auto& p = add(piece::kind::chart, "chart", h);
	p.graph = std::move(c);
	gap();
}

// ---------------------------------------------------------------- showing it

float surface::view_height() const {
	return std::max(10.0f, float(base_data.size.y) - top() - 2.0f * look.pad - (foot_height > 0.0f ? foot_height + look.gap : 0.0f));
}
void surface::clamp_scroll() {
	scroll = std::clamp(scroll, 0.0f, std::max(0.0f, body_height - view_height()));
}
float surface::y_of(size_t i) const {
	if(i < body_count)
		return top() + look.pad + pieces[i].y - scroll;
	return float(base_data.size.y) - look.pad - foot_height + pieces[i].y;
}
void surface::rebuild(sys::state& state) {
	bool scrolls_now = body_height > view_height();
	std::string over = hovered >= 0 && hovered < int32_t(pieces.size()) ? pieces[hovered].id : std::string();
	auto width = float(base_data.size.x) - 2.0f * look.pad;
	for(int32_t i = 0; i < 2; ++i) { // the second time if a scroll bar takes room, or no longer does
		sheet foot(state, width);
		build_foot(state, foot);
		foot_height = foot.height();
		sheet body(state, width - (scrolls_now ? 12.0f : 0.0f));
		build(state, body);
		body_height = body.height();
		body_count = body.pieces.size();
		pieces = std::move(body.pieces);
		for(auto& p : foot.pieces)
			pieces.push_back(std::move(p));
		if((body_height > view_height()) == scrolls_now)
			break;
		scrolls_now = !scrolls_now;
	}
	hovered = -1;
	for(size_t i = 0; i < pieces.size() && !over.empty(); ++i) {
		if(pieces[i].id == over)
			hovered = int32_t(i);
	}
	built_with = prefs().revision;
	built_for = base_data.size;
	clamp_scroll();
}
void surface::on_update(sys::state& state) noexcept {
	if(is_visible())
		rebuild(state);
}
int32_t surface::piece_at(int32_t x, int32_t y) const {
	auto px = float(x) - look.pad;
	auto low = top() + look.pad;
	auto high = low + view_height();
	for(size_t i = 0; i < pieces.size(); ++i) {
		auto& p = pieces[i];
		if(!p.live())
			continue;
		if(i < body_count && (float(y) < low || float(y) >= high))
			continue; // scrolled out of sight
		auto py = y_of(i);
		if(px >= p.x && px < p.x + p.w && float(y) >= py && float(y) < py + p.h)
			return int32_t(i);
	}
	return -1;
}
std::string surface::hovered_subject() const {
	return hovered >= 0 && hovered < int32_t(pieces.size()) ? pieces[hovered].subject : std::string();
}
message_result surface::on_mouse_move(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept {
	auto now = piece_at(x, y);
	if(now != hovered) {
		hovered = now;
		hovered_since = std::chrono::steady_clock::now();
	}
	if(now >= 0 && pieces[now].what == piece::kind::chart) {
		auto& p = pieces[now];
		auto left = 80.0f * prefs().text;
		auto share_of = std::clamp((float(x) - look.pad - p.x - left) / std::max(1.0f, p.w - left - 8.0f), 0.0f, 1.0f);
		p.graph->picked_day = int32_t(std::lround(float(p.graph->first) + share_of * float(p.graph->last - p.graph->first)));
	}
	return message_result::consumed;
}
message_result surface::on_scroll(sys::state& state, int32_t x, int32_t y, float amount, sys::key_modifiers mods) noexcept {
	scroll -= amount * 48.0f;
	clamp_scroll();
	hovered = piece_at(x, y);
	return message_result::consumed; // never the map behind it
}
message_result surface::on_lbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept {
	auto i = piece_at(x, y);
	if(i < 0)
		return message_result::consumed;
	auto& p = pieces[i];
	focus = p.id;
	if(p.what == piece::kind::button) {
		if(p.enabled && p.run) {
			sound::play_interface_sound(state, sound::get_click_sound(state), state.user_settings.interface_volume * state.user_settings.master_volume);
			auto run = p.run; // it may build the page anew
			run(state);
		}
	} else if(!p.subject.empty()) {
		explain::open(state, *this, level, p.subject, true);
	}
	return message_result::consumed;
}
void surface::tooltip_position(sys::state& state, int32_t x, int32_t y, int32_t& ident, urect& subrect) noexcept {
	auto i = piece_at(x, y);
	ident = i;
	auto at = get_absolute_location(state, *this);
	if(i >= 0) {
		subrect.top_left = xy_pair{ int16_t(at.x + int32_t(look.pad + pieces[i].x)), int16_t(at.y + int32_t(y_of(i))) };
		subrect.size = xy_pair{ int16_t(pieces[i].w), int16_t(pieces[i].h) };
	} else {
		subrect.top_left = at;
		subrect.size = base_data.size;
	}
}
void surface::update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept {
	auto i = piece_at(x, y);
	if(i < 0 || pieces[i].enabled || pieces[i].why.empty())
		return;
	auto box = text::open_layout_box(contents);
	text::add_to_layout_box(state, contents, box, pieces[i].why, text::text_color::white);
	text::close_layout_box(contents, box);
}
void surface::bring_into_view(size_t i) {
	if(i >= body_count)
		return;
	if(pieces[i].y < scroll)
		scroll = pieces[i].y;
	if(pieces[i].y + pieces[i].h > scroll + view_height())
		scroll = pieces[i].y + pieces[i].h - view_height();
	clamp_scroll();
}
bool surface::key(sys::state& state, sys::virtual_key k, sys::key_modifiers mods) {
	int32_t now = -1;
	for(size_t i = 0; i < pieces.size() && !focus.empty(); ++i) {
		if(pieces[i].id == focus && pieces[i].live())
			now = int32_t(i);
	}
	auto move = [&](int32_t by) {
		auto n = int32_t(pieces.size());
		for(int32_t i = 1; i <= n; ++i) {
			auto at = ((now < 0 ? (by > 0 ? -1 : 0) : now) + by * i) % n;
			at = at < 0 ? at + n : at;
			if(pieces[at].live() && !pieces[at].id.empty()) {
				focus = pieces[at].id;
				bring_into_view(size_t(at));
				return;
			}
		}
	};
	switch(k) {
	case sys::virtual_key::TAB:
		if(!pieces.empty())
			move(mods == sys::key_modifiers::modifiers_shift ? -1 : 1);
		return true;
	case sys::virtual_key::RETURN: // not the space bar: it stops and starts the time, and may never spend money by surprise
		if(now < 0)
			return false;
		if(pieces[now].what == piece::kind::button) {
			if(pieces[now].enabled && pieces[now].run) {
				auto run = pieces[now].run;
				run(state);
			}
		} else if(!pieces[now].subject.empty()) {
			explain::open(state, *this, level, pieces[now].subject, true);
		}
		return true;
	case sys::virtual_key::LEFT:
	case sys::virtual_key::RIGHT:
		if(now >= 0 && pieces[now].what == piece::kind::chart) {
			auto& c = *pieces[now].graph;
			// to the next day that was recorded
			int32_t best = -1;
			auto from = c.picked_day < 0 ? int32_t(c.last) : c.picked_day;
			for(auto& l : c.lines) {
				for(auto& p : l.data.points) {
					if(k == sys::virtual_key::LEFT ? int32_t(p.day) < from && int32_t(p.day) > best : int32_t(p.day) > from && (best < 0 || int32_t(p.day) < best))
						best = p.day;
				}
			}
			if(best >= 0)
				c.picked_day = best;
			return true;
		}
		return false;
	case sys::virtual_key::UP:
	case sys::virtual_key::DOWN:
		if(body_height <= view_height())
			return false;
		scroll += k == sys::virtual_key::UP ? -48.0f : 48.0f;
		clamp_scroll();
		return true;
	default:
		return false;
	}
}

void surface::draw_back(sys::state& state, float x, float y) {
	frame(state, x, y, float(base_data.size.x), float(base_data.size.y), look.brass, look.page);
}

static GLuint large_emblem(sys::state& state, int32_t icon) {
	auto it = state.ui_state.gfx_by_name.find(state.lookup_key("GFX_alice_focus_large_" + std::to_string(icon / 16)));
	return it == state.ui_state.gfx_by_name.end() ? 0 : ogl::get_texture_handle(state, state.ui_defs.gfx[it->second].primary_texture_handle, true);
}

static void draw_chart(sys::state& state, chart& c, float x, float y, float w, float h, bool active) {
	auto k = prefs().text;
	auto small = line_height(state, face::small);
	auto left = 80.0f * k, right = 8.0f, above = small + 6.0f, below = small + 6.0f;
	auto px = x + left, pw = w - left - right, py = y + above, ph = h - above - below;
	fill(state, px, py, pw, ph, { 0.06f, 0.07f, 0.055f });
	static thread_local std::map<std::string, label> written; // the few words on the axes
	if(written.size() > 300)
		written.clear();
	auto put = [&](std::string const& s, float tx, float ty, ogl::color3f color, float align) {
		auto& l = written[s + "|" + std::to_string(int32_t(k * 100.0f))];
		l.write(state, s, face::small);
		l.draw(state, tx - l.w * align, ty, color);
		return l.w;
	};
	auto at_value = [&](float v) { return py + ph * (1.0f - (v - c.low) / std::max(1e-9f, c.high - c.low)); };
	auto at_day = [&](float d) { return c.last > c.first ? px + pw * (d - float(c.first)) / float(c.last - c.first) : px + pw / 2.0f; };
	float last_y = 1e9f;
	for(auto v : c.steps) {
		auto sy = at_value(v);
		fill(state, px, sy, pw, 1.0f, v == 0.0f ? look.dim : look.raised);
		if(last_y - sy >= small) { // no word upon another
			put(axis_words(c.unit, v), px - 6.0f, sy - small / 2.0f, look.dim, 1.0f);
			last_y = sy;
		}
	}
	size_t points = 0;
	for(auto& l : c.lines)
		points += l.data.points.size();
	if(points == 0)
		return;
	put(day(state, c.first), px, py + ph + 4.0f, look.dim, 0.0f);
	if(c.last > c.first)
		put(day(state, c.last), px + pw, py + ph + 4.0f, look.dim, 1.0f);
	if(!c.lines.empty()) { // what happened, once for all lines
		for(auto& m : c.lines[0].data.marks) {
			auto mx = at_day(float(m.day));
			for(float dash = 0.0f; dash < ph; dash += 6.0f)
				fill(state, mx, py + dash, 1.0f, 3.0f, look.gold, 0.55f);
		}
	}
	for(auto& l : c.lines) {
		auto& p = l.data.points;
		for(size_t i = 0; i < p.size(); ++i) {
			auto x0 = at_day(float(p[i].day)), y0 = at_value(p[i].value);
			bool alone = (i == 0 || l.data.gap_after(i - 1)) && (i + 1 == p.size() || l.data.gap_after(i));
			if(alone || p.size() < 3)
				fill(state, x0 - 2.0f, y0 - 2.0f, 5.0f, 5.0f, l.color);
			if(i + 1 == p.size() || l.data.gap_after(i))
				continue; // nothing is drawn where nothing was recorded
			auto x1 = at_day(float(p[i + 1].day)), y1 = at_value(p[i + 1].value);
			auto parts = std::max(1, int32_t(std::ceil(x1 - x0)));
			for(int32_t n = 0; n < parts; ++n) { // upright pieces, one unit wide
				auto a = y0 + (y1 - y0) * float(n) / float(parts), b = y0 + (y1 - y0) * float(n + 1) / float(parts);
				fill(state, x0 + (x1 - x0) * float(n) / float(parts), std::min(a, b) - 1.0f, std::max(1.0f, (x1 - x0) / float(parts)), std::abs(b - a) + 2.0f, l.color);
			}
		}
	}
	if(c.picked_day >= 0) {
		int32_t best = -1;
		for(auto& l : c.lines) {
			for(auto& p : l.data.points) {
				if(best < 0 || std::abs(int32_t(p.day) - c.picked_day) < std::abs(best - c.picked_day))
					best = p.day;
			}
		}
		auto gx = at_day(float(best));
		fill(state, gx, py, 1.0f, ph, look.words, 0.6f);
		auto tx = px;
		tx += put(day(state, uint16_t(best)), tx, y, look.words, 0.0f) + 12.0f;
		for(auto& l : c.lines) {
			for(auto& p : l.data.points) {
				if(int32_t(p.day) == best) {
					fill(state, gx - 2.0f, at_value(p.value) - 2.0f, 5.0f, 5.0f, l.color);
					if(tx < px + pw - 50.0f)
						tx += put((c.lines.size() > 1 ? l.name + " " : std::string()) + exact(c.unit, p.value), tx, y, l.color, 0.0f) + 10.0f;
				}
			}
		}
	}
	if(active)
		frame(state, x, y + h - 2.0f, w, 2.0f, look.bright, look.bright);
}

void surface::draw(sys::state& state, size_t i, float x, float y) {
	auto& p = pieces[i];
	x += p.x;
	bool over = hovered == int32_t(i);
	bool chosen = !focus.empty() && p.id == focus;
	switch(p.what) {
	case piece::kind::words:
		p.a.draw(state, x, y, color_of(p.color), p.rich);
		break;
	case piece::kind::rule:
		fill(state, x, y, p.w, 1.0f, look.brass);
		break;
	case piece::kind::bar:
		frame(state, x, y, p.w, p.h, look.brass, look.page);
		fill(state, x + 1.0f, y + 1.0f, (p.w - 2.0f) * p.part, p.h - 2.0f, color_of(p.color));
		break;
	case piece::kind::emblem:
		if(auto t = large_emblem(state, p.icon); t)
			ogl::render_subsprite(state, p.faded ? ogl::color_modification::disabled : ogl::color_modification::none, p.icon % 16, 16, x, y, p.w, p.h, t, ui::rotation::upright, false, false);
		break;
	case piece::kind::row: {
		if(!p.subject.empty() && (over || chosen))
			fill(state, x, y, p.w, p.h, look.hover);
		fill(state, x, y + 3.0f, 3.0f, p.h - 6.0f, color_of(p.color)); // the verdict as a mark too, and its words say the same
		auto tx = x + 10.0f, ty = y + 3.0f, end = x + p.w - 2.0f;
		p.a.draw(state, tx, ty, look.words);
		if(!p.subject.empty()) // something lies behind it
			for(float dot = 0.0f; dot < std::min(p.a.w, p.w - 20.0f); dot += 4.0f)
				fill(state, tx + dot, ty + p.a.h - 1.0f, 2.0f, 1.0f, look.dim, 0.8f);
		if(!p.stacked) {
			p.d.draw(state, end - p.d.w, ty, color_of(p.color));
			auto rx = end - p.d.w - (p.d.w > 0.0f ? 12.0f : 0.0f) - p.c.w;
			p.c.draw(state, rx, ty + (p.b.h - p.c.h) * 0.5f * (p.b.h > 0.0f ? 1.0f : 0.0f), look.dim);
			p.b.draw(state, rx - (p.c.w > 0.0f ? 12.0f : 0.0f) - p.b.w, ty, look.words);
		} else {
			p.b.draw(state, end - p.b.w, ty, look.words);
			auto second = ty + std::max(p.a.h, p.b.h);
			p.c.draw(state, tx, second, look.dim);
			p.d.draw(state, end - p.d.w, second, color_of(p.color));
		}
		break;
	}
	case piece::kind::button: {
		auto edge = chosen ? look.bright : p.primary && p.enabled ? look.gold : look.brass;
		auto inside = !p.enabled ? look.page : p.selected ? look.brass : over ? look.hover : look.raised;
		frame(state, x, y, p.w, p.h, edge, inside);
		if(p.selected)
			fill(state, x + 1.0f, y + p.h - 3.0f, p.w - 2.0f, 2.0f, look.bright);
		auto words = p.enabled ? (p.selected ? look.bright : look.words) : look.dim;
		auto tx = x + 11.0f;
		if(p.has_swatch) {
			fill(state, tx, y + p.h / 2.0f - 5.0f, 10.0f, 10.0f, p.swatch);
			tx += 16.0f;
		}
		p.a.draw(state, p.stacked ? x + 8.0f : tx, y + (p.h - p.a.h) / 2.0f, words);
		break;
	}
	case piece::kind::chart:
		draw_chart(state, *p.graph, x, y, p.w, p.h, chosen);
		break;
	}
}

void surface::render(sys::state& state, int32_t x0, int32_t y0) noexcept {
	if(built_with != prefs().revision || built_for.x != base_data.size.x || built_for.y != base_data.size.y)
		rebuild(state);
	// Where the mouse is now, and not where it was when it last moved: with few pictures a second it may have come and stopped between two of them,
	// and after scrolling another line lies under it
	if(state.ui_state.under_mouse == this)
		on_mouse_move(state, state.ui_state.relative_mouse_location.x, state.ui_state.relative_mouse_location.y, sys::key_modifiers::modifiers_none);
	auto x = float(x0), y = float(y0);
	draw_back(state, x, y);
	auto view = view_height();
	{
		auto bounds = ogl::scissor_box(state, x0 + 2, int32_t(y + top() + look.pad), base_data.size.x - 4, int32_t(view));
		for(size_t i = 0; i < body_count; ++i) {
			auto py = y_of(i);
			if(py + pieces[i].h >= top() + look.pad && py <= top() + look.pad + view)
				draw(state, i, x + look.pad, y + py);
		}
	}
	for(size_t i = body_count; i < pieces.size(); ++i)
		draw(state, i, x + look.pad, y + y_of(i));
	if(body_height > view) {
		auto track_x = x + float(base_data.size.x) - look.pad + 3.0f, track_y = y + top() + look.pad;
		fill(state, track_x, track_y, 5.0f, view, look.raised);
		auto part = std::max(24.0f, view * view / body_height);
		fill(state, track_x, track_y + (view - part) * scroll / std::max(1.0f, body_height - view), 5.0f, part, look.gold);
	}
	explain::watch(state, *this, hovered_since);
}

// ---------------------------------------------------------------- windows

float window::top() const {
	return 20.0f + 18.0f * prefs().text;
}
int32_t window::tool_at(int32_t x, int32_t y) const {
	if(y < 4 || float(y) > top() - 4.0f)
		return -1;
	auto side = top() - 8.0f;
	auto right = float(base_data.size.x) - 6.0f;
	for(int32_t i = 2; i >= 0; --i) { // close, back, size of the text
		if(i == 1 && !back)
			continue;
		auto w = i == 1 ? std::max(side, tools[1].w + 16.0f) : side;
		if(float(x) >= right - w && float(x) < right)
			return i;
		right -= w + 4.0f;
	}
	return -1;
}
void window::keep_on_screen(sys::state& state) {
	auto screen = state.ui_state.root->base_data.size;
	base_data.size.x = int16_t(std::clamp<int32_t>(base_data.size.x, std::min<int32_t>(smallest.x, screen.x - 8), std::max(100, screen.x - 8)));
	base_data.size.y = int16_t(std::clamp<int32_t>(base_data.size.y, std::min<int32_t>(smallest.y, screen.y - 8), std::max(100, screen.y - 8)));
	base_data.position.x = int16_t(std::clamp<int32_t>(base_data.position.x, 4, std::max(4, screen.x - base_data.size.x - 4)));
	base_data.position.y = int16_t(std::clamp<int32_t>(base_data.position.y, 4, std::max(4, screen.y - base_data.size.y - 4)));
	arranged_for = screen;
}
void window::open(sys::state& state) {
	auto screen = state.ui_state.root->base_data.size;
	auto it = prefs().places.find(name);
	if(!name.empty() && it != prefs().places.end()) {
		base_data.position = xy_pair{ int16_t(it->second.x), int16_t(it->second.y) };
		base_data.size = xy_pair{ int16_t(it->second.w), int16_t(it->second.h) };
	} else if(!is_visible()) {
		base_data.size = xy_pair{ int16_t(float(usual.x) * (0.5f + 0.5f * prefs().text)), int16_t(float(usual.y) * (0.5f + 0.5f * prefs().text)) };
		base_data.position = xy_pair{ int16_t((screen.x - base_data.size.x) / 2), int16_t((screen.y - base_data.size.y) / 2) };
	}
	keep_on_screen(state);
	set_visible(state, true);
	rebuild(state);
	raise(state);
}
void window::raise(sys::state& state) {
	static uint32_t last = 0;
	raised = ++last;
	state.ui_state.root->move_child_to_front(this);
}
void window::close(sys::state& state) {
	set_visible(state, false);
}
void window::on_update(sys::state& state) noexcept {
	if(!is_visible())
		return;
	auto screen = state.ui_state.root->base_data.size;
	if(arranged_for.x != screen.x || arranged_for.y != screen.y)
		keep_on_screen(state);
	rebuild(state);
}
message_result window::on_lbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept {
	raise(state);
	if(auto t = tool_at(x, y); t >= 0) {
		if(t == 0) {
			prefs().next_text_size();
			state.game_state_updated.store(true, std::memory_order::release); // the windows around it make room
		} else if(t == 1 && back)
			back(state);
		else if(t == 2)
			close(state);
		return message_result::consumed;
	}
	if(float(y) < top()) {
		held = grip::move;
		state.ui_state.drag_target = this;
		return message_result::consumed;
	}
	if(x > base_data.size.x - 16 && y > base_data.size.y - 16) {
		held = grip::size;
		state.ui_state.drag_target = this;
		return message_result::consumed;
	}
	return surface::on_lbutton_down(state, x, y, mods);
}
void window::on_drag(sys::state& state, int32_t oldx, int32_t oldy, int32_t x, int32_t y, sys::key_modifiers mods) noexcept {
	if(held == grip::move) {
		base_data.position.x += int16_t(x - oldx);
		base_data.position.y += int16_t(y - oldy);
	} else if(held == grip::size) {
		base_data.size.x += int16_t(x - oldx);
		base_data.size.y += int16_t(y - oldy);
	}
	keep_on_screen(state);
}
void window::on_drag_finish(sys::state& state) noexcept {
	if(held != grip::none && !name.empty()) {
		prefs().places[name] = preferences::place{ base_data.position.x, base_data.position.y, base_data.size.x, base_data.size.y };
		prefs().save();
	}
	held = grip::none;
}
void window::update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept {
	if(auto t = tool_at(x, y); t >= 0)
		text::add_line(state, contents, t == 0 ? "alice_kit_text_size_tt" : t == 1 ? "alice_kit_back_tt" : "alice_kit_close_tt");
	else
		surface::update_tooltip(state, x, y, contents);
}
void window::render(sys::state& state, int32_t x0, int32_t y0) noexcept {
	surface::render(state, x0, y0);
	auto x = float(x0), y = float(y0), w = float(base_data.size.x);
	fill(state, x + 1.0f, y + 1.0f, w - 2.0f, top() - 2.0f, look.raised);
	fill(state, x + 1.0f, y + top() - 1.0f, w - 2.0f, 1.0f, look.brass);
	tools[0].write(state, "A", face::small);
	tools[1].write(state, text::produce_simple_string(state, "alice_kit_back"), face::small);
	tools[2].write(state, "X", face::small);
	auto side = top() - 8.0f;
	auto right = x + w - 6.0f;
	for(int32_t i = 2; i >= 0; --i) {
		if(i == 1 && !back)
			continue;
		auto tw = i == 1 ? std::max(side, tools[1].w + 16.0f) : side;
		frame(state, right - tw, y + 4.0f, tw, side, look.brass, look.page);
		tools[i].draw(state, right - tw + (tw - tools[i].w) / 2.0f, y + 4.0f + (side - tools[i].h) / 2.0f, look.words);
		right -= tw + 4.0f;
	}
	title.write(state, title_of(state), face::title, 3000.0f);
	{
		auto bounds = ogl::scissor_box(state, x0 + 8, y0 + 1, int32_t(std::max(10.0f, right - x - 12.0f)), int32_t(top()) - 2);
		title.draw(state, x + 12.0f, y + (top() - title.h) / 2.0f, look.gold);
	}
	for(int32_t i = 0; i < 3; ++i) // the corner to pull at
		fill(state, x + w - 5.0f - 4.0f * float(i), y + float(base_data.size.y) - 5.0f, 2.0f, 2.0f, look.brass);
}

} // namespace ui::kit
