#version 450

#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_scalar_block_layout : require

#define GAMESCOPE_FRAGMENT_PATH 1
#include "descriptor_set.h"

#include "blit_push_data.h"

#define BLUR_DONT_SCALE 1
#include "composite.h"
#include "blur.h"

vec4 sampleLayer(uint layerIdx, vec2 uv) {
    if ((c_ycbcrMask & (1 << layerIdx)) != 0)
        return sampleLayer(s_ycbcr_samplers[layerIdx], layerIdx, uv, false);
    return sampleLayer(s_samplers[layerIdx], layerIdx, uv, true);
}

layout(location = 0) out vec4 o_color;

void main() {
    uvec2 coord = unrotateOutputCoord(uvec2(gl_FragCoord.xy), u_rotation);

    vec2 uv = vec2(coord);
    vec3 outputValue = vec3(0.0f);

    if (checkDebugFlag(compositedebug_PlaneBorders))
        outputValue = vec3(1.0f, 0.0f, 0.0f);

    if (c_layerCount > 0)
        outputValue = gaussian_blur(s_samplers[VKR_BLUR_EXTRA_SLOT], 0, vec2(coord), u_blur_radius, true, true).rgb;

    for (int i = c_blur_layer_count; i < c_layerCount; i++) {
        vec4 layerColor = sampleLayer(i, uv);
        outputValue = BlendLayer( i, outputValue, layerColor, u_opacity[i] );
    }

    outputValue = encodeOutputColor(outputValue);
    o_color = vec4(outputValue, 0);
}
