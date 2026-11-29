#include "common.glsl"
UBO(1) uniform Draw { mat4 uSkyVP; };
layout(location=0) in vec3 aPos; layout(location=1) in vec2 aUV;
layout(location=0) out vec2 vUV;
void main(){ vUV = aUV; vec4 p = uSkyVP * vec4(aPos, 1.0); gl_Position = p.xyww; FIX_CLIP(); }
