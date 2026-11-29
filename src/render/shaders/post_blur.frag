#include "common.glsl"
UBO(1) uniform Draw { vec4 uDir; };
layout(location=0) in vec2 vUV;
TEX(0) uniform sampler2D tSrc;
layout(location=0) out vec4 frag;
void main(){
  const float w[5] = float[5](0.2270270, 0.1945946, 0.1216216, 0.0540540, 0.0162162);
  vec3 c = texture(tSrc, vUV).rgb * w[0];
  for (int i = 1; i < 5; i++) { c += texture(tSrc, vUV + uDir.xy * float(i)).rgb * w[i]; c += texture(tSrc, vUV - uDir.xy * float(i)).rgb * w[i]; }
  frag = vec4(c, 1.0);
}
