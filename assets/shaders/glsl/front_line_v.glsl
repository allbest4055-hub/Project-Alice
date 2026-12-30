// Front lines and battle plans. Positions run from 0 to 1 over the map.
layout (location = 0) in vec2 vertex_position;
// Already as long as the line is wide: in pixels for lines, in map heights for arrows
layout (location = 1) in vec2 normal_direction;
layout (location = 2) in vec2 direction;
layout (location = 3) in vec2 texture_coord;
// color + 16 * kind
layout (location = 4) in float type;

out vec2 tex_coord;
flat out int kind;
flat out int color_index;

uniform vec2 offset;
uniform float aspect_ratio;
uniform float zoom;
uniform vec2 map_size;
// map heights per pixel
uniform float border_width;
uniform mat3 rotation;
uniform uint subroutines_index;

void main() {
	int code = int(round(type));
	kind = code / 16;
	color_index = code % 16;
	float unit = kind == 2 ? 1.f : border_width;
	vec2 world_pos = vertex_position;
	world_pos.x *= map_size.x / map_size.y;
	world_pos += normal_direction * unit;
	world_pos.x /= map_size.x / map_size.y;
	gl_Position = point_to_ogl_space(int(subroutines_index), world_pos, map_size, rotation, offset, aspect_ratio, zoom);
	// lengths in pixels, so that dashes keep their size
	tex_coord = vec2(kind == 2 ? texture_coord.x : texture_coord.x / border_width, texture_coord.y);
}
