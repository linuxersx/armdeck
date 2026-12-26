#version 450

#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_scalar_block_layout : require

#define GAMESCOPE_FRAGMENT_PATH 1
#include "descriptor_set.h"
#include "blit_push_data.h"
#include "composite.h"

layout(location = 0) out vec4 o_color;

vec4 sampleLayer(uint layerIdx, vec2 uv) {
    if ((c_ycbcrMask & (1 << layerIdx)) != 0)
        return sampleLayer(s_ycbcr_samplers[layerIdx], layerIdx, uv, false);
    return sampleLayer(s_samplers[layerIdx], layerIdx, uv, true);
}

void main() {
    uvec2 coord = unrotateOutputCoord(uvec2(gl_FragCoord.xy), u_rotation);

    vec2 uv = vec2(coord);
    vec4 outputValue = vec4(0.0f);

    if (checkDebugFlag(compositedebug_PlaneBorders))
        outputValue = vec4(1.0f, 0.0f, 0.0f, 0.0f);

    if (c_layerCount > 0) {
        outputValue = sampleLayer(0, uv) * u_opacity[0];
    }

    for (int i = 1; i < c_layerCount; i++) {
        vec4 layerColor = sampleLayer(i, uv);
        outputValue = BlendLayer( i, outputValue, layerColor, u_opacity[i] );
    }

    outputValue.rgb = encodeOutputColor(outputValue.rgb);
    o_color = outputValue;
}
