#version 450

layout(constant_id = 0) const bool kExacta = false;
layout(constant_id = 1) const bool kGraduacion = false;
layout(constant_id = 2) const bool kFxaa = false;

layout(push_constant) uniform Constantes {
  layout(offset = 16) ivec2 desplazamiento;
  layout(offset = 24) vec2 inverso;
} constantes;

layout(set = 0, binding = 0) uniform texture2D origen;
layout(set = 0, binding = 1) uniform sampler muestreador;
layout(set = 0, binding = 2, std140) uniform Rampa {
  vec4 entradas[256];
  vec4 mezcla;
  vec4 efectos;
} rampa;

layout(location = 0) out vec4 color;

const vec3 kPesosLuma = vec3(0.299, 0.587, 0.114);

float Luma(vec2 uv) {
  return dot(textureLod(sampler2D(origen, muestreador), uv, 0.0).rgb, kPesosLuma);
}

vec3 Fxaa(vec2 uv) {
  vec2 paso = constantes.inverso;
  vec3 rgb_centro = textureLod(sampler2D(origen, muestreador), uv, 0.0).rgb;
  float luma_centro = dot(rgb_centro, kPesosLuma);
  float luma_no = Luma(uv + vec2(-paso.x, -paso.y));
  float luma_ne = Luma(uv + vec2(paso.x, -paso.y));
  float luma_so = Luma(uv + vec2(-paso.x, paso.y));
  float luma_se = Luma(uv + vec2(paso.x, paso.y));
  float luma_min = min(luma_centro, min(min(luma_no, luma_ne), min(luma_so, luma_se)));
  float luma_max = max(luma_centro, max(max(luma_no, luma_ne), max(luma_so, luma_se)));
  if (luma_max - luma_min < max(0.0833, luma_max * 0.166)) {
    return rgb_centro;
  }
  vec2 direccion = vec2(-((luma_no + luma_ne) - (luma_so + luma_se)), (luma_no + luma_so) - (luma_ne + luma_se));
  float reduccion = max((luma_no + luma_ne + luma_so + luma_se) * (0.25 * 0.125), 1.0 / 128.0);
  float inversa_min = 1.0 / (min(abs(direccion.x), abs(direccion.y)) + reduccion);
  direccion = clamp(direccion * inversa_min, vec2(-8.0), vec2(8.0)) * paso;
  vec3 rgb_a = 0.5 * (textureLod(sampler2D(origen, muestreador), uv + direccion * (1.0 / 3.0 - 0.5), 0.0).rgb +
                      textureLod(sampler2D(origen, muestreador), uv + direccion * (2.0 / 3.0 - 0.5), 0.0).rgb);
  vec3 rgb_b = rgb_a * 0.5 + 0.25 * (textureLod(sampler2D(origen, muestreador), uv + direccion * -0.5, 0.0).rgb +
                                     textureLod(sampler2D(origen, muestreador), uv + direccion * 0.5, 0.0).rgb);
  float luma_b = dot(rgb_b, kPesosLuma);
  return (luma_b < luma_min || luma_b > luma_max) ? rgb_a : rgb_b;
}

void main() {
  ivec2 pixel = ivec2(gl_FragCoord.xy) - constantes.desplazamiento;
  vec3 texel;
  if (kFxaa) {
    texel = Fxaa((vec2(uvec2(pixel)) + 0.5) * constantes.inverso);
  } else if (kExacta) {
    texel = texelFetch(sampler2D(origen, muestreador), pixel, 0).rgb;
  } else {
    texel = textureLod(sampler2D(origen, muestreador), (vec2(uvec2(pixel)) + 0.5) * constantes.inverso, 0.0).rgb;
  }
  uvec3 i = uvec3(texel * 255.0 + 0.5);
  vec3 c = vec3(rampa.entradas[i.r].r, rampa.entradas[i.g].g, rampa.entradas[i.b].b);
  if (kGraduacion) {
    float luma = dot(max(c, 0.0), vec3(0.2126, 0.7152, 0.0722));
    c = mix(vec3(luma), c, rampa.mezcla.x);
    float saturado = max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
    c = mix(vec3(luma), c, 1.0 + rampa.mezcla.y * (1.0 - clamp(saturado, 0.0, 1.0)));
    c = pow(max(c, vec3(0.0001)), vec3(rampa.mezcla.z));
    vec2 uv = (vec2(uvec2(pixel)) + 0.5) * constantes.inverso;
    float v = rampa.efectos.x;
    c *= (1.0 - v * max(0.0, 1.0 - uv.y / 0.42)) * (1.0 - v * max(0.0, 1.0 - (1.0 - uv.y) / 0.42)) *
         (1.0 - v * max(0.0, 1.0 - uv.x / 0.42)) * (1.0 - v * max(0.0, 1.0 - (1.0 - uv.x) / 0.42));
    if ((uint(pixel.y) % 3u) == 0u) {
      c *= 1.0 - rampa.efectos.y * 0.7;
    }
    c = clamp(c, 0.0, 1.0);
  }
  color = vec4(c, 1.0);
}
