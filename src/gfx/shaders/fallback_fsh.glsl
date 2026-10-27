#version 460
// Fallback fragment shader: flat magenta marks untranslated game shaders.

layout (location = 0) out vec4 outColor;

void main()
{
    outColor = vec4(1.0, 0.0, 1.0, 1.0);
}
