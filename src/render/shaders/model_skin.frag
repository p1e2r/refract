#include "common.glsl"
#include "pass.glsl"
// Must match the block in model_skin.vert (GL requires identical block definitions in both stages).
UBO(1) uniform Draw { mat4 uM; vec4 uAmbient; vec4 uTint; ivec4 uFlags; vec4 uBones[384]; };   // uTint.a = alpha
#include "model_frag.glsl"
