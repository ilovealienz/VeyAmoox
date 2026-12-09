#version 440
// The paused picture: partly desaturated and dimmed (amount 0..1).
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf { mat4 qt_Matrix; float qt_Opacity; float amount; };
layout(binding = 1) uniform sampler2D source;
void main() {
    vec4 c = texture(source, qt_TexCoord0);
    float luma = dot(c.rgb, vec3(0.2126, 0.7152, 0.0722));
    vec3 rgb = mix(c.rgb, vec3(luma), 0.6 * amount) * (1.0 - 0.3 * amount);
    fragColor = vec4(rgb, c.a) * qt_Opacity;
}
