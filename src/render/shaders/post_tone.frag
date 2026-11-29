#include "common.glsl"
UBO(1) uniform Draw { vec4 uParams; };   // x = exposure, y = bloom strength
layout(location=0) in vec2 vUV;
TEX(0) uniform sampler2D tScene; TEX(1) uniform sampler2D tBloom;
layout(location=0) out vec4 frag;
vec3 filmic(vec3 x) {   // smooth filmic curve (Hable-style constants), white point 6
  const float A=0.22, B=0.30, C=0.10, D=0.20, E=0.01, F=0.30;
  return ((x*(A*x+C*B)+D*E)/(x*(A*x+B)+D*F))-E/F;
}
void main(){
  vec3 c = texture(tScene, vUV).rgb * uParams.x + texture(tBloom, vUV).rgb * uParams.y;
  vec3 t = filmic(c * 2.0) / filmic(vec3(6.0));
  frag = vec4(pow(clamp(t, 0.0, 1.0), vec3(1.0/2.2)), 1.0);
}
