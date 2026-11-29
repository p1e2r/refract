#include "common.glsl"
#include "pass.glsl"
UBO(1) uniform Draw { mat4 uM; vec4 uAmbient; vec4 uTint; ivec4 uFlags; };   // uTint.a = alpha
#include "model_frag.glsl"
