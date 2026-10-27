#version 460
// Fallback vertex shader: used for draws whose game shader has not been
// translated yet (debug_draw_missing). Treats attribute 0 as a clip-space
// position — wrong for real geometry, but enough to see that draws arrive.

layout (location = 0) in vec4 inPos;

void main()
{
    gl_Position = vec4(inPos.xyz, 1.0);
}
