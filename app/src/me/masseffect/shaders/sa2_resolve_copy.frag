#version 450

layout(set = 0, binding = 0) uniform sampler2D source;
layout(push_constant) uniform Constants {
  ivec2 delta;
} c;
layout(location = 0) out vec4 output_value;

void main() {
  output_value = texelFetch(source, ivec2(gl_FragCoord.xy) + c.delta, 0);
}
