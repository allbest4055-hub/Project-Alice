#pragma once
#include "gui_element_types.hpp"

namespace ui {

// below this zoom a bubble would hide more than it tells
inline constexpr float battle_bubble_cutoff = 2.0f;

enum class battle_tone : uint8_t { winning, even, losing, foreign };

// how a battle that is being fought looks from the player's side
struct battle_outlook {
	dcon::land_battle_id land;
	dcon::naval_battle_id naval;
	dcon::war_id war; // none in a battle with rebels
	dcon::province_id place;
	bool involved = false; // one of the sides is ours
	bool we_attack = false;
	float attacker_chance = 0.5f;
	float progress = 0.0f; // 1: the weaker side breaks
	float size = 0.0f; // regiments or ships

	float chance() const { return involved && !we_attack ? 1.0f - attacker_chance : attacker_chance; } // ours, or the attacker's if we have no part in it
	int32_t percent() const { return int32_t(chance() * 100.0f + 0.5f); }
	battle_tone tone() const;
};

battle_outlook assess_battle(sys::state& state, dcon::land_battle_id b);
battle_outlook assess_battle(sys::state& state, dcon::naval_battle_id b);
bool still_fought(sys::state& state, battle_outlook const& b);
sys::date battle_start(sys::state& state, battle_outlook const& b);
void describe_battle(sys::state& state, battle_outlook const& b, text::columnar_layout& contents);
// opens the battle window if there is a battle in the province
void open_battle_at(sys::state& state, dcon::province_id p);

// The round markers over the battles on the map. Zoomed out, where no units are shown, neighbouring ones become one.
class battle_bubbles_window : public window_element_base {
	struct bubble {
		battle_outlook battle;
		glm::vec2 at; // on the map
		int32_t marker = -1;
	};
	struct marker { // what is on the screen
		int32_t lead = 0; // the bubble that a click opens
		float x = 0.0f;
		float y = 0.0f;
		int32_t count = 0;
		float weight = 0.0f;
		float chance = 0.0f;
		float progress = 0.0f;
	};
	std::vector<bubble> bubbles;
	std::vector<marker> markers;
	float diameter = 0.0f;
	dcon::province_id hovered; // of the leading battle: indices change with every update
	uint16_t number_font = 0;
	uint16_t small_font = 0;
	dcon::gfx_object_id disc;
	dcon::gfx_object_id ring;
	ankerl::unordered_dense::map<std::string, text::layout> text_cache; // shaping text is too slow for every frame
	dcon::locale_id text_locale;

	void arrange(sys::state& state);
	void draw_text(sys::state& state, std::string const& what, uint16_t font, float center_x, float center_y);
	marker const* find_hovered() const;
	void act(sys::state& state);

public:
	void on_create(sys::state& state) noexcept override;
	void on_update(sys::state& state) noexcept override;
	void impl_render(sys::state& state, int32_t x, int32_t y) noexcept override;
	mouse_probe impl_probe_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override;
	tooltip_behavior has_tooltip(sys::state& state) noexcept override { return tooltip_behavior::variable_tooltip; }
	void tooltip_position(sys::state& state, int32_t x, int32_t y, int32_t& ident, urect& subrect) noexcept override;
	void update_tooltip(sys::state& state, int32_t x, int32_t y, text::columnar_layout& contents) noexcept override;
	message_result on_lbutton_down(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods) noexcept override;
	message_result on_lbutton_up(sys::state& state, int32_t x, int32_t y, sys::key_modifiers mods, bool under_mouse) noexcept override;
};

}
