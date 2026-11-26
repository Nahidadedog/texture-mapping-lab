#include "SceneRenderer.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include <QDebug>
#include <QDir>
#include <QImage>
#include <QMatrix3x3>
#include <QMatrix4x4>
#include <QOpenGLFunctions_3_3_Core>
#include <QOpenGLShaderProgram>
#include <QtMath>

#include "Scene.h"
#include "TextureUtils.h"

namespace {

constexpr int kMaxLights = 8;

QOpenGLShaderProgram* makeProgram(const char* vertSrc, const char* fragSrc, const char* name)
{
    auto* program = new QOpenGLShaderProgram;
    if (!program->addShaderFromSourceCode(QOpenGLShader::Vertex, vertSrc)
        || !program->addShaderFromSourceCode(QOpenGLShader::Fragment, fragSrc)
        || !program->link()) {
        qWarning().noquote() << QStringLiteral("着色器编译失败: %1\n%2").arg(QString::fromLatin1(name), program->log());
    }
    return program;
}

// ---------------- PBR 主通道 ----------------
const char* kPbrVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;
layout(location = 3) in vec4 aTangent;
uniform mat4 uModel;
uniform mat4 uViewProj;
uniform mat3 uNormalMatrix;
out vec3 vWorldPos;
out vec3 vNormal;
out vec2 vUv;
out vec4 vTangent;
void main()
{
    vec4 world = uModel * vec4(aPos, 1.0);
    vWorldPos = world.xyz;
    vNormal = normalize(uNormalMatrix * aNormal);
    vTangent = vec4(normalize(uNormalMatrix * aTangent.xyz), aTangent.w);
    vUv = aUv;
    gl_Position = uViewProj * world;
}
)GLSL";

const char* kPbrFrag = R"GLSL(
#version 330 core
const float PI = 3.14159265359;
const int MAX_LIGHTS = 8;

in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUv;
in vec4 vTangent;
out vec4 fragColor;

uniform vec3 uEyePos;

uniform vec4 uBaseColorFactor;
uniform float uMetallic;
uniform float uRoughness;
uniform vec3 uEmissive;
uniform float uEmissiveStrength;
uniform float uNormalScale;
uniform float uOcclusionStrength;
uniform bool uAlphaMask;
uniform float uAlphaCutoff;

uniform bool uHasBaseColorTex;
uniform bool uHasMRTex;
uniform bool uHasNormalTex;
uniform bool uHasAOTex;
uniform bool uHasEmissiveTex;
uniform sampler2D uBaseColorTex;
uniform sampler2D uMRTex;
uniform sampler2D uNormalTex;
uniform sampler2D uAOTex;
uniform sampler2D uEmissiveTex;

uniform vec3 uSunDir;
uniform vec3 uSunColor;
uniform float uSunIntensity;
uniform float uSunStrength;
uniform bool uShadowsEnabled;
uniform float uShadowSoftness;
uniform float uShadowBias;
uniform mat4 uLightSpaceMatrix;
uniform sampler2D uShadowMap;

uniform int uLightCount;
uniform vec3 uLightPos[MAX_LIGHTS];
uniform vec3 uLightColor[MAX_LIGHTS];
uniform float uLightIntensity[MAX_LIGHTS];
uniform float uLightRange[MAX_LIGHTS];

uniform samplerCube uEnv;
uniform bool uUseEnv;
uniform float uEnvIntensity;
uniform float uEnvMaxLod;

uniform int uDebugView;

vec3 fresnelSchlick(float cosTheta, vec3 F0)
{
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

float distributionGGX(vec3 N, vec3 H, float roughness)
{
    float a = roughness * roughness;
    float a2 = a * a;
    float NdotH = max(dot(N, H), 0.0);
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1e-6);
}

float geometrySchlickGGX(float NdotV, float roughness)
{
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return NdotV / (NdotV * (1.0 - k) + k);
}

float geometrySmith(vec3 N, vec3 V, vec3 L, float roughness)
{
    float NdotV = max(dot(N, V), 0.0);
    float NdotL = max(dot(N, L), 0.0);
    return geometrySchlickGGX(NdotV, roughness) * geometrySchlickGGX(NdotL, roughness);
}

vec3 pbrLight(vec3 N, vec3 V, vec3 L, vec3 radiance, vec3 albedo, float metallic, float roughness, vec3 F0)
{
    float NdotL = max(dot(N, L), 0.0);
    if (NdotL <= 0.0)
        return vec3(0.0);
    vec3 H = normalize(V + L);
    float D = distributionGGX(N, H, roughness);
    float G = geometrySmith(N, V, L, roughness);
    vec3 F = fresnelSchlick(max(dot(H, V), 0.0), F0);
    float NdotV = max(dot(N, V), 1e-4);
    vec3 specular = (D * G * F) / (4.0 * NdotV * NdotL + 1e-4);
    vec3 kd = (vec3(1.0) - F) * (1.0 - metallic);
    return (kd * albedo / PI + specular) * radiance * NdotL;
}

float shadowFactor(vec3 N, vec3 L)
{
    vec4 lightSpace = uLightSpaceMatrix * vec4(vWorldPos + N * uShadowBias * 4.0, 1.0);
    vec3 proj = lightSpace.xyz / lightSpace.w * 0.5 + 0.5;
    if (proj.z > 1.0 || proj.z < 0.0 || proj.x < 0.0 || proj.x > 1.0 || proj.y < 0.0 || proj.y > 1.0)
        return 1.0;
    float bias = max(uShadowBias * (1.0 - dot(N, L)), uShadowBias * 0.15);
    vec2 texel = 1.0 / vec2(textureSize(uShadowMap, 0));
    float sum = 0.0;
    int samples = 0;
    int radius = int(clamp(uShadowSoftness, 1.0, 3.0));
    for (int y = -radius; y <= radius; ++y) {
        for (int x = -radius; x <= radius; ++x) {
            float depth = texture(uShadowMap, proj.xy + vec2(x, y) * texel).r;
            sum += (proj.z - bias > depth) ? 0.0 : 1.0;
            ++samples;
        }
    }
    return sum / float(samples);
}

// 立方体贴图由 RGBA8 全景图生成，这里手动做 sRGB -> 线性近似
vec3 envSample(vec3 dir, float lod)
{
    return pow(textureLod(uEnv, dir, lod).rgb, vec3(2.2)) * uEnvIntensity;
}

void main()
{
    vec4 baseColor = uBaseColorFactor;
    if (uHasBaseColorTex)
        baseColor *= texture(uBaseColorTex, vUv);
    if (uAlphaMask && baseColor.a < uAlphaCutoff)
        discard;

    vec3 albedo = baseColor.rgb;
    float metallic = uMetallic;
    float roughness = clamp(uRoughness, 0.05, 1.0);
    if (uHasMRTex) {
        vec4 mr = texture(uMRTex, vUv);
        roughness = clamp(uRoughness * mr.g, 0.05, 1.0);
        metallic = uMetallic * mr.b;
    }
    float ao = 1.0;
    if (uHasAOTex) {
        float sampled = texture(uAOTex, vUv).r;
        ao = mix(1.0, sampled, uOcclusionStrength);
    }

    vec3 N = normalize(vNormal);
    if (!gl_FrontFacing)
        N = -N;
    if (uHasNormalTex) {
        vec3 T = normalize(vTangent.xyz - N * dot(N, vTangent.xyz));
        vec3 B = cross(N, T) * vTangent.w;
        vec3 tangentNormal = texture(uNormalTex, vUv).xyz * 2.0 - 1.0;
        tangentNormal.xy *= uNormalScale;
        N = normalize(mat3(T, B, N) * tangentNormal);
    }
    vec3 V = normalize(uEyePos - vWorldPos);

    if (uDebugView == 1) { fragColor = vec4(albedo, 1.0); return; }
    if (uDebugView == 2) { fragColor = vec4(N * 0.5 + 0.5, 1.0); return; }
    if (uDebugView == 3) { fragColor = vec4(vec3(roughness), 1.0); return; }
    if (uDebugView == 4) { fragColor = vec4(vec3(metallic), 1.0); return; }
    if (uDebugView == 5) { fragColor = vec4(vec3(ao), 1.0); return; }

    vec3 F0 = mix(vec3(0.04), albedo, metallic);
    vec3 Lo = vec3(0.0);

    vec3 sunL = normalize(uSunDir);
    float sunShadow = 1.0;
    if (uShadowsEnabled)
        sunShadow = shadowFactor(N, sunL);
    if (uDebugView == 6) { fragColor = vec4(vec3(sunShadow) * uSunColor, 1.0); return; }
    if (uSunStrength > 0.0)
        Lo += pbrLight(N, V, sunL, uSunColor * uSunIntensity, albedo, metallic, roughness, F0) * sunShadow;

    for (int i = 0; i < MAX_LIGHTS; ++i) {
        if (i >= uLightCount)
            break;
        vec3 d = uLightPos[i] - vWorldPos;
        float dist = length(d);
        vec3 L = d / max(dist, 1e-4);
        float attenuation = 1.0 / max(dist * dist, 0.01);
        if (uLightRange[i] > 0.0) {
            float f = clamp(1.0 - pow(dist / uLightRange[i], 4.0), 0.0, 1.0);
            attenuation *= f * f;
        }
        vec3 radiance = uLightColor[i] * uLightIntensity[i] * attenuation;
        Lo += pbrLight(N, V, L, radiance, albedo, metallic, roughness, F0);
    }

    vec3 ambient;
    if (uUseEnv) {
        vec3 irradiance = envSample(N, uEnvMaxLod - 1.5);
        vec3 diffuse = irradiance * albedo * (1.0 - metallic);
        vec3 R = reflect(-V, N);
        vec3 prefiltered = envSample(R, roughness * (uEnvMaxLod - 1.0));
        vec3 F = fresnelSchlick(max(dot(N, V), 0.0), F0);
        vec3 specularWeight = F * (1.0 - roughness * 0.5);
        ambient = (diffuse * (vec3(1.0) - F) + prefiltered * specularWeight) * ao;
    } else {
        ambient = albedo * 0.05 * ao * uEnvIntensity;
    }

    vec3 emissive = uEmissive * uEmissiveStrength;
    if (uHasEmissiveTex)
        emissive *= texture(uEmissiveTex, vUv).rgb;

    vec3 color = ambient + Lo * uSunStrength + emissive;
    fragColor = vec4(color, baseColor.a);
}
)GLSL";

// ---------------- 阴影深度通道 ----------------
const char* kShadowVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uLightSpace;
uniform mat4 uModel;
void main()
{
    gl_Position = uLightSpace * uModel * vec4(aPos, 1.0);
}
)GLSL";

const char* kShadowFrag = R"GLSL(
#version 330 core
void main() {}
)GLSL";

// ---------------- 天空盒 ----------------
const char* kSkyVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uProj;
uniform mat4 uViewRot;
out vec3 vDir;
void main()
{
    vDir = aPos;
    vec4 p = uProj * uViewRot * vec4(aPos, 1.0);
    gl_Position = p.xyww;
}
)GLSL";

const char* kSkyFrag = R"GLSL(
#version 330 core
in vec3 vDir;
uniform samplerCube uEnv;
uniform float uEnvIntensity;
out vec4 fragColor;
void main()
{
    vec3 color = pow(texture(uEnv, vDir).rgb, vec3(2.2)) * uEnvIntensity;
    fragColor = vec4(color, 1.0);
}
)GLSL";

// ---------------- 线条（网格 / 选中框） ----------------
const char* kLineVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uViewProj;
void main()
{
    gl_Position = uViewProj * vec4(aPos, 1.0);
}
)GLSL";

const char* kLineFrag = R"GLSL(
#version 330 core
uniform vec4 uColor;
out vec4 fragColor;
void main() { fragColor = uColor; }
)GLSL";

// ---------------- HDR -> 显示 ----------------
const char* kTonemapVert = R"GLSL(
#version 330 core
out vec2 vUv;
void main()
{
    vec2 uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    vUv = uv;
    gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}
)GLSL";

const char* kTonemapFrag = R"GLSL(
#version 330 core
in vec2 vUv;
uniform sampler2D uHdr;
uniform float uExposure;
uniform bool uBypassTonemap;
out vec4 fragColor;

vec3 acesFilm(vec3 x)
{
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}

void main()
{
    vec3 color = texture(uHdr, vUv).rgb;
    if (!uBypassTonemap) {
        color *= uExposure;
        color = acesFilm(color);
    }
    fragColor = vec4(pow(color, vec3(1.0 / 2.2)), 1.0);
}
)GLSL";

const float kSkyCube[] = {
    -1,  1, -1,  -1, -1, -1,   1, -1, -1,   1, -1, -1,   1,  1, -1,  -1,  1, -1,
    -1, -1,  1,  -1, -1, -1,  -1,  1, -1,  -1,  1, -1,  -1,  1,  1,  -1, -1,  1,
     1, -1, -1,   1, -1,  1,   1,  1,  1,   1,  1,  1,   1,  1, -1,   1, -1, -1,
    -1, -1,  1,  -1,  1,  1,   1,  1,  1,   1,  1,  1,   1, -1,  1,  -1, -1,  1,
    -1,  1, -1,   1,  1, -1,   1,  1,  1,   1,  1,  1,  -1,  1,  1,  -1,  1, -1,
    -1, -1, -1,  -1, -1,  1,   1, -1, -1,   1, -1, -1,  -1, -1,  1,   1, -1,  1,
};

constexpr float kGridHalfSize = 20.0f;
constexpr float kGridY = 0.01f;

} // namespace

void FrameStats::pushSample(double ms)
{
    history[historyOffset] = ms;
    historyOffset = (historyOffset + 1) % kHistorySize;
    historyCount = std::min(historyCount + 1, kHistorySize);

    double sum = 0.0;
    minMs = history[0];
    maxMs = history[0];
    for (int i = 0; i < historyCount; ++i) {
        const double v = history[i];
        sum += v;
        minMs = std::min(minMs, v);
        maxMs = std::max(maxMs, v);
    }
    avgMs = historyCount > 0 ? sum / historyCount : 0.0;
}

SceneRenderer::SceneRenderer() = default;

SceneRenderer::~SceneRenderer() = default;

void SceneRenderer::setScene(Scene* scene)
{
    m_scene = scene;
    m_sceneResourcesDirty = true;
}

bool SceneRenderer::setEnvironmentPath(const QString& path)
{
    if (m_envPath == path)
        return false;
    m_envPath = path;
    m_envDirty = true;
    return true;
}

QVector3D SceneRenderer::sunDirection() const
{
    const float azimuth = qDegreesToRadians(m_settings.sunAzimuth);
    const float elevation = qDegreesToRadians(m_settings.sunElevation);
    return QVector3D(std::cos(elevation) * std::sin(azimuth),
                     std::sin(elevation),
                     std::cos(elevation) * std::cos(azimuth)).normalized();
}

void SceneRenderer::reportCpuFrame(double ms, double fps, int fbWidth, int fbHeight)
{
    m_stats.cpuMs = ms;
    m_stats.fps = fps;
    m_stats.framebufferWidth = fbWidth;
    m_stats.framebufferHeight = fbHeight;
    m_stats.pushSample(ms);
}

bool SceneRenderer::ensurePrograms(QOpenGLFunctions_3_3_Core* gl)
{
    if (!m_pbrProgram)
        m_pbrProgram = makeProgram(kPbrVert, kPbrFrag, "pbr");
    if (!m_shadowProgram)
        m_shadowProgram = makeProgram(kShadowVert, kShadowFrag, "shadow");
    if (!m_skyProgram)
        m_skyProgram = makeProgram(kSkyVert, kSkyFrag, "skybox");
    if (!m_lineProgram)
        m_lineProgram = makeProgram(kLineVert, kLineFrag, "line");
    if (!m_tonemapProgram)
        m_tonemapProgram = makeProgram(kTonemapVert, kTonemapFrag, "tonemap");

    if (!m_emptyVao) {
        gl->glGenVertexArrays(1, &m_emptyVao);
    }
    return m_pbrProgram && m_shadowProgram && m_skyProgram && m_lineProgram && m_tonemapProgram;
}

void SceneRenderer::ensureWhiteTexture(QOpenGLFunctions_3_3_Core* gl)
{
    if (m_whiteTexture)
        return;
    const unsigned char white[4] = {255, 255, 255, 255};
    gl->glGenTextures(1, &m_whiteTexture);
    gl->glBindTexture(GL_TEXTURE_2D, m_whiteTexture);
    gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl->glBindTexture(GL_TEXTURE_2D, 0);
}

void SceneRenderer::releaseSceneResources(QOpenGLFunctions_3_3_Core* gl)
{
    for (const MeshGpu& mesh : m_meshGpu) {
        if (mesh.ibo) gl->glDeleteBuffers(1, &mesh.ibo);
        if (mesh.vbo) gl->glDeleteBuffers(1, &mesh.vbo);
        if (mesh.vao) gl->glDeleteVertexArrays(1, &mesh.vao);
    }
    m_meshGpu.clear();
    for (unsigned int texture : m_textureGpu)
        if (texture)
            gl->glDeleteTextures(1, &texture);
    m_textureGpu.clear();
}

void SceneRenderer::rebuildSceneResources(QOpenGLFunctions_3_3_Core* gl)
{
    m_sceneResourcesDirty = false;
    releaseSceneResources(gl);
    if (!m_scene)
        return;

    // 网格
    m_meshGpu.resize(m_scene->meshes.size());
    for (size_t i = 0; i < m_scene->meshes.size(); ++i) {
        const SceneMesh& mesh = m_scene->meshes[i];
        MeshGpu& gpu = m_meshGpu[i];
        if (mesh.vertices.empty() || mesh.indices.empty())
            continue;
        gl->glGenVertexArrays(1, &gpu.vao);
        gl->glGenBuffers(1, &gpu.vbo);
        gl->glGenBuffers(1, &gpu.ibo);
        gl->glBindVertexArray(gpu.vao);
        gl->glBindBuffer(GL_ARRAY_BUFFER, gpu.vbo);
        gl->glBufferData(GL_ARRAY_BUFFER,
                         static_cast<GLsizeiptr>(mesh.vertices.size() * sizeof(float)),
                         mesh.vertices.data(), GL_STATIC_DRAW);
        gl->glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gpu.ibo);
        gl->glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                         static_cast<GLsizeiptr>(mesh.indices.size() * sizeof(unsigned int)),
                         mesh.indices.data(), GL_STATIC_DRAW);
        const GLsizei stride = SceneMesh::kFloatsPerVertex * sizeof(float);
        gl->glEnableVertexAttribArray(0);
        gl->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, nullptr);
        gl->glEnableVertexAttribArray(1);
        gl->glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(3 * sizeof(float)));
        gl->glEnableVertexAttribArray(2);
        gl->glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(6 * sizeof(float)));
        gl->glEnableVertexAttribArray(3);
        gl->glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(8 * sizeof(float)));
        gl->glBindVertexArray(0);
        gpu.indexCount = static_cast<int>(mesh.indices.size());
    }

    // 纹理：baseColor / emissive 用 sRGB 内部格式，其余（法线 / MR / AO）按线性数据上传
    std::vector<bool> srgbUsage(m_scene->textures.size(), false);
    for (const SceneMaterial& material : m_scene->materials) {
        auto markSrgb = [&](int index) {
            if (index >= 0 && index < static_cast<int>(srgbUsage.size()))
                srgbUsage[static_cast<size_t>(index)] = true;
        };
        markSrgb(material.baseColorTex);
        markSrgb(material.emissiveTex);
    }

    m_textureGpu.resize(m_scene->textures.size(), 0);
    for (size_t i = 0; i < m_scene->textures.size(); ++i) {
        const SceneTexture& source = m_scene->textures[i];
        if (source.image.isNull())
            continue;
        const bool srgb = srgbUsage[i];
        const QImage image = source.image.convertToFormat(QImage::Format_RGBA8888);
        GLuint texture = 0;
        gl->glGenTextures(1, &texture);
        gl->glBindTexture(GL_TEXTURE_2D, texture);
        gl->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8,
                         image.width(), image.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE,
                         image.constBits());
        gl->glGenerateMipmap(GL_TEXTURE_2D);
        TextureUtils::applyFilter(gl, GL_TEXTURE_2D, source.minFilter);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, source.magLinear ? GL_LINEAR : GL_NEAREST);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S,
                            source.wrapRepeatS ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T,
                            source.wrapRepeatT ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        gl->glBindTexture(GL_TEXTURE_2D, 0);
        m_textureGpu[i] = texture;
    }
}

void SceneRenderer::rebuildEnvironment(QOpenGLFunctions_3_3_Core* gl)
{
    m_envDirty = false;
    if (m_envTexture) {
        gl->glDeleteTextures(1, &m_envTexture);
        m_envTexture = 0;
    }
    if (m_envPath.isEmpty())
        return;
    QImage panorama(m_envPath);
    if (panorama.isNull()) {
        qWarning().noquote() << QStringLiteral("环境贴图加载失败: %1").arg(m_envPath);
        return;
    }
    constexpr int faceSize = 1024;
    m_envTexture = TextureUtils::createCubeMapFromPanorama(gl, panorama, faceSize);
    m_envMaxLod = static_cast<int>(std::log2(faceSize));
}

void SceneRenderer::ensureShadowMap(QOpenGLFunctions_3_3_Core* gl)
{
    if (m_shadowFbo)
        return;
    gl->glGenFramebuffers(1, &m_shadowFbo);
    gl->glGenTextures(1, &m_shadowTexture);
    gl->glBindTexture(GL_TEXTURE_2D, m_shadowTexture);
    gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, kShadowSize, kShadowSize, 0,
                     GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
    const float border[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    gl->glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, border);
    gl->glBindTexture(GL_TEXTURE_2D, 0);

    gl->glBindFramebuffer(GL_FRAMEBUFFER, m_shadowFbo);
    gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, m_shadowTexture, 0);
    gl->glDrawBuffer(GL_NONE);
    gl->glReadBuffer(GL_NONE);
    const bool complete = gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!complete) {
        qWarning().noquote() << QStringLiteral("阴影贴图 FBO 创建失败");
        gl->glDeleteFramebuffers(1, &m_shadowFbo);
        gl->glDeleteTextures(1, &m_shadowTexture);
        m_shadowFbo = 0;
        m_shadowTexture = 0;
    }
}

void SceneRenderer::releaseRenderTargets(QOpenGLFunctions_3_3_Core* gl)
{
    if (m_hdrFbo) gl->glDeleteFramebuffers(1, &m_hdrFbo);
    if (m_hdrColor) gl->glDeleteTextures(1, &m_hdrColor);
    if (m_hdrDepth) gl->glDeleteRenderbuffers(1, &m_hdrDepth);
    if (m_resolveFbo) gl->glDeleteFramebuffers(1, &m_resolveFbo);
    if (m_resolveColor) gl->glDeleteTextures(1, &m_resolveColor);
    m_hdrFbo = m_hdrColor = m_hdrDepth = m_resolveFbo = m_resolveColor = 0;
    m_hdrReady = false;
}

bool SceneRenderer::ensureRenderTargets(QOpenGLFunctions_3_3_Core* gl, int width, int height)
{
    if (width <= 0 || height <= 0)
        return false;
    if (m_hdrReady && width == m_targetWidth && height == m_targetHeight)
        return true;

    releaseRenderTargets(gl);
    m_targetWidth = width;
    m_targetHeight = height;

    auto createHdrColor = [&](bool multisample, GLuint* texture) {
        gl->glGenTextures(1, texture);
        gl->glBindTexture(multisample ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D, *texture);
        if (multisample)
            gl->glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, m_msaaSamples, GL_RGBA16F,
                                        width, height, GL_TRUE);
        else
            gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0, GL_RGBA, GL_FLOAT, nullptr);
        gl->glBindTexture(multisample ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D, 0);
    };

    if (m_msaaSamples > 0) {
        gl->glGenFramebuffers(1, &m_hdrFbo);
        createHdrColor(true, &m_hdrColor);
        gl->glGenRenderbuffers(1, &m_hdrDepth);
        gl->glBindRenderbuffer(GL_RENDERBUFFER, m_hdrDepth);
        gl->glRenderbufferStorageMultisample(GL_RENDERBUFFER, m_msaaSamples, GL_DEPTH_COMPONENT24,
                                             width, height);
        gl->glBindRenderbuffer(GL_RENDERBUFFER, 0);
        gl->glBindFramebuffer(GL_FRAMEBUFFER, m_hdrFbo);
        gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE,
                                   m_hdrColor, 0);
        gl->glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, m_hdrDepth);
        if (gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            // 某些驱动不支持 RGBA16F 多重采样，退化为单采样
            gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
            releaseRenderTargets(gl);
            m_msaaSamples = 0;
            return ensureRenderTargets(gl, width, height);
        }
        gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);

        gl->glGenFramebuffers(1, &m_resolveFbo);
        gl->glGenTextures(1, &m_resolveColor);
        gl->glBindTexture(GL_TEXTURE_2D, m_resolveColor);
        gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0, GL_RGBA, GL_FLOAT, nullptr);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl->glBindTexture(GL_TEXTURE_2D, 0);
        gl->glBindFramebuffer(GL_FRAMEBUFFER, m_resolveFbo);
        gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_resolveColor, 0);
        const bool resolveComplete = gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (!resolveComplete) {
            qWarning().noquote() << QStringLiteral("HDR 解析 FBO 创建失败");
            return false;
        }
    } else {
        gl->glGenFramebuffers(1, &m_hdrFbo);
        createHdrColor(false, &m_hdrColor);
        gl->glGenRenderbuffers(1, &m_hdrDepth);
        gl->glBindRenderbuffer(GL_RENDERBUFFER, m_hdrDepth);
        gl->glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, width, height);
        gl->glBindRenderbuffer(GL_RENDERBUFFER, 0);
        gl->glBindFramebuffer(GL_FRAMEBUFFER, m_hdrFbo);
        gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_hdrColor, 0);
        gl->glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, m_hdrDepth);
        const bool complete = gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (!complete) {
            qWarning().noquote() << QStringLiteral("HDR FBO 创建失败");
            return false;
        }
    }

    m_hdrReady = true;
    return true;
}

void SceneRenderer::ensureLineResources(QOpenGLFunctions_3_3_Core* gl)
{
    if (!m_skyVao) {
        gl->glGenVertexArrays(1, &m_skyVao);
        gl->glGenBuffers(1, &m_skyVbo);
        gl->glBindVertexArray(m_skyVao);
        gl->glBindBuffer(GL_ARRAY_BUFFER, m_skyVbo);
        gl->glBufferData(GL_ARRAY_BUFFER, sizeof(kSkyCube), kSkyCube, GL_STATIC_DRAW);
        gl->glEnableVertexAttribArray(0);
        gl->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
        gl->glBindVertexArray(0);
    }
    if (!m_gridVao) {
        std::vector<float> grid;
        grid.reserve(80 * 2 * 3);
        for (int i = -20; i <= 20; ++i) {
            if (i == 0)
                continue;
            grid.push_back(static_cast<float>(i)); grid.push_back(kGridY); grid.push_back(-kGridHalfSize);
            grid.push_back(static_cast<float>(i)); grid.push_back(kGridY); grid.push_back(kGridHalfSize);
            grid.push_back(-kGridHalfSize); grid.push_back(kGridY); grid.push_back(static_cast<float>(i));
            grid.push_back(kGridHalfSize); grid.push_back(kGridY); grid.push_back(static_cast<float>(i));
        }
        gl->glGenVertexArrays(1, &m_gridVao);
        gl->glGenBuffers(1, &m_gridVbo);
        gl->glBindVertexArray(m_gridVao);
        gl->glBindBuffer(GL_ARRAY_BUFFER, m_gridVbo);
        gl->glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(grid.size() * sizeof(float)),
                         grid.data(), GL_STATIC_DRAW);
        gl->glEnableVertexAttribArray(0);
        gl->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
        gl->glBindVertexArray(0);
    }
    if (!m_axisVao) {
        const float axis[] = {
            -kGridHalfSize, kGridY, 0.0f,  kGridHalfSize, kGridY, 0.0f, // X 红
            0.0f, kGridY, -kGridHalfSize,  0.0f, kGridY, kGridHalfSize,  // Z 蓝
            0.0f, kGridY, 0.0f,            0.0f, 4.0f, 0.0f,            // Y 绿
        };
        gl->glGenVertexArrays(1, &m_axisVao);
        gl->glGenBuffers(1, &m_axisVbo);
        gl->glBindVertexArray(m_axisVao);
        gl->glBindBuffer(GL_ARRAY_BUFFER, m_axisVbo);
        gl->glBufferData(GL_ARRAY_BUFFER, sizeof(axis), axis, GL_STATIC_DRAW);
        gl->glEnableVertexAttribArray(0);
        gl->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
        gl->glBindVertexArray(0);
    }
    if (!m_lineVao) {
        gl->glGenVertexArrays(1, &m_lineVao);
        gl->glGenBuffers(1, &m_lineVbo);
        gl->glBindVertexArray(m_lineVao);
        gl->glBindBuffer(GL_ARRAY_BUFFER, m_lineVbo);
        gl->glBufferData(GL_ARRAY_BUFFER, 24 * 3 * sizeof(float), nullptr, GL_DYNAMIC_DRAW);
        gl->glEnableVertexAttribArray(0);
        gl->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
        gl->glBindVertexArray(0);
    }
}

void SceneRenderer::ensureTimerQueries(QOpenGLFunctions_3_3_Core* gl)
{
    if (m_timerQueries[0][0])
        return;
    for (int slot = 0; slot < 2; ++slot) {
        gl->glGenQueries(2, m_timerQueries[slot]);
        m_timerPending[slot][0] = false;
        m_timerPending[slot][1] = false;
    }
}

void SceneRenderer::drawShadowPass(QOpenGLFunctions_3_3_Core* gl)
{
    gl->glBindFramebuffer(GL_FRAMEBUFFER, m_shadowFbo);
    gl->glViewport(0, 0, kShadowSize, kShadowSize);
    gl->glClear(GL_DEPTH_BUFFER_BIT);
    gl->glEnable(GL_DEPTH_TEST);
    gl->glDisable(GL_CULL_FACE);
    gl->glEnable(GL_POLYGON_OFFSET_FILL);
    gl->glPolygonOffset(2.0f, 4.0f);

    m_shadowProgram->bind();
    m_shadowProgram->setUniformValue("uLightSpace", m_lightSpaceMatrix);
    for (size_t nodeIndex = 0; nodeIndex < m_scene->nodes.size(); ++nodeIndex) {
        const SceneNode& node = m_scene->nodes[nodeIndex];
        if (!m_scene->nodeActive(static_cast<int>(nodeIndex))
            || !m_scene->nodeVisibleInHierarchy(static_cast<int>(nodeIndex)))
            continue;
        for (int meshIndex : node.meshes) {
            if (meshIndex < 0 || meshIndex >= static_cast<int>(m_scene->meshes.size()))
                continue;
            const SceneMesh& mesh = m_scene->meshes[static_cast<size_t>(meshIndex)];
            const SceneMaterial& material = m_scene->materials[static_cast<size_t>(
                std::clamp(mesh.material, 0, static_cast<int>(m_scene->materials.size()) - 1))];
            if (material.alphaBlend)
                continue; // 半透明物体不投影，避免深度写入错误
            const MeshGpu& gpu = m_meshGpu[static_cast<size_t>(meshIndex)];
            if (!gpu.indexCount)
                continue;
            m_shadowProgram->setUniformValue("uModel", node.world);
            gl->glBindVertexArray(gpu.vao);
            gl->glDrawElements(GL_TRIANGLES, gpu.indexCount, GL_UNSIGNED_INT, nullptr);
            ++m_stats.shadowDrawCalls;
        }
    }
    gl->glBindVertexArray(0);
    m_shadowProgram->release();
    gl->glDisable(GL_POLYGON_OFFSET_FILL);
    gl->glEnable(GL_CULL_FACE);
}

void SceneRenderer::drawSkybox(QOpenGLFunctions_3_3_Core* gl, const QMatrix4x4& viewRot, const QMatrix4x4& proj)
{
    gl->glDisable(GL_DEPTH_TEST);
    gl->glDisable(GL_CULL_FACE);
    m_skyProgram->bind();
    m_skyProgram->setUniformValue("uProj", proj);
    m_skyProgram->setUniformValue("uViewRot", viewRot);
    m_skyProgram->setUniformValue("uEnv", 6);
    m_skyProgram->setUniformValue("uEnvIntensity", m_settings.envIntensity);
    gl->glActiveTexture(GL_TEXTURE6);
    gl->glBindTexture(GL_TEXTURE_CUBE_MAP, m_envTexture);
    gl->glBindVertexArray(m_skyVao);
    gl->glDrawArrays(GL_TRIANGLES, 0, 36);
    gl->glBindVertexArray(0);
    gl->glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    gl->glActiveTexture(GL_TEXTURE0);
    m_skyProgram->release();
    gl->glEnable(GL_DEPTH_TEST);
}

void SceneRenderer::drawGrid(QOpenGLFunctions_3_3_Core* gl, const QMatrix4x4& viewProj)
{
    gl->glEnable(GL_BLEND);
    gl->glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    gl->glDepthMask(GL_FALSE);
    gl->glEnable(GL_LINE_SMOOTH);

    m_lineProgram->bind();
    m_lineProgram->setUniformValue("uViewProj", viewProj);

    m_lineProgram->setUniformValue("uColor", QVector4D(0.62f, 0.64f, 0.68f, 0.22f));
    gl->glBindVertexArray(m_gridVao);
    gl->glDrawArrays(GL_LINES, 0, 160);
    gl->glBindVertexArray(0);

    gl->glLineWidth(1.5f);
    QVector4D axisColors[3] = {
        QVector4D(0.86f, 0.28f, 0.24f, 0.7f),
        QVector4D(0.28f, 0.48f, 0.92f, 0.7f),
        QVector4D(0.32f, 0.82f, 0.36f, 0.7f),
    };
    gl->glBindVertexArray(m_axisVao);
    for (int axisIndex = 0; axisIndex < 3; ++axisIndex) {
        m_lineProgram->setUniformValue("uColor", axisColors[axisIndex]);
        gl->glDrawArrays(GL_LINES, axisIndex * 2, 2);
    }
    gl->glBindVertexArray(0);
    gl->glLineWidth(1.0f);

    m_lineProgram->release();
    gl->glDisable(GL_LINE_SMOOTH);
    gl->glDepthMask(GL_TRUE);
    gl->glDisable(GL_BLEND);
}

void SceneRenderer::drawSelection(QOpenGLFunctions_3_3_Core* gl, const QMatrix4x4& viewProj, int selectedNode)
{
    if (selectedNode < 0 || selectedNode >= static_cast<int>(m_scene->nodes.size()))
        return;
    const SceneNode& node = m_scene->nodes[static_cast<size_t>(selectedNode)];
    QVector3D minP(std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
    QVector3D maxP(-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max());
    bool any = false;
    for (int meshIndex : node.meshes) {
        if (meshIndex < 0 || meshIndex >= static_cast<int>(m_scene->meshes.size()))
            continue;
        const SceneMesh& mesh = m_scene->meshes[static_cast<size_t>(meshIndex)];
        for (int corner = 0; corner < 8; ++corner) {
            const QVector3D p((corner & 1) ? mesh.aabbMax.x() : mesh.aabbMin.x(),
                              (corner & 2) ? mesh.aabbMax.y() : mesh.aabbMin.y(),
                              (corner & 4) ? mesh.aabbMax.z() : mesh.aabbMin.z());
            const QVector3D world = node.world.map(p);
            minP.setX(std::min(minP.x(), world.x()));
            minP.setY(std::min(minP.y(), world.y()));
            minP.setZ(std::min(minP.z(), world.z()));
            maxP.setX(std::max(maxP.x(), world.x()));
            maxP.setY(std::max(maxP.y(), world.y()));
            maxP.setZ(std::max(maxP.z(), world.z()));
            any = true;
        }
    }
    if (!any)
        return;

    const QVector3D corners[8] = {
        QVector3D(minP.x(), minP.y(), minP.z()), QVector3D(maxP.x(), minP.y(), minP.z()),
        QVector3D(maxP.x(), maxP.y(), minP.z()), QVector3D(minP.x(), maxP.y(), minP.z()),
        QVector3D(minP.x(), minP.y(), maxP.z()), QVector3D(maxP.x(), minP.y(), maxP.z()),
        QVector3D(maxP.x(), maxP.y(), maxP.z()), QVector3D(minP.x(), maxP.y(), maxP.z()),
    };
    const int edges[24] = {0, 1, 1, 2, 2, 3, 3, 0, 4, 5, 5, 6, 6, 7, 7, 4, 0, 4, 1, 5, 2, 6, 3, 7};
    float vertices[24 * 3];
    for (int i = 0; i < 24; ++i) {
        vertices[i * 3] = corners[edges[i]].x();
        vertices[i * 3 + 1] = corners[edges[i]].y();
        vertices[i * 3 + 2] = corners[edges[i]].z();
    }

    gl->glBindBuffer(GL_ARRAY_BUFFER, m_lineVbo);
    gl->glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(vertices), vertices);
    gl->glBindBuffer(GL_ARRAY_BUFFER, 0);

    gl->glDisable(GL_DEPTH_TEST);
    gl->glEnable(GL_BLEND);
    gl->glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    gl->glLineWidth(2.0f);
    m_lineProgram->bind();
    m_lineProgram->setUniformValue("uViewProj", viewProj);
    m_lineProgram->setUniformValue("uColor", QVector4D(1.0f, 0.82f, 0.25f, 0.95f));
    gl->glBindVertexArray(m_lineVao);
    gl->glDrawArrays(GL_LINES, 0, 24);
    gl->glBindVertexArray(0);
    m_lineProgram->release();
    gl->glLineWidth(1.0f);
    gl->glDisable(GL_BLEND);
    gl->glEnable(GL_DEPTH_TEST);
}

void SceneRenderer::drawTonemap(QOpenGLFunctions_3_3_Core* gl, unsigned int hdrTexture)
{
    m_tonemapProgram->bind();
    m_tonemapProgram->setUniformValue("uHdr", 0);
    m_tonemapProgram->setUniformValue("uExposure", m_settings.exposure);
    m_tonemapProgram->setUniformValue("uBypassTonemap", m_settings.debugView != RenderSettings::Shaded);
    gl->glActiveTexture(GL_TEXTURE0);
    gl->glBindTexture(GL_TEXTURE_2D, hdrTexture);
    gl->glBindVertexArray(m_emptyVao);
    gl->glDrawArrays(GL_TRIANGLES, 0, 3);
    gl->glBindVertexArray(0);
    gl->glBindTexture(GL_TEXTURE_2D, 0);
    m_tonemapProgram->release();
}

void SceneRenderer::render(QOpenGLFunctions_3_3_Core* gl, int defaultFbo, int fbWidth, int fbHeight,
                           const QMatrix4x4& view, const QMatrix4x4& proj, const QVector3D& eye,
                           int selectedNode, bool wireframeMode)
{
    m_stats.drawCalls = 0;
    m_stats.shadowDrawCalls = 0;
    m_stats.triangles = 0;
    m_stats.framebufferWidth = fbWidth;
    m_stats.framebufferHeight = fbHeight;

    if (!ensurePrograms(gl) || !m_scene)
        return;
    if (!ensureRenderTargets(gl, fbWidth, fbHeight))
        return;
    ensureWhiteTexture(gl);
    ensureShadowMap(gl);
    ensureLineResources(gl);
    ensureTimerQueries(gl);
    if (m_envDirty)
        rebuildEnvironment(gl);
    if (m_sceneResourcesDirty)
        rebuildSceneResources(gl);

    const QMatrix4x4 viewProj = proj * view;
    const bool useEnv = m_envTexture != 0;

    // 光照矩阵：正交光源相机自动包住整个场景
    const QVector3D sunDir = sunDirection();
    const float sceneRadius = std::max(m_scene->radius(), 0.5f);
    const QVector3D sceneCenter = m_scene->center();
    {
        QMatrix4x4 lightView;
        const QVector3D up = std::abs(sunDir.y()) > 0.99f ? QVector3D(0, 0, 1) : QVector3D(0, 1, 0);
        lightView.lookAt(sceneCenter + sunDir * sceneRadius * 2.5f, sceneCenter, up);
        QMatrix4x4 lightProj;
        const float extent = sceneRadius * 1.15f;
        lightProj.ortho(-extent, extent, -extent, extent, 0.05f, sceneRadius * 6.0f);
        m_lightSpaceMatrix = lightProj * lightView;
    }

    const int slot = m_timerSlot;
    if (m_settings.shadows && m_shadowFbo) {
        gl->glBeginQuery(GL_TIME_ELAPSED, m_timerQueries[slot][0]);
        m_timerPending[slot][0] = true;
        drawShadowPass(gl);
        gl->glEndQuery(GL_TIME_ELAPSED);
    }

    gl->glBindFramebuffer(GL_FRAMEBUFFER, m_hdrFbo);
    gl->glViewport(0, 0, fbWidth, fbHeight);
    gl->glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    gl->glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    gl->glBeginQuery(GL_TIME_ELAPSED, m_timerQueries[slot][1]);
    m_timerPending[slot][1] = true;

    QMatrix4x4 viewRot = view;
    viewRot.setColumn(3, QVector4D(0, 0, 0, 1));
    if (useEnv && m_settings.skybox)
        drawSkybox(gl, viewRot, proj);
    if (m_settings.grid)
        drawGrid(gl, viewProj);

    // ---- 主体绘制 ----
    m_pbrProgram->bind();
    m_pbrProgram->setUniformValue("uViewProj", viewProj);
    m_pbrProgram->setUniformValue("uEyePos", eye);
    m_pbrProgram->setUniformValue("uSunDir", sunDir);
    m_pbrProgram->setUniformValue("uSunColor", m_settings.sunColor);
    m_pbrProgram->setUniformValue("uSunIntensity", m_settings.sunIntensity);
    m_pbrProgram->setUniformValue("uSunStrength", m_settings.directLighting ? 1.0f : 0.0f);
    m_pbrProgram->setUniformValue("uShadowsEnabled", m_settings.shadows && m_settings.directLighting);
    m_pbrProgram->setUniformValue("uShadowSoftness", m_settings.shadowSoftness);
    m_pbrProgram->setUniformValue("uShadowBias", m_settings.shadowBias);
    m_pbrProgram->setUniformValue("uLightSpaceMatrix", m_lightSpaceMatrix);
    m_pbrProgram->setUniformValue("uUseEnv", useEnv);
    m_pbrProgram->setUniformValue("uEnvIntensity", m_settings.envIntensity);
    m_pbrProgram->setUniformValue("uEnvMaxLod", static_cast<float>(m_envMaxLod));
    m_pbrProgram->setUniformValue("uDebugView", m_settings.debugView);
    m_pbrProgram->setUniformValue("uAlphaMask", false);
    m_pbrProgram->setUniformValue("uAlphaCutoff", 0.5f);

    // 灯光数组
    float lightPos[kMaxLights * 3] = {};
    float lightColor[kMaxLights * 3] = {};
    float lightIntensity[kMaxLights] = {};
    float lightRange[kMaxLights] = {};
    int lightCount = 0;
    for (const SceneLight& light : m_scene->lights) {
        if (lightCount >= kMaxLights)
            break;
        if (light.type == SceneLight::Directional)
            continue; // 主方向光由太阳控制，场景方向光暂不叠加
        const int base = lightCount * 3;
        lightPos[base] = light.position.x();
        lightPos[base + 1] = light.position.y();
        lightPos[base + 2] = light.position.z();
        lightColor[base] = light.color.x();
        lightColor[base + 1] = light.color.y();
        lightColor[base + 2] = light.color.z();
        lightIntensity[lightCount] = light.intensity;
        lightRange[lightCount] = light.range;
        ++lightCount;
    }
    m_pbrProgram->setUniformValue("uLightCount", lightCount);
    if (lightCount > 0) {
        m_pbrProgram->setUniformValueArray("uLightPos[0]", lightPos, lightCount, 3);
        m_pbrProgram->setUniformValueArray("uLightColor[0]", lightColor, lightCount, 3);
        m_pbrProgram->setUniformValueArray("uLightIntensity[0]", lightIntensity, lightCount, 1);
        m_pbrProgram->setUniformValueArray("uLightRange[0]", lightRange, lightCount, 1);
    }

    // 纹理单元约定
    m_pbrProgram->setUniformValue("uBaseColorTex", 0);
    m_pbrProgram->setUniformValue("uMRTex", 1);
    m_pbrProgram->setUniformValue("uNormalTex", 2);
    m_pbrProgram->setUniformValue("uAOTex", 3);
    m_pbrProgram->setUniformValue("uEmissiveTex", 4);
    m_pbrProgram->setUniformValue("uShadowMap", 5);
    m_pbrProgram->setUniformValue("uEnv", 6);
    gl->glActiveTexture(GL_TEXTURE5);
    gl->glBindTexture(GL_TEXTURE_2D, m_shadowTexture);
    gl->glActiveTexture(GL_TEXTURE6);
    gl->glBindTexture(GL_TEXTURE_CUBE_MAP, m_envTexture);
    gl->glActiveTexture(GL_TEXTURE0);

    const bool wireframe = wireframeMode;
    if (wireframe)
        gl->glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);

    gl->glEnable(GL_CULL_FACE);
    gl->glCullFace(GL_BACK);
    gl->glEnable(GL_DEPTH_TEST);

    auto textureFor = [&](int index) -> unsigned int {
        if (index >= 0 && index < static_cast<int>(m_textureGpu.size()))
            if (unsigned int id = m_textureGpu[static_cast<size_t>(index)])
                return id;
        return m_whiteTexture;
    };
    auto hasTexture = [&](int index) {
        return index >= 0 && index < static_cast<int>(m_textureGpu.size())
               && m_textureGpu[static_cast<size_t>(index)] != 0;
    };

    auto drawObjects = [&](bool transparentPass) {
        for (size_t nodeIndex = 0; nodeIndex < m_scene->nodes.size(); ++nodeIndex) {
            const SceneNode& node = m_scene->nodes[nodeIndex];
            if (!m_scene->nodeActive(static_cast<int>(nodeIndex))
                || !m_scene->nodeVisibleInHierarchy(static_cast<int>(nodeIndex)))
                continue;
            for (int meshIndex : node.meshes) {
                if (meshIndex < 0 || meshIndex >= static_cast<int>(m_scene->meshes.size()))
                    continue;
                const SceneMesh& mesh = m_scene->meshes[static_cast<size_t>(meshIndex)];
                const MeshGpu& gpu = m_meshGpu[static_cast<size_t>(meshIndex)];
                if (!gpu.indexCount)
                    continue;
                const SceneMaterial& material = m_scene->materials[static_cast<size_t>(
                    std::clamp(mesh.material, 0, static_cast<int>(m_scene->materials.size()) - 1))];
                if (material.alphaBlend != transparentPass)
                    continue;

                if (material.doubleSided || wireframe)
                    gl->glDisable(GL_CULL_FACE);
                else
                    gl->glEnable(GL_CULL_FACE);

                m_pbrProgram->setUniformValue("uModel", node.world);
                m_pbrProgram->setUniformValue("uNormalMatrix", node.world.normalMatrix());
                m_pbrProgram->setUniformValue("uBaseColorFactor", material.baseColorFactor);
                m_pbrProgram->setUniformValue("uMetallic", material.metallicFactor);
                m_pbrProgram->setUniformValue("uRoughness", material.roughnessFactor);
                m_pbrProgram->setUniformValue("uEmissive", material.emissiveFactor);
                m_pbrProgram->setUniformValue("uEmissiveStrength", material.emissiveStrength);
                m_pbrProgram->setUniformValue("uNormalScale", material.normalScale);
                m_pbrProgram->setUniformValue("uOcclusionStrength", material.occlusionStrength);
                m_pbrProgram->setUniformValue("uAlphaMask", material.alphaMask);
                m_pbrProgram->setUniformValue("uAlphaCutoff", material.alphaCutoff);

                const bool hasBase = hasTexture(material.baseColorTex);
                const bool hasMr = hasTexture(material.metallicRoughnessTex);
                const bool hasNormal = hasTexture(material.normalTex);
                const bool hasAo = hasTexture(material.occlusionTex);
                const bool hasEmissive = hasTexture(material.emissiveTex);
                m_pbrProgram->setUniformValue("uHasBaseColorTex", hasBase);
                m_pbrProgram->setUniformValue("uHasMRTex", hasMr);
                m_pbrProgram->setUniformValue("uHasNormalTex", hasNormal);
                m_pbrProgram->setUniformValue("uHasAOTex", hasAo);
                m_pbrProgram->setUniformValue("uHasEmissiveTex", hasEmissive);

                gl->glActiveTexture(GL_TEXTURE0);
                gl->glBindTexture(GL_TEXTURE_2D, textureFor(material.baseColorTex));
                gl->glActiveTexture(GL_TEXTURE1);
                gl->glBindTexture(GL_TEXTURE_2D, textureFor(material.metallicRoughnessTex));
                gl->glActiveTexture(GL_TEXTURE2);
                gl->glBindTexture(GL_TEXTURE_2D, textureFor(material.normalTex));
                gl->glActiveTexture(GL_TEXTURE3);
                gl->glBindTexture(GL_TEXTURE_2D, textureFor(material.occlusionTex));
                gl->glActiveTexture(GL_TEXTURE4);
                gl->glBindTexture(GL_TEXTURE_2D, textureFor(material.emissiveTex));
                gl->glActiveTexture(GL_TEXTURE0);

                gl->glBindVertexArray(gpu.vao);
                gl->glDrawElements(GL_TRIANGLES, gpu.indexCount, GL_UNSIGNED_INT, nullptr);
                ++m_stats.drawCalls;
                m_stats.triangles += mesh.triangleCount();
            }
        }
    };

    drawObjects(false);

    if (wireframe)
        gl->glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

    // 半透明物体：关闭深度写入并混合
    bool hasTransparent = false;
    for (const SceneMaterial& material : m_scene->materials)
        hasTransparent = hasTransparent || material.alphaBlend;
    if (hasTransparent) {
        gl->glEnable(GL_BLEND);
        gl->glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        gl->glDepthMask(GL_FALSE);
        drawObjects(true);
        gl->glDepthMask(GL_TRUE);
        gl->glDisable(GL_BLEND);
    }

    if (m_settings.showSelection)
        drawSelection(gl, viewProj, selectedNode);

    gl->glBindVertexArray(0);
    m_pbrProgram->release();
    gl->glActiveTexture(GL_TEXTURE6);
    gl->glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    gl->glActiveTexture(GL_TEXTURE5);
    gl->glBindTexture(GL_TEXTURE_2D, 0);
    gl->glActiveTexture(GL_TEXTURE0);

    gl->glEndQuery(GL_TIME_ELAPSED);

    // MSAA 解析 + 色调映射
    unsigned int finalTexture = m_hdrColor;
    if (m_msaaSamples > 0 && m_resolveFbo) {
        gl->glBindFramebuffer(GL_READ_FRAMEBUFFER, m_hdrFbo);
        gl->glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_resolveFbo);
        gl->glBlitFramebuffer(0, 0, fbWidth, fbHeight, 0, 0, fbWidth, fbHeight,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
        gl->glBindFramebuffer(GL_FRAMEBUFFER, 0);
        finalTexture = m_resolveColor;
    }

    gl->glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(defaultFbo));
    gl->glViewport(0, 0, fbWidth, fbHeight);
    gl->glDisable(GL_DEPTH_TEST);
    drawTonemap(gl, finalTexture);
    gl->glEnable(GL_DEPTH_TEST);

    // 读取上一帧的 GPU 计时结果（避免阻塞等待）
    const int readSlot = m_timerSlot ^ 1;
    if (m_timerPending[readSlot][0]) {
        GLuint available = 0;
        gl->glGetQueryObjectuiv(m_timerQueries[readSlot][0], GL_QUERY_RESULT_AVAILABLE, &available);
        if (available) {
            GLuint nanoseconds = 0;
            gl->glGetQueryObjectuiv(m_timerQueries[readSlot][0], GL_QUERY_RESULT, &nanoseconds);
            m_stats.gpuShadowMs = nanoseconds / 1.0e6;
            m_timerPending[readSlot][0] = false;
        }
    } else {
        m_stats.gpuShadowMs = 0.0;
    }
    if (!m_settings.shadows)
        m_stats.gpuShadowMs = 0.0;
    if (m_timerPending[readSlot][1]) {
        GLuint available = 0;
        gl->glGetQueryObjectuiv(m_timerQueries[readSlot][1], GL_QUERY_RESULT_AVAILABLE, &available);
        if (available) {
            GLuint nanoseconds = 0;
            gl->glGetQueryObjectuiv(m_timerQueries[readSlot][1], GL_QUERY_RESULT, &nanoseconds);
            m_stats.gpuMainMs = nanoseconds / 1.0e6;
            m_timerPending[readSlot][1] = false;
        }
    } else {
        m_stats.gpuMainMs = 0.0;
    }
    m_timerSlot ^= 1;
}

void SceneRenderer::destroyPrograms()
{
    delete m_pbrProgram; m_pbrProgram = nullptr;
    delete m_shadowProgram; m_shadowProgram = nullptr;
    delete m_skyProgram; m_skyProgram = nullptr;
    delete m_lineProgram; m_lineProgram = nullptr;
    delete m_tonemapProgram; m_tonemapProgram = nullptr;
}

void SceneRenderer::destroy(QOpenGLFunctions_3_3_Core* gl)
{
    if (!gl) {
        destroyPrograms();
        return;
    }
    releaseSceneResources(gl);
    releaseRenderTargets(gl);
    if (m_envTexture) gl->glDeleteTextures(1, &m_envTexture);
    if (m_whiteTexture) gl->glDeleteTextures(1, &m_whiteTexture);
    if (m_shadowTexture) gl->glDeleteTextures(1, &m_shadowTexture);
    if (m_shadowFbo) gl->glDeleteFramebuffers(1, &m_shadowFbo);
    if (m_skyVao) gl->glDeleteVertexArrays(1, &m_skyVao);
    if (m_gridVao) gl->glDeleteVertexArrays(1, &m_gridVao);
    if (m_axisVao) gl->glDeleteVertexArrays(1, &m_axisVao);
    if (m_lineVao) gl->glDeleteVertexArrays(1, &m_lineVao);
    if (m_emptyVao) gl->glDeleteVertexArrays(1, &m_emptyVao);
    if (m_skyVbo) gl->glDeleteBuffers(1, &m_skyVbo);
    if (m_gridVbo) gl->glDeleteBuffers(1, &m_gridVbo);
    if (m_axisVbo) gl->glDeleteBuffers(1, &m_axisVbo);
    if (m_lineVbo) gl->glDeleteBuffers(1, &m_lineVbo);
    if (m_timerQueries[0][0]) gl->glDeleteQueries(4, &m_timerQueries[0][0]);

    m_envTexture = m_whiteTexture = m_shadowTexture = m_shadowFbo = 0;
    m_skyVao = m_gridVao = m_axisVao = m_lineVao = m_emptyVao = 0;
    m_skyVbo = m_gridVbo = m_axisVbo = m_lineVbo = 0;
    m_timerQueries[0][0] = m_timerQueries[0][1] = m_timerQueries[1][0] = m_timerQueries[1][1] = 0;
    m_hdrFbo = m_hdrColor = m_hdrDepth = m_resolveFbo = m_resolveColor = 0;
    m_hdrReady = false;
    m_scene = nullptr;
    destroyPrograms();
}
