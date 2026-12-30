in vec2 tex_coord;
flat in int kind;
flat in int color_index;
out vec4 frag_color;

uniform float gamma;

// the same list as military::fronts::color_rgb
const vec3 palette[8] = vec3[8](
	vec3(0.949, 0.757, 0.180), vec3(0.247, 0.655, 0.961), vec3(0.941, 0.396, 0.184), vec3(0.341, 0.816, 0.416),
	vec3(0.835, 0.361, 0.878), vec3(0.208, 0.839, 0.780), vec3(0.961, 0.561, 0.690), vec3(0.957, 0.941, 0.894)
);

vec4 gamma_correct(vec4 colour) {
	return vec4(pow(colour.rgb, vec3(1.f / gamma)), colour.a);
}

// kind 0: front line, solid on our side of the border with teeth towards the enemy
// kind 1: offensive line, dashed
// kind 2: arrow
// kind 3: fallback line, dotted
// kind 4: being drawn
void main() {
	vec3 color = palette[clamp(color_index, 0, 7)];
	float across = tex_coord.y; // 0 = enemy side
	float alpha = 0.95f;
	if(kind == 0) {
		if(across < 0.4f) { // teeth
			float tooth = abs(fract(tex_coord.x / 16.f) - 0.5f) * 2.f;
			if(tooth > across / 0.4f)
				discard;
			color *= 0.9f;
		} else if(across > 0.86f || across < 0.48f) {
			color *= 0.25f;
		}
	} else if(kind == 2) {
		float edge = min(across, 1.f - across);
		if(edge < tex_coord.x)
			color *= 0.25f;
		alpha = 0.8f;
	} else {
		float period = kind == 3 ? 14.f : 26.f;
		if(kind != 4 && fract(tex_coord.x / period) > (kind == 3 ? 0.5f : 0.7f))
			discard;
		if(across < 0.2f || across > 0.8f)
			color *= 0.25f;
		else if(kind == 4)
			color = mix(color, vec3(1.f), 0.35f);
	}
	frag_color = gamma_correct(vec4(color, alpha));
}
