#pragma once
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "gui_element_base.hpp"
#include "history.hpp"
#include "opengl_wrapper.hpp"
#include "text.hpp"

// Parts for windows that read well at any size: a page is described from top to bottom, and the kit measures, wraps, draws, scrolls and listens.
//
//   sheet     the description of a page. Whoever builds it says what there is, never where it goes
//   surface   an element that shows a sheet: what is drawn, hovered and clicked are the same rectangles, so they cannot differ
//   window    a surface with a title that can be moved, resized and closed, and remembers its place
//
// Sizes are in the units of the interface, which the game already scales and draws sharp; the size of the text is a setting of its own on top of it.
// Everything is built again whenever something changes. What must survive that (the scroll position, the focus of the keyboard, what is hovered)
// hangs on the stable name of a piece. See docs/history_and_explanations.md for an example.
namespace ui::kit {

enum class face : uint8_t { heading, title, body, small };
enum class tone : uint8_t { normal, dim, gold, good, warn, bad };

// The one place for colors and distances
struct palette {
	ogl::color3f page{ 0.090f, 0.102f, 0.082f };
	ogl::color3f raised{ 0.135f, 0.150f, 0.118f };
	ogl::color3f hover{ 0.190f, 0.205f, 0.155f };
	ogl::color3f brass{ 0.45f, 0.38f, 0.21f };
	ogl::color3f bright{ 0.91f, 0.80f, 0.42f };
	ogl::color3f words{ 0.93f, 0.90f, 0.82f };
	ogl::color3f dim{ 0.66f, 0.65f, 0.57f };
	ogl::color3f gold{ 0.87f, 0.75f, 0.42f };
	ogl::color3f good{ 0.55f, 0.80f, 0.42f };
	ogl::color3f warn{ 0.92f, 0.70f, 0.28f };
	ogl::color3f bad{ 0.95f, 0.45f, 0.36f };
	float size[4] = { 24.0f, 20.0f, 17.0f, 15.0f }; // by face
	float pad = 14.0f;   // from the edge of a page to its words
	float gap = 6.0f;    // between two pieces
};
extern palette const look;
ogl::color3f color_of(tone t);
void fill(sys::state const& state, float x, float y, float w, float h, ogl::color3f c, float alpha = 1.0f);
void frame(sys::state const& state, float x, float y, float w, float h, ogl::color3f edge, ogl::color3f inside);

// Of this player and this computer: never in a saved game, never in the shared world
struct preferences {
	struct place {
		int32_t x = 0, y = 0, w = 0, h = 0;
	};
	float text = 1.0f;     // 1, 1.25 or 1.5
	int32_t delay = 450;   // milliseconds until an explanation opens by itself, 0: only when asked
	std::map<std::string, place> places;
	uint32_t revision = 0; // goes up with every change
	void load();
	void save();
	void reset_layout();
	void next_text_size();
};
preferences& prefs();

std::string exact_money(float v);  // £72,500
std::string exact(history::unit u, float v);
std::string change(history::unit u, float v); // with its sign; shares in points
std::string share(float v);        // 39.6%
std::string share(float v, float limit); // the same, but never so rounded that it seems to be on the other side of the limit
std::string day(sys::state& state, uint16_t value);

struct label {
	text::layout lines;
	std::string written;
	uint16_t font = 0;
	float limit = 0.0f, w = 0.0f, h = 0.0f;
	void write(sys::state& state, std::string const& s, face f, float width = 2000.0f, bool centered = false);
	void write(sys::state& state, std::function<void(text::endless_layout&)> const& content, face f, float width);
	void draw(sys::state& state, float x, float y, ogl::color3f c, bool own_colors = false);
};
float line_height(sys::state& state, face f);

using deed = std::function<void(sys::state&)>;

struct chart_line {
	std::string key, name;
	history::view data;
	ogl::color3f color;
};
struct chart {
	std::vector<chart_line> lines;
	history::unit unit = history::unit::money;
	float low = 0.0f, high = 1.0f; // of the axis
	std::vector<float> steps;
	uint16_t first = 0, last = 0;
	int32_t picked_day = -1; // under the mouse, or chosen with the arrow keys
	void fit();
};

struct piece {
	enum class kind : uint8_t { words, row, button, rule, bar, emblem, chart };
	kind what = kind::words;
	std::string id;      // stable
	float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
	label a, b, c, d;    // words; or name, value, rule and verdict of a row
	tone color = tone::normal;
	bool rich = false;   // brings its own colors
	bool enabled = true, selected = false, primary = false, tab = false;
	bool stacked = false; // a row without the room for one line
	std::string why;     // of a button that cannot be used
	std::string subject; // what an explanation would be about
	deed run;
	float part = 0.0f;
	int32_t icon = -1;
	bool faded = false;
	ogl::color3f swatch{ 0.0f, 0.0f, 0.0f };
	bool has_swatch = false;
	std::shared_ptr<chart> graph;
	bool live() const { return what == kind::button || what == kind::chart || !subject.empty(); }
};
struct button {
	std::string id, words;
	deed run;
	bool enabled = true;
	std::string why;
	bool primary = false, selected = false;
	bool has_swatch = false;
	ogl::color3f swatch{ 0.0f, 0.0f, 0.0f };
};

class sheet {
	float at = 0.0f;
	piece& add(piece::kind k, std::string id, float h);

public:
	sys::state& state;
	std::vector<piece> pieces;
	float width;
	sheet(sys::state& state, float width) : state(state), width(width) { }
	float height() const { return at; }
	void gap(float h = look.gap) { at += h; }
	void words(std::string const& s, face f = face::body, tone t = tone::normal, bool centered = false);
	void rich(std::function<void(text::endless_layout&)> const& content, face f = face::body); // with the colors of the text itself
	void section(std::string const& s); // a heading with a line under it
	bool rich_section(std::string const& title, std::function<void(text::endless_layout&)> const& content, face f = face::body); // both, or neither if there is nothing to tell
	// name, value and rule stand in columns, the verdict at the right. Too narrow: in two lines
	void row(std::string id, std::string const& name, std::string const& value, std::string const& rule, std::string const& verdict, tone t, std::string subject = {});
	void buttons(std::vector<button> const& all, bool as_tabs = false); // side by side, as many lines as needed
	void wide_button(button const& b);
	void progress(float part, tone t);
	void emblem(int32_t icon, float side, bool faded);
	void graph(std::shared_ptr<chart> c, float h);
};

class surface : public element_base {
public:
	int32_t level = -1;        // 0 and up: a card with an explanation, and how deep it lies
	float scroll = 0.0f;
	void rebuild(sys::state& state);
	bool key(sys::state& state, sys::virtual_key k, sys::key_modifiers mods); // true: used
	float wanted_height() const { return body_height + (foot_height > 0.0f ? foot_height + look.gap : 0.0f) + top() + 2.0f * look.pad; }
	std::string hovered_subject() const;

	void render(sys::state& state, int32_t x, int32_t y) noexcept override;
	void on_update(sys::state& state) noexcept override;
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override { return message_result::consumed; }
	message_result on_lbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override;
	message_result on_rbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override { return message_result::consumed; }
	message_result on_scroll(sys::state& state, int32_t x, int32_t y, float amount, sys::key_modifiers mods) noexcept override;
	message_result on_mouse_move(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override;
	void on_hover_end(sys::state& state) noexcept override { hovered = -1; }
	tooltip_behavior has_tooltip(sys::state& state) noexcept override { return tooltip_behavior::position_sensitive_tooltip; }
	void tooltip_position(sys::state& state, int32_t x, int32_t y, int32_t& ident, urect& subrect) noexcept override;
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override;

protected:
	virtual void build(sys::state& state, sheet& body) = 0;
	virtual void build_foot(sys::state& state, sheet& foot) { } // stays in sight below what scrolls
	virtual float top() const { return 0.0f; }                  // room above the page
	virtual void draw_back(sys::state& state, float x, float y);
	std::vector<piece> pieces; // those of the body first
	size_t body_count = 0;
	float body_height = 0.0f, foot_height = 0.0f;
	int32_t hovered = -1;
	std::string focus; // of the keyboard
	std::chrono::steady_clock::time_point hovered_since{};

private:
	uint32_t built_with = 0;
	xy_pair built_for{ 0, 0 };
	float view_height() const;
	float y_of(size_t i) const; // where a piece is now, scrolled
	int32_t piece_at(int32_t x, int32_t y) const;
	void draw(sys::state& state, size_t i, float x, float y);
	void bring_into_view(size_t i);
	void clamp_scroll();
};

class window : public surface {
	label title;
	label tools[3]; // text size, back, close
	enum class grip : uint8_t { none, move, size } held = grip::none;
	xy_pair arranged_for{ 0, 0 };
	int32_t tool_at(int32_t x, int32_t y) const;

public:
	std::string name;           // its place is remembered under it. Empty: it is not
	xy_pair smallest{ 360, 220 }, usual{ 640, 520 };
	std::function<bool(sys::state&)> back; // set: there is a way back
	void open(sys::state& state);
	void close(sys::state& state);
	void raise(sys::state& state); // before all others
	uint32_t raised = 0;           // the higher, the later: Escape closes what came last
	void keep_on_screen(sys::state& state);

	void render(sys::state& state, int32_t x, int32_t y) noexcept override;
	void on_update(sys::state& state) noexcept override;
	message_result on_lbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override;
	void on_drag(sys::state& state, int32_t oldx, int32_t oldy, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override;
	void on_drag_finish(sys::state& state) noexcept override;
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override;

protected:
	virtual std::string title_of(sys::state& state) = 0;
	float top() const override;
};

} // namespace ui::kit
