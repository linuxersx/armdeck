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

    float finalRevAlpha = 1.0f;

    for (int i = c_blur_layer_count; i < c_layerCount; i++) {
        vec4 layerColor = sampleLayer(i, uv);
        float opacity = u_opacity[i];
        float layerAlpha = opacity * layerColor.a;
        float revAlpha = (1.0f - layerAlpha);
        outputValue = BlendLayer( i, outputValue, layerColor, opacity );
        finalRevAlpha *= revAlpha;
    }

    if (c_layerCount > 0) {
        if (finalRevAlpha < 0.95) {
            outputValue += gaussian_blur(s_samplers[VKR_BLUR_EXTRA_SLOT], 0, vec2(coord), u_blur_radius, true, true).rgb * finalRevAlpha;
        } else {
            outputValue = sampleLayer(0, uv).rgb * u_opacity[0];
            for (int i = 1; i < c_blur_layer_count; i++) {
                vec4 layerColor = sampleLayer(i, uv);
                float opacity = u_opacity[i];
                float layerAlpha = opacity * layerColor.a;
                outputValue = BlendLayer( i, outputValue, layerColor, opacity );
            }
        }
    }

    outputValue = encodeOutputColor(outputValue);
    o_color = vec4(outputValue, 0);
}
