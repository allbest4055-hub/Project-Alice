#pragma once
#include "gui_element_types.hpp"
#include "text.hpp"

namespace ui {

// light text on a dark page that scrolls when it is longer than its place, and can say how tall it would like to be
class story_text : public scrollable_text {
public:
	void on_create(sys::state& state) noexcept override {
		scrollable_text::on_create(state);
		delegate->black_text = false;
	}
	void resize(sys::state& state, int32_t width, int32_t height) {
		base_data.size = xy_pair{ int16_t(width), int16_t(height) };
		delegate->base_data.size = base_data.size;
		delegate->visible_lines = std::max(1, int32_t(float(height) / delegate->line_height));
		delegate->base_data.size.y = int16_t(float(delegate->visible_lines) * delegate->line_height); // no half lines
		delegate->current_line = 0;
		text_scrollbar->scale_to_parent();
		calibrate_scrollbar(state);
		if(text_scrollbar->is_visible())
			text_scrollbar->update_raw_value(state, 0);
	}
	template<typename F>
	int32_t write(sys::state& state, int32_t width, F const& fill) { // returns the height it needs
		auto contents = text::create_endless_layout(state, delegate->internal_layout, text::layout_parameters{ 0, 0, int16_t(width), 4000,
			delegate->base_data.data.text.font_handle, 0, text::alignment::left, text::text_color::white, false });
		fill(contents);
		for(auto& l : delegate->internal_layout.contents) {
			if(l.color == text::text_color::black)
				l.color = text::text_color::white;
		}
		return int32_t(std::ceil(float(delegate->internal_layout.number_of_lines) * delegate->line_height)) + 2;
	}
	message_result test_mouse(sys::state& state, int32_t x, int32_t y, mouse_probe_type type) noexcept override {
		return type == mouse_probe_type::scroll ? message_result::consumed : message_result::unseen;
	}
};

} // namespace ui
