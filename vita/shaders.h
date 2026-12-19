#pragma once
inline constexpr const char *kVertex_car = R"CG(#define FLOAT3(x, y, z) float3(x, y, z)
void main(
    float3 position,
    float4 normal,
    float4 paint,
    uniform float4 c[18],
    uniform float4 window_scale,
    uniform float4 window_offset,
    float4 out o_position : POSITION,
    float4 out o_color : COLOR0)
{
    float4 p = c[0] * position.x + c[1] * position.y + c[2] * position.z + c[3];
    float3 light = max(c[6].xyz * normal.x + c[7].xyz * normal.y + c[8].xyz * normal.z, FLOAT3(0.0f, 0.0f, 0.0f));
    float3 shade = c[9].xyz * light.x + c[10].xyz * light.y + c[11].xyz * light.z + c[12].xyz;
    shade = min(shade * paint.xyz, c[14].xxx);
    o_position.xyz = (p.xyz * c[4].xyz + p.www * c[5].xyz) * window_scale.xyz + p.www * window_offset.xyz;
    o_position.w = p.w;
    o_color.xyz = shade * (1.0f / 255.0f);
    o_color.w = 1.0f;
}
)CG";
inline constexpr const char *kFragment_color = R"CG(float4 main(float4 color : COLOR0) : COLOR
{
    return color;
}
)CG";
