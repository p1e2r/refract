#include "common.glsl"
layout(location=0) in vec2 vUV;
TEX(0) uniform sampler2D tSrc;
layout(location=0) out vec4 frag;
void main(){
  // average log-luminance over a coarse grid of the scene
  float s = 0.0;
  for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) {
    vec3 c = textureLod(tSrc, RT_UV((vec2(x, y) + 0.5) / 8.0), 4.0).rgb;
    s += log(max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-4));
  }
  frag = vec4(exp(s / 64.0), 0.0, 0.0, 1.0);
}
