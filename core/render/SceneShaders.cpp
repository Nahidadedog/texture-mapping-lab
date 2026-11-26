#include "SceneShaders.h"

namespace SceneShaders {

// ---------------- PBR 主着色器 ----------------
// 顶点：输出世界坐标 / 世界法线 / uv / 阴影图坐标。
// uNormalMatrix = (model^-1)^T 的 3x3 部分：非均匀缩放时法线不能直接乘 model。
const char* const kPbrVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;
uniform mat4 uModel;
uniform mat4 uViewProj;
uniform mat3 uNormalMatrix;
uniform mat4 uLightViewProj;
out vec3 vWorldPos;
out vec3 vNormal;
out vec2 vUv;
out vec4 vShadowCoord;
void main()
{
    vec4 world = uModel * vec4(aPos, 1.0);
    vWorldPos = world.xyz;
    vNormal = normalize(uNormalMatrix * aNormal);
    vUv = aUv;
    vShadowCoord = uLightViewProj * world;
    gl_Position = uViewProj * world;
}
)GLSL";

// 片元：Cook-Torrance 直接光 + 阴影 PCF + 环境贴图近似 IBL + ACES 色调映射
const char* const kPbrFrag = R"GLSL(
#version 330 core
in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUv;
in vec4 vShadowCoord;

uniform vec3 uEye;
uniform vec3 uLightDir;            // 指向光源的单位向量
uniform vec3 uLightRadiance;       // 颜色 * 强度
uniform bool uHasShadow;
uniform sampler2DShadow uShadowMap;
uniform float uShadowBias;
uniform bool uHasEnv;
uniform samplerCube uEnv;
uniform float uEnvMaxLod;
uniform float uEnvIntensity;
uniform vec3 uAmbientSky;
uniform vec3 uAmbientGround;

uniform bool uHasBaseColorTex;
uniform sampler2D uBaseColorTex;
uniform bool uBaseColorTexIsLinear;
uniform bool uHasMrTex;
uniform sampler2D uMrTex;
uniform bool uHasNormalTex;
uniform sampler2D uNormalTex;
uniform bool uHasEmissiveTex;
uniform sampler2D uEmissiveTex;
uniform vec4 uBaseColorFactor;
uniform float uMetallic;
uniform float uRoughness;
uniform float uNormalScale;
uniform vec3 uEmissiveFactor;
uniform int uAlphaMode;            // 0 OPAQUE, 1 MASK, 2 BLEND
uniform float uAlphaCutoff;
uniform float uExposure;

out vec4 fragColor;

const float PI = 3.14159265358979;

// GGX / Trowbridge-Reitz 法线分布
float distributionGGX(vec3 N, vec3 H, float a)
{
    float a2 = a * a;
    float d = dot(N, H) * dot(N, H) * (a2 - 1.0) + 1.0;
    return a2 / (PI * d * d + 1e-7);
}

// Smith 几何项（Schlick-GGX，k 按直接光取 roughness^2 的近似）
float geometrySmith(vec3 N, vec3 V, vec3 L, float roughness)
{
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    float gv = dot(N, V) / (dot(N, V) * (1.0 - k) + k);
    float gl = dot(N, L) / (dot(N, L) * (1.0 - k) + k);
    return gv * gl;
}

vec3 fresnelSchlick(float cosTheta, vec3 F0)
{
    return F0 + (vec3(1.0) - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

// 用屏幕空间导数重建切线基，模型不需要带 TANGENT 属性。
// 参考 Christian Schüler "Followup: Normal Mapping Without Precomputed Tangents"
vec3 perturbNormal(vec3 N, vec3 V, vec2 uv, vec3 mapN)
{
    vec3 dp1 = dFdx(vWorldPos);
    vec3 dp2 = dFdy(vWorldPos);
    vec2 duv1 = dFdx(uv);
    vec2 duv2 = dFdy(uv);
    vec3 dp2perp = cross(dp2, N);
    vec3 dp1perp = cross(N, dp1);
    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;
    float invmax = inversesqrt(max(dot(T, T), dot(B, B)));
    return normalize(mat3(T * invmax, B * invmax, N) * mapN);
}

// 3x3 PCF。采样器是 sampler2DShadow：深度比较由硬件完成，线性过滤的结果就是可见度。
float shadowVisibility()
{
    if (!uHasShadow)
        return 1.0;
    vec3 coord = vShadowCoord.xyz / vShadowCoord.w * 0.5 + 0.5;
    if (coord.x <= 0.0 || coord.x >= 1.0 || coord.y <= 0.0 || coord.y >= 1.0 || coord.z >= 1.0)
        return 1.0;   // 阴影图覆盖范围之外：当作被照亮
    vec2 texel = 1.0 / vec2(textureSize(uShadowMap, 0));
    float sum = 0.0;
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y)
            sum += texture(uShadowMap, vec3(coord.xy + vec2(float(x), float(y)) * texel, coord.z - uShadowBias));
    return sum / 9.0;
}

// 立方体贴图里存的是 sRGB 编码的 8 位颜色，先解码到线性空间再参与光照
vec3 envSample(vec3 dir, float lod)
{
    return pow(textureLod(uEnv, dir, lod).rgb, vec3(2.2));
}

// Narkowicz 的 ACES 拟合
vec3 acesFilm(vec3 x)
{
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

void main()
{
    vec4 baseColor = uBaseColorFactor;
    if (uHasBaseColorTex) {
        vec4 texel = texture(uBaseColorTex, vUv);
        if (uBaseColorTexIsLinear)
            texel.rgb = pow(texel.rgb, vec3(2.2));
        baseColor *= texel;
    }
    if (uAlphaMode == 1 && baseColor.a < uAlphaCutoff)
        discard;

    vec3 N = normalize(vNormal);
    if (!gl_FrontFacing)
        N = -N;
    vec3 V = normalize(uEye - vWorldPos);
    if (uHasNormalTex) {
        vec3 mapN = texture(uNormalTex, vUv).xyz * 2.0 - 1.0;
        mapN.xy *= uNormalScale;
        N = perturbNormal(N, V, vUv, normalize(mapN));
    }

    float metallic = clamp(uMetallic, 0.0, 1.0);
    float roughness = clamp(uRoughness, 0.05, 1.0);
    if (uHasMrTex) {
        vec3 mr = texture(uMrTex, vUv).rgb;   // g = 粗糙度, b = 金属度
        roughness *= mr.g;
        metallic *= mr.b;
        roughness = clamp(roughness, 0.05, 1.0);
        metallic = clamp(metallic, 0.0, 1.0);
    }

    // 电介质的 F0 约 0.04，金属则由基础色决定
    vec3 F0 = mix(vec3(0.04), baseColor.rgb, metallic);

    // ---------- 直接光：Cook-Torrance ----------
    vec3 L = normalize(uLightDir);
    vec3 H = normalize(V + L);
    float NdotV = max(dot(N, V), 1e-4);
    float NdotL = max(dot(N, L), 0.0);
    float NdotH = max(dot(N, H), 0.0);
    float VdotH = max(dot(V, H), 0.0);
    float D = distributionGGX(N, H, roughness * roughness);
    float G = geometrySmith(N, V, L, roughness);
    vec3 F = fresnelSchlick(VdotH, F0);
    vec3 specular = (D * G * F) / (4.0 * NdotV * max(NdotH, 1e-4) + 1e-5);
    vec3 kD = (vec3(1.0) - F) * (1.0 - metallic);
    vec3 direct = (kD * baseColor.rgb / PI + specular) * uLightRadiance * NdotL * shadowVisibility();

    // ---------- 间接光 ----------
    vec3 R = reflect(-V, N);
    vec3 Fenv = F0 + (max(vec3(1.0 - roughness), F0) - F0) * pow(clamp(1.0 - NdotV, 0.0, 1.0), 5.0);
    vec3 ambient;
    if (uHasEnv) {
        // 漫反射：最高一级 mip 近似"整张环境图的平均辐照度"
        // 镜面：按粗糙度在 mip 链上取级（严格的预过滤要按 GGX 卷积，这里取近似）
        vec3 irradiance = envSample(N, uEnvMaxLod);
        vec3 prefiltered = envSample(R, roughness * uEnvMaxLod);
        ambient = (kD * irradiance * baseColor.rgb + prefiltered * Fenv) * uEnvIntensity;
    } else {
        // 没有环境图时用天空 / 地面两色的半球环境光
        vec3 hemi = mix(uAmbientGround, uAmbientSky, N.y * 0.5 + 0.5);
        ambient = hemi * baseColor.rgb * (1.0 - metallic * 0.7);
    }

    vec3 emissive = uEmissiveFactor;
    if (uHasEmissiveTex)
        emissive *= texture(uEmissiveTex, vUv).rgb;

    vec3 color = direct + ambient + emissive;
    color = acesFilm(color * uExposure);
    color = pow(color, vec3(1.0 / 2.2));
    fragColor = vec4(color, baseColor.a);
}
)GLSL";

// ---------------- 阴影深度 pass ----------------
// 沿法线偏移一点再写入深度图：消除 acne 的同时比单纯加大深度偏移更少 peter-panning
const char* const kShadowVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
uniform mat4 uModel;
uniform mat4 uLightViewProj;
uniform float uNormalOffset;
void main()
{
    vec3 worldNormal = normalize(mat3(uModel) * aNormal);
    vec3 worldPos = (uModel * vec4(aPos, 1.0)).xyz + worldNormal * uNormalOffset;
    gl_Position = uLightViewProj * vec4(worldPos, 1.0);
}
)GLSL";

const char* const kShadowFrag = R"GLSL(
#version 330 core
void main() {}
)GLSL";

// ---------------- 网格地面 ----------------
// 单位四边形放大成大平面，片元里用导数算网格线，离相机越远越淡
const char* const kGridVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uViewProj;
uniform vec3 uCenter;
uniform float uExtent;
out vec3 vWorldPos;
void main()
{
    vec3 world = uCenter + vec3(aPos.x, 0.0, aPos.z) * uExtent;
    vWorldPos = world;
    gl_Position = uViewProj * vec4(world, 1.0);
}
)GLSL";

const char* const kGridFrag = R"GLSL(
#version 330 core
in vec3 vWorldPos;
uniform vec3 uEye;
uniform float uCell;
uniform vec3 uColor;
uniform float uFadeRadius;
out vec4 fragColor;

// 到最近一条网格线的距离（以像素为单位），小于 1 像素的地方画线
float gridFactor(vec2 p, float cell)
{
    vec2 c = p / cell;
    vec2 g = abs(fract(c - 0.5) - 0.5) / fwidth(c);
    return 1.0 - min(min(g.x, g.y), 1.0);
}

void main()
{
    float minor = gridFactor(vWorldPos.xz, uCell) * 0.25;
    float major = gridFactor(vWorldPos.xz, uCell * 10.0) * 0.55;
    // X / Z 坐标轴加粗
    vec2 axisDist = abs(vWorldPos.xz) / fwidth(vWorldPos.xz);
    float axis = (1.0 - min(min(axisDist.x, axisDist.y), 1.0)) * 0.9;
    float alpha = max(max(minor, major), axis);
    float dist = length(vWorldPos.xz - uEye.xz);
    alpha *= 1.0 - smoothstep(uFadeRadius * 0.3, uFadeRadius, dist);
    if (alpha < 0.01)
        discard;
    fragColor = vec4(uColor, alpha);
}
)GLSL";

// ---------------- 纯色几何（包围盒线框） ----------------
const char* const kFlatVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uMvp;
void main()
{
    gl_Position = uMvp * vec4(aPos, 1.0);
}
)GLSL";

const char* const kFlatFrag = R"GLSL(
#version 330 core
uniform vec4 uColor;
out vec4 fragColor;
void main() { fragColor = uColor; }
)GLSL";

} // namespace SceneShaders
