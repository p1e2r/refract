#include "common.glsl"
UBO(1) uniform Draw { vec4 uParams; };   // x = exposure
layout(location=0) in vec2 vUV;
TEX(0) uniform sampler2D tSrc;
layout(location=0) out vec4 frag;
void main(){
  vec3 c = texture(tSrc, vUV).rgb * uParams.x;
  float l = max(max(c.r, c.g), c.b);
  frag = vec4(c * smoothstep(1.0, 2.5, l), 1.0);
}
