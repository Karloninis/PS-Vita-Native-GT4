#pragma once

#include "fast.hpp"

#include <cstdio>
#include <string>

namespace ps2::gs::fast {

enum class Language { Cg, Glsl };

struct Quick {
    bool on = false;
    bool above = false;
    bool hold = false;
    float how[4] = {};
    float fog[4] = {};
    float low = 0, high = 0;
    std::uint32_t bits() const { return on | above << 1 | hold << 2; }
};
inline Quick quick_of(const Draw &d) {
    const PixelKey k = d.pixel;
    Quick q;
    q.low = d.alpha_low, q.high = d.alpha_high;
    if (k.shine()) {
        q.on = true;
        q.how[1] = 1.9921875f * 1.9921875f, q.how[2] = -0.0019f * 1.9921875f;
        return q;
    }
    if (k.own || k.tone || k.special || (k.texture ? k.function != 0 : !k.fog) || (k.unit && k.blend && k.c && (k.c == 1 || k.alpha_test))) return q;
    q.on = true;
    q.above = k.alpha_test == 1 && d.alpha_high >= 1.0f;
    const bool with = k.texture && k.texture_alpha;
    q.how[0] = k.texture ? 1.9921875f : 1.0f;
    q.how[1] = with ? 1.9921875f : 1.0f;
    q.how[2] = with ? -0.0019f : 0.0f;
    q.how[3] = k.texture && k.fog ? -0.0038f : -0.0019f;
    if (k.unit && k.blend) {
        if (k.c == 0 || k.c == 3) q.how[1] *= 1.9921875f, q.how[2] *= 1.9921875f, q.low *= 1.9921875f, q.high *= 1.9921875f;
        else q.how[1] = 0, q.how[2] = d.fix;
        if (k.a == 0 && k.c != 3) q.how[3] -= 0.0019f / (k.c == 2 ? std::max(d.fix, 0.1f) : 1.0f);
    }
    for (int n = 0; n < 3; ++n) q.fog[n] = d.fog[n];
    q.fog[3] = k.fog;
    return q;
}
inline const char *const kQuickEnd = R"(    float through = 1.0 - mistiness.w * (1.0 - clear * 0.99609375);
    shade = float4(tint.xyz * (how.x * through), tint.w * how.y);
    mist = float4(mistiness.xyz * (mistiness.w * (1.0 - clear) * 0.99609375) + how.w, how.z);
)";

inline std::string vertex_text(Language l, bool quick = false) {
    if (quick) {
        const std::string body = std::string(R"(
    place = float4(corner.x * scale.x + offset.x, corner.y * scale.y + offset.y, depth * scale.z + offset.z, 1.0);
    tc = float3(st.x * map.x + map.z * st.z, st.y * map.y + map.w * st.z, st.z);
    float clear = haze;
    float4 tint = paint;
)") + kQuickEnd;
        if (l == Language::Cg)
            return std::string(R"(void main(float2 corner, float depth, float4 paint, float3 st, float haze, uniform float4 scale, uniform float4 offset, uniform float4 map, uniform float4 mistiness, uniform float4 how,
    out float4 place : POSITION, out float3 tc : TEXCOORD0, out float4 shade : TEXCOORD1, out float4 mist : TEXCOORD2) {)") + body + "}\n";
        return std::string(R"(#version 320 es
#define float2 vec2
#define float3 vec3
#define float4 vec4
precision highp float;
layout(location = 0) in float2 corner; layout(location = 1) in float depth; layout(location = 2) in float4 paint; layout(location = 3) in float3 st; layout(location = 4) in float haze;
uniform float4 scale, offset, map, mistiness, how;
out float3 tc; out float4 shade; out float4 mist;
void main() { float4 place;)") + body + "    gl_Position = place;\n}\n";
    }
    static const char *const body = R"(
    place = float4(corner.x * scale.x + offset.x, corner.y * scale.y + offset.y, depth * scale.z + offset.z, 1.0);
    tc = float4(st.x * map.x + map.z * st.z, st.y * map.y + map.w * st.z, st.z, haze);
    color = paint;
)";
    if (l == Language::Cg)
        return std::string(R"(void main(float2 corner, float depth, float4 paint, float3 st, float haze, uniform float4 scale, uniform float4 offset, uniform float4 map,
    out float4 place : POSITION, out float4 tc : TEXCOORD0, out float4 color : COLOR0) {)") + body + "}\n";
    return std::string(R"(#version 320 es
#define float2 vec2
#define float3 vec3
#define float4 vec4
precision highp float;
layout(location = 0) in float2 corner; layout(location = 1) in float depth; layout(location = 2) in float4 paint; layout(location = 3) in float3 st; layout(location = 4) in float haze;
uniform float4 scale, offset, map;
out float4 tc; out float4 color;
void main() { float4 place;)") + body + "    gl_Position = place;\n}\n";
}

inline std::string model_text(Language l, Look look, bool quick = false) {
    std::string t;
    switch (look) {
    case Look::Paint:
        t = R"(    float4 shade = clamp(paint * 255.0 * light[0] + light[1], float4(0.0, 0.0, 0.0, 0.0), light[2]);
    float2 uv = st * fine.y;
)";
        break;
    case Look::Morph:
        t = R"(    float3 spot = spot1 * light[3].x + spot2 * light[3].y;
    float4 between = floor((paint * light[3].x + paint2 * light[3].y) * 255.0 + 0.01);
    float4 shade = clamp(between * light[0] + light[1], float4(0.0, 0.0, 0.0, 0.0), light[2]);
    float2 uv = (st * light[3].x + st2 * light[3].y) * fine.y;
)";
        break;
    case Look::Lamps:
        t = R"(    float3 n = normal.xyz * fine.x;
    float4 d = max(light[0] * n.x + light[1] * n.y + light[2] * n.z, float4(0.0, 0.0, 0.0, 0.0));
    float4 e = max(light[8] * n.x + light[9] * n.y + light[10] * n.z, float4(0.0, 0.0, 0.0, 0.0));
    float4 e2 = e * e;
    float4 e4 = e2 * e2;
    float4 e8 = e4 * e4;
    e = e4 * power.x + e8 * power.y + e8 * e8 * power.z;
    float4 shade = light[3] + light[4] * d.x + light[5] * d.y + light[6] * d.z + light[7] * d.w + light[11] * e.x + light[12] * e.y + light[13] * e.z + light[14] * e.w;
    shade = clamp(shade, float4(0.0, 0.0, 0.0, 0.0), light[15]);
    float2 uv = st * fine.y;
)";
        break;
    case Look::Mirror:
        t = R"(    float3 n = normal.xyz * fine.x;
    float3 v = spot.xyz - light[3].xyz;
    float d = dot(v, n);
    float3 r = v - n * (2.0 * d);
    float per = 1.0 / sqrt(dot(v, v));
    float3 g = (light[0].xyz * r.x + light[1].xyz * r.y + light[2].xyz * r.z) * per + float3(0.0, 0.0, 1.0);
    float h = 0.5 / sqrt(dot(g, g));
    float2 uv = float2(g.x * h + 0.5, 0.5 - g.y * h);
    float4 shade = clamp(paint * 255.0 * (light[4] + light[5] * (min(d, 0.0) * per)), float4(0.0, 0.0, 0.0, 0.0), float4(255.0, 255.0, 255.0, 255.0));
)";
        break;
    case Look::Around:
        t = R"(    float3 n = normal.xyz * fine.x;
    float3 v = spot.xyz - light[3].xyz;
    float d = dot(v, n);
    float3 r = v - n * (2.0 * d);
    float per = 1.0 / sqrt(dot(v, v));
    float3 g = light[0].xyz * r.x + light[1].xyz * r.y + light[2].xyz * r.z;
    float a = g.x - g.z;
    float b = g.x + g.z;
    float turn = a < 0.0 ? (b < 0.0 ? g.z / g.x + 4.0 : 2.0 - g.x / g.z) : (b < 0.0 ? 6.0 - g.x / g.z : g.z / g.x);
    float y = g.y * per;
    float2 uv = float2(turn * light[0].w + light[1].w, (y * y + 2.0) * y * light[2].w + light[3].w);
    float4 shade = clamp(paint * 255.0 * (light[4] + light[5] * (min(d, 0.0) * per)), float4(0.0, 0.0, 0.0, 0.0), float4(255.0, 255.0, 255.0, 255.0));
)";
        break;
    case Look::Gleam:
        t = R"(    float3 n = normal.xyz * fine.x;
    float3 v = spot.xyz - light[3].xyz;
    float3 r = v - n * (2.0 * dot(v, n));
    float g = max((light[0].x * r.x + light[1].x * r.y + light[2].x * r.z) / sqrt(dot(v, v)), 0.0);
    g = g * g;
    g = g * g;
    float g8 = g * g;
    g = g * power.x + g8 * power.y + g8 * g8 * power.z;
    float4 shade = clamp(float4(light[4].xyz * g, 128.0), float4(0.0, 0.0, 0.0, 0.0), float4(255.0, 255.0, 255.0, 255.0));
    float2 uv = st * fine.y;
)";
        break;
    }
    t += R"(    float4 p = across * spot.x + down * spot.y + ahead * spot.z + from;
    float q = 1.0 / p.w;
    float2 corner = floor((p.xy * q * size.xy + base.xy) * 16.0);
    float depth = floor(p.z * q * size.z + base.z);
    place = float4(corner.x * scale.x + offset.x, corner.y * scale.y + offset.y, depth * scale.z + offset.z, 1.0) * p.w;
    float clear = clamp(floor(min(p.w, fine.z) * q * size.w + base.w) / 255.0, 0.0, 1.0);
)";
    if (quick) {
        const std::size_t lit = t.find("float4 shade = ");
        t.replace(lit, 15, "float4 lit = ");
        for (std::size_t at; (at = t.find("shade = clamp(shade,")) != std::string::npos;) t.replace(at, 20, "lit = clamp(lit,");
        t += std::string(R"(    tc = float3(uv.x * map.x + map.z, uv.y * map.y + map.w, 1.0);
    float4 tint = floor(lit + 0.01) / 255.0;
)") + kQuickEnd;
    } else
        t += R"(    tc = float4(uv.x * map.x + map.z, uv.y * map.y + map.w, 1.0, clear);
    color = floor(shade + 0.01) / 255.0;
)";
    const bool pair = look == Look::Morph, paint = look == Look::Paint || pair || reflects(look), normal = look != Look::Paint && !pair, st = !reflects(look), power = look == Look::Lamps || look == Look::Gleam;
    const std::string lights = std::to_string(kLights[static_cast<int>(look)]);
    if (l == Language::Cg)
        return std::string(pair ? "void main(float3 spot1, float3 spot2, float4 paint2, float2 st2" : "void main(float3 spot") + (paint ? ", float4 paint" : "") + (normal ? ", float4 normal" : "") + (st ? ", float2 st" : "") + R"(, uniform float4 scale, uniform float4 offset, uniform float4 map,
    uniform float4 across, uniform float4 down, uniform float4 ahead, uniform float4 from, uniform float4 size, uniform float4 base, uniform float4 fine, )" + (power ? "uniform float4 power, " : "") + (quick ? "uniform float4 mistiness, uniform float4 how, " : "") + "uniform float4 light[" + lights + "],\n    out float4 place : POSITION, " +
               (quick ? "out float3 tc : TEXCOORD0, out float4 shade : TEXCOORD1, out float4 mist : TEXCOORD2" : "out float4 tc : TEXCOORD0, out float4 color : COLOR0") + ") {\n" + t + "}\n";
    return std::string(R"(#version 320 es
#define float2 vec2
#define float3 vec3
#define float4 vec4
precision highp float;
layout(location = 0) in float3 )") + (pair ? "spot1; layout(location = 5) in float3 spot2; layout(location = 6) in float4 paint2; layout(location = 7) in float2 st2" : "spot") + R"(; layout(location = 1) in float4 paint; layout(location = 2) in float2 st; layout(location = 3) in float4 normal;
uniform float4 scale, offset, map, across, down, ahead, from, size, base, fine, power, mistiness, how, light[)" + lights + "];\n" + (quick ? "out float3 tc; out float4 shade; out float4 mist;\n" : "out float4 tc; out float4 color;\n") + "void main() { float4 place;\n" + t + "    gl_Position = place;\n}\n";
}

struct Place { std::uint8_t offset, count; enum Kind : std::uint8_t { Float, S16, S8, U8 } kind; };
inline Place spot_of(Form f) { return {0, 3, f == Form::Small ? Place::S16 : Place::Float}; }
inline Place paint_of(Form) { return {12, 4, Place::U8}; }
inline Place st_of(Form f) { return {static_cast<std::uint8_t>(f == Form::Small ? 8 : 16), 2, f == Form::Small ? Place::S16 : Place::Float}; }
inline Place normal_of(Form f, Look l) { return f == Form::Small ? Place{static_cast<std::uint8_t>(reflects(l) ? 8 : 12), 4, Place::S8} : Place{24, 4, Place::S16}; }

inline std::string number(float v) {
    char s[32];
    std::snprintf(s, sizeof s, "%.5f", static_cast<double>(v));
    return s;
}
inline std::string pixel_body(PixelKey k, Quick quick = {}) {
    std::string t;
    const auto operand = [](unsigned which, const char *src, const char *dst) { return which == 0 ? src : which == 1 ? dst : "none3"; };
    if (k.shine()) {
        t += "    half3 more = tex2D(table, clamp(spot.xy * limits.xy + limits.zw, window.xy, window.zw)).rgb * test.rgb - 0.0038;\n";
        t += quick.on ? "    half much = tex2D(image, tc.xy).a * shade.a + mist.a;\n" : "    half much = saturate(tex2D(image, tc.xy).a * color.a * 1.9921875 - 0.0019) * 1.9921875;\n";
        t += "    half4 c = half4(saturate(more) * much * 2.007874, 1.0);\n";
        return t;
    }
    if (k.places()) {
        t += "    half4 c = half4(0.0, 0.0, 0.0, 0.0);\n";
        for (unsigned n = 0; n < k.places(); ++n) {
            const std::string at = "tc.xy + places[" + std::to_string(n) + "].xy";
            t += "    c += tex2D(image, " + (k.clamp ? "clamp(" + at + ", limits.xy, limits.zw)" : at) + ") * places[" + std::to_string(n) + "].z;\n";
        }
        if (k.set_alpha) t += "    c = c.aaaa * 0.99216;\n";
        return t;
    }
    if (k.curve()) {
        t += "    half4 c = saturate(tex2D(image, tc.xy) * color * 1.9921875 - 0.0019);\n";
        return t + "    c.rgb = saturate((((c.rgb * half(" + number(kCurve[3]) + ") + half(" + number(kCurve[2]) + ")) * c.rgb + half(" + number(kCurve[1]) + ")) * c.rgb + half(" + number(kCurve[0]) + ")) * c.rgb);\n";
    }
    if (k.special && !k.tone && !k.function) {
        t += "    float2 p = tc.xy - 0.5;\n    half4 c = tex2D(image, p + 0.5);\n";
        for (int n = 1; n < 16; ++n) t += "    p = float2(p.x * limits.x + p.y * limits.y, p.y * limits.x - p.x * limits.y);\n    c += tex2D(image, p + 0.5);\n";
        return t + "    c = c * 0.0625;\n";
    }
    if (k.special) {
        t += "    half4 c = (saturate(tex2D(image, tc.xy) * color * 1.9921875 - 0.0019) + saturate(tex2D(image, tc.xy + limits.xy) * color * 1.9921875 - 0.0019)) * 0.5;\n";
        if (k.tone) t += "    c.rgb = half3(tex2D(table, float2(c.r * 0.99609375 + 0.001953125, 0.5)).r, tex2D(table, float2(c.g * 0.99609375 + 0.001953125, 0.5)).g, tex2D(table, float2(c.b * 0.99609375 + 0.001953125, 0.5)).b);\n";
        return t;
    }
    if (k.tone) {
        t += "    half4 c = half4(tex2D(image, float2(last.r * 0.99609375 + 0.001953125, 0.5)).r, tex2D(image, float2(last.g * 0.99609375 + 0.001953125, 0.5)).g, tex2D(image, float2(last.b * 0.99609375 + 0.001953125, 0.5)).b, last.a);\n";
        return t;
    }
    if (quick.on) {
        if (!k.texture) t += "    half4 c = shade + mist;\n";
        else {
            const std::string look = k.clamp ? "tex2D(image, clamp(" + std::string(k.straight ? "tc.xy" : "tc.xy / tc.z") + ", limits.xy, limits.zw))" : k.straight ? "tex2D(image, tc.xy)" : "tex2Dproj(image, tc)";
            t += k.texture_alpha ? "    half4 c = " + look + " * shade + mist;\n" : "    half4 c = half4(" + look + ".rgb, 1.0) * shade + mist;\n";
        }
        if (quick.hold || k.reads_target() || k.set_alpha || (k.alpha_test && !quick.above)) t += "    c = saturate(c);\n";
    } else t += "    half4 c = color;\n";
    if (k.texture && !quick.on) {
        if (k.own) t += "    half4 t = last;\n";
        else if (k.straight && !k.clamp) t += "    half4 t = tex2D(image, tc.xy);\n";
        else {
            t += k.straight ? "    float2 uv = tc.xy;\n" : "    float2 uv = tc.xy / tc.z;\n";
            if (k.clamp) t += "    uv = clamp(uv, limits.xy, limits.zw);\n";
            t += "    half4 t = tex2D(image, uv);\n";
        }
        switch (k.function) {
        case 0: t += k.texture_alpha ? "    c = saturate(t * c * 1.9921875 - 0.0019);\n" : "    c.rgb = saturate(t.rgb * c.rgb * 1.9921875 - 0.0019);\n"; break;
        case 1: t += k.texture_alpha ? "    c = t;\n" : "    c.rgb = t.rgb;\n"; break;
        case 2: t += k.texture_alpha ? "    c = half4(saturate(t.rgb * c.rgb * 1.9921875 + c.aaa - 0.0019), saturate(t.a + c.a));\n" : "    c.rgb = saturate(t.rgb * c.rgb * 1.9921875 + c.aaa - 0.0019);\n"; break;
        default: t += k.texture_alpha ? "    c = half4(saturate(t.rgb * c.rgb * 1.9921875 + c.aaa - 0.0019), t.a);\n" : "    c.rgb = saturate(t.rgb * c.rgb * 1.9921875 + c.aaa - 0.0019);\n"; break;
        }
    }
    if (k.alpha_test == 1) t += quick.above ? "    if (c.a < test.x) discard;\n" : "    if (c.a < test.x || c.a > test.y) discard;\n";
    if (k.alpha_test == 2) t += "    if (c.a >= test.x && c.a <= test.y) discard;\n";
    if (k.date) {
        const char *const bit = k.opaque_target ? "1.0" : "last.a";
        t += std::string("    if (") + bit + (k.date == 1 ? " > 0.5) discard;\n" : " < 0.5) discard;\n");
    }
    if (k.fog && !quick.on) t += "    c.rgb = lerp(fog.rgb, c.rgb, half(tc.w)) * 0.99609375 - 0.0019;\n";
    if (k.blend) {
        const std::string a = operand(k.a, "c.rgb", "last.rgb"), b = operand(k.b, "c.rgb", "last.rgb"), d = operand(k.d, "c.rgb", "last.rgb");
        const std::string factor = k.c == 0 || k.c == 3 ? "c.a * 1.9921875" : k.c == 1 ? (k.opaque_target ? "1.0" : "last.a * 1.9921875") : "test.z";
        std::string e = k.a == 2 ? (k.b == 2 ? std::string() : "-" + b) : k.b == 2 ? a : "(" + a + " - " + b + ")";
        if (k.a == k.b) e.clear();
        std::string sum = e.empty() ? std::string() : e + " * (" + factor + ")";
        if (!sum.empty()) sum += " - 0.0019";
        if (k.d != 2) sum = sum.empty() ? d : sum + " + " + d;
        if (sum.empty()) sum = "half3(0.0, 0.0, 0.0)";
        t += "    c.rgb = saturate(" + sum + ");\n";
    }
    if (k.set_alpha) t += "    c.a = c.a < 0.5 ? c.a + 0.50196 : c.a;\n";
    if (k.unit && !k.blend) t += "    c.a = 0.50196078;\n";
    if (k.alpha_bits) t += R"(    float old = floor(last.a * 255.0 + 0.5), fresh = floor(c.a * 255.0 + 0.5);
    float o = floor(old / bits.x), n = floor(fresh / bits.x);
    c.a = (old + ((n - bits.y * floor(n / bits.y)) - (o - bits.y * floor(o / bits.y))) * bits.x) / 255.0;
)";
    return t;
}

enum class Reading { Value, Parameter, Unit };

inline PixelKey program_of(PixelKey k, Reading r) {
    if (!k.reads_target() || (r == Reading::Unit && !(k.tone && !k.special))) {
        k.write_rgb = k.write_a = 1;
        k.unit |= k.blend;
        if (r == Reading::Unit) k.date = 0, k.alpha_bits = 0;
    }
    return k;
}

inline std::string cg_pixel_text(PixelKey k, Reading r, Quick quick = {}) {
    const bool reads = k.reads_target() && r != Reading::Unit;
    std::string t, inputs = quick.on ? std::string(k.texture ? k.straight ? "float2 tc : TEXCOORD0, " : "float3 tc : TEXCOORD0, " : "") + "half4 shade : TEXCOORD1, half4 mist : TEXCOORD2" : std::string("float4 tc : TEXCOORD0, half4 color : COLOR0");
    if (k.scissor || k.lines || k.shine()) inputs += ", float4 spot : WPOS";
    if (reads) inputs += ", __regformat unsigned char4 there : FRAGCOLOR";
    if ((k.texture && !k.own) || k.tone) inputs += ", uniform sampler2D image : TEXUNIT0";
    if ((k.special && k.tone && !k.curve()) || k.shine()) inputs += ", uniform sampler2D table : TEXUNIT1";
    if (k.clamp || (k.special && !k.places() && !k.curve())) inputs += ", uniform float4 limits";
    if (k.places()) inputs += ", uniform float4 places[" + std::to_string(k.places()) + "]";
    if (k.alpha_test || (k.blend && !(quick.on && k.unit)) || k.shine()) inputs += ", uniform float4 test";
    if (k.fog && !quick.on) inputs += ", uniform float4 fog";
    if (k.scissor || k.shine()) inputs += ", uniform float4 window";
    if (k.alpha_bits) inputs += ", uniform float4 bits";
    if (!reads) t = "half4 main(" + inputs + ") : COLOR {\n";
    else if (r == Reading::Value) t = "__nativecolor __regformat unsigned char4 main(" + inputs + ") : COLOR {\n";
    else t = "__nativecolor void main(" + inputs + ", out __regformat unsigned char4 result : COLOR) {\n";
    if (k.scissor) t += "    if (spot.x < window.x || spot.y < window.y || spot.x > window.z || spot.y > window.w) discard;\n";
    if (k.lines) t += k.lines == 2 ? "    if (frac(spot.y * 0.5) < 0.5) discard;\n" : "    if (frac(spot.y * 0.5) > 0.5) discard;\n";
    if (reads) t += "    half4 last = half4(there) * (1.0 / 255.0);\n";
    if (!reads && k.blend) {
        PixelKey plain = k;
        plain.blend = plain.unit = 0;
        t += pixel_body(plain, quick);
        if (k.c == 3) return t + (quick.on ? "    c.rgb = saturate(c.rgb * c.a - 0.0019);\n    return c;\n}\n" : "    c.rgb = saturate(c.rgb * (c.a * 1.9921875) - 0.0019);\n    return c;\n}\n");
        if (quick.on || k.shine()) return t + "    return c;\n}\n";
        if (k.c == 0) t += "    c.a = saturate(c.a * 1.9921875);\n";
        else if (k.c == 1) t += "    c.rgb = saturate(c.rgb * 1.9921875);\n";
        else t += "    c.a = saturate(test.z);\n";
        return t + "    return c;\n}\n";
    }
    t += pixel_body(k, quick);
    if (reads) {
        if (!k.write_rgb) t += "    c.rgb = last.rgb;\n";
        if (!k.write_a) t += "    c.a = last.a;\n";
        const std::string value = "(unsigned char4)(saturate(c) * 255.0 + 0.5)";
        t += r == Reading::Value ? "    return " + value + ";\n}\n" : "    result = " + value + ";\n}\n";
    } else t += "    return c;\n}\n";
    return t;
}

}
