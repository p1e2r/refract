#include "common.glsl"
UBO(1) uniform Draw { vec4 uColor; vec4 uZ; };
layout(location=0) out vec4 frag;
void main(){ frag = vec4(pow(uColor.rgb, vec3(2.2)), uColor.a); }
