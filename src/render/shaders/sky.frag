#include "common.glsl"
layout(location=0) in vec2 vUV;
TEX(0) uniform sampler2D tBase;
layout(location=0) out vec4 frag;
void main(){ frag = vec4(pow(texture(tBase, vUV).rgb, vec3(2.2)), 1.0); }
