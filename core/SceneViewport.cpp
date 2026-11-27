#include "SceneViewport.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QOpenGLShaderProgram>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

#include "GltfLoader.h"
#include "TextureUtils.h"
#include "ViewerContext.h"

#include "imgui.h"
#include "imgui_impl_opengl3.h"

namespace {

// ---------------- PBR 着色器（金属度/粗糙度工作流，Cook-Torrance GGX） ----------------
const char* kPbrVert = R"GLSL(#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
layout(location = 3) in vec4 aTangent;
uniform mat4 uModel;
uniform mat4 uNormalMat;
uniform mat4 uView;
uniform mat4 uProj;
uniform mat4 uLightVP;
out vec3 vWorldPos;
out vec3 vNormal;
out vec2 vUV;
out vec4 vTangent;
void main() {
    vec4 wp = uModel * vec4(aPos, 1.0);
    vWorldPos = wp.xyz;
    vNormal = normalize(mat3(uNormalMat) * aNormal);
    vTangent = vec4(normalize(mat3(uNormalMat) * aTangent.xyz), aTangent.w);
    vUV = aUV;
    gl_Position = uProj * uView * wp;
}
)GLSL";

const char* kPbrFrag = R"GLSL(#version 330 core
in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUV;
in vec4 vTangent;
out vec4 fragColor;

uniform vec3 uCamPos;
uniform vec3 uBaseColor;
uniform float uMetallic;
uniform float uRoughness;
uniform vec3 uEmissive;
uniform float uNormalScale;
uniform float uOcclusionStrength;
uniform float uAlphaCutoff;
uniform int uAlphaMode;
uniform int uHasBaseTex;
uniform int uHasMRTex;
uniform int uHasNormalTex;
uniform int uHasOcclusionTex;
uniform int uHasEmissiveTex;
uniform sampler2D uBaseTex;
uniform sampler2D uMRTex;
uniform sampler2D uNormalTex;
uniform sampler2D uOcclusionTex;
uniform sampler2D uEmissiveTex;

uniform vec3 uLightDir;      // 指向光源的单位向量
uniform vec3 uLightColor;    // 颜色 × 强度
uniform vec3 uAmbient;
uniform int uShadowOn;
uniform float uShadowBias;
uniform float uShadowNormalBias;
uniform float uShadowTexel;
uniform mat4 uLightVP;
uniform sampler2D uShadowMap;

uniform samplerCube uEnv;
uniform float uEnvMaxLod;
uniform float uIBL;
uniform int uPBR;
uniform int uTonemap;
uniform int uGamma;
uniform float uExposure;

const float PI = 3.14159265359;

float distributionGGX(float NdotH, float a) {
    float a2 = a * a;
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1e-6);
}
float geometrySchlick(float NdotX, float k) {
    return NdotX / max(NdotX * (1.0 - k) + k, 1e-6);
}
float geometrySmith(float NdotV, float NdotL, float rough) {
    float r = rough + 1.0;
    float k = r * r / 8.0;
    return geometrySchlick(NdotV, k) * geometrySchlick(NdotL, k);
}
vec3 fresnelSchlick(float cosTheta, vec3 F0) {
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}
vec3 fresnelRoughness(float cosTheta, vec3 F0, float rough) {
    return F0 + (max(vec3(1.0 - rough), F0) - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

// 3x3 PCF 阴影采样：世界空间法线偏移 + 深度偏移
float shadowFactor(vec3 N) {
    if (uShadowOn == 0) return 1.0;
    vec4 lp = uLightVP * vec4(vWorldPos + N * uShadowNormalBias, 1.0);
    vec3 proj = lp.xyz / lp.w * 0.5 + 0.5;
    if (proj.z >= 1.0) return 1.0;
    if (proj.x < 0.0 || proj.x > 1.0 || proj.y < 0.0 || proj.y > 1.0) return 1.0;
    float current = proj.z - uShadowBias;
    float sum = 0.0;
    for (int x = -1; x <= 1; ++x) {
        for (int y = -1; y <= 1; ++y) {
            float d = texture(uShadowMap, proj.xy + vec2(float(x), float(y)) * uShadowTexel).r;
            sum += (current <= d) ? 1.0 : 0.0;
        }
    }
    return sum / 9.0;
}

// 法线：优先顶点切线 TBN；无切线时用屏幕空间导数重建（兼容 OBJ）
vec3 getNormal() {
    vec3 N = normalize(vNormal);
    if (uHasNormalTex == 0) return N;
    vec3 tn = texture(uNormalTex, vUV).xyz * 2.0 - 1.0;
    tn.xy *= uNormalScale;
    bool hasT = length(vTangent.xyz) > 0.5;
    vec3 T;
    if (hasT) {
        T = normalize(vTangent.xyz - N * dot(N, vTangent.xyz));
    } else {
        vec3 dp1 = dFdx(vWorldPos);
        vec3 dp2 = dFdy(vWorldPos);
        vec2 duv1 = dFdx(vUV);
        vec2 duv2 = dFdy(vUV);
        float det = duv1.x * duv2.y - duv2.x * duv1.y;
        if (abs(det) < 1e-8) return N;
        T = normalize((dp1 * duv2.y - dp2 * duv1.y) / det);
        T = normalize(T - N * dot(N, T));
    }
    vec3 B = cross(N, T) * (hasT ? vTangent.w : 1.0);
    return normalize(T * tn.x + B * tn.y + N * tn.z);
}

void main() {
    vec4 base = vec4(uBaseColor, 1.0);
    if (uHasBaseTex == 1) base *= texture(uBaseTex, vUV);
    if (uAlphaMode == 1 && base.a < uAlphaCutoff) discard;
    float alpha = (uAlphaMode == 2) ? base.a : 1.0;
    vec3 albedo = base.rgb;

    float metallic = uMetallic;
    float roughness = clamp(uRoughness, 0.045, 1.0);
    if (uHasMRTex == 1) {
        vec2 mr = texture(uMRTex, vUV).bg;  // glTF: G=roughness B=metallic
        roughness = clamp(roughness * mr.x, 0.045, 1.0);
        metallic *= mr.y;
    }

    vec3 N = getNormal();
    vec3 V = normalize(uCamPos - vWorldPos);
    float NdotV = max(dot(N, V), 1e-4);
    vec3 F0 = mix(vec3(0.04), albedo, metallic);
    vec3 color = vec3(0.0);
    float shadow = shadowFactor(N);

    if (uPBR == 1) {
        // 直接光：Cook-Torrance 镜面 + Lambert 漫反射
        vec3 L = normalize(uLightDir);
        vec3 H = normalize(V + L);
        float NdotL = max(dot(N, L), 0.0);
        float NdotH = max(dot(N, H), 0.0);
        float HdotV = max(dot(H, V), 0.0);
        float a = roughness * roughness;
        float D = distributionGGX(NdotH, a);
        float G = geometrySmith(NdotV, NdotL, roughness);
        vec3 F = fresnelSchlick(HdotV, F0);
        vec3 spec = D * G * F / max(4.0 * NdotV * NdotL, 1e-4);
        vec3 kd = (1.0 - F) * (1.0 - metallic);
        color += (kd * albedo / PI + spec) * uLightColor * NdotL * shadow;

        // 环境光近似 IBL：高 LOD 采样作辐照度，按粗糙度选反射 LOD（无预滤波卷积）
        vec3 R = reflect(-V, N);
        vec3 irr = textureLod(uEnv, N, uEnvMaxLod).rgb;
        vec3 pref = textureLod(uEnv, R, roughness * uEnvMaxLod).rgb;
        vec3 Famb = fresnelRoughness(NdotV, F0, roughness);
        vec3 kdAmb = (1.0 - Famb) * (1.0 - metallic);
        float ao = 1.0;
        if (uHasOcclusionTex == 1) ao = mix(1.0, texture(uOcclusionTex, vUV).r, uOcclusionStrength);
        color += (kdAmb * irr * albedo + pref * Famb) * uIBL * ao;
        color += uAmbient * albedo * ao;
    } else {
        // Phong 对比模式（同一阴影贴图）
        vec3 L = normalize(uLightDir);
        vec3 R = reflect(-L, N);
        float diff = max(dot(N, L), 0.0);
        float spec = pow(max(dot(R, V), 0.0), 32.0);
        color = albedo * (uAmbient * 3.0 + uLightColor * diff * shadow * 0.35)
              + uLightColor * spec * shadow * 0.25 * (1.0 - roughness);
    }

    vec3 emissive = uEmissive;
    if (uHasEmissiveTex == 1) emissive *= texture(uEmissiveTex, vUV).rgb;
    color += emissive;

    color *= uExposure;
    if (uTonemap == 1) color = color / (color + vec3(1.0));   // Reinhard
    if (uGamma == 1) color = pow(max(color, vec3(0.0)), vec3(1.0 / 2.2));
    fragColor = vec4(color, alpha);
}
)GLSL";

// ---------------- 阴影深度 pass ----------------
const char* kDepthVert = R"GLSL(#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uModel;
uniform mat4 uLightVP;
void main() { gl_Position = uLightVP * uModel * vec4(aPos, 1.0); }
)GLSL";

const char* kDepthFrag = R"GLSL(#version 330 core
void main() {}
)GLSL";

// ---------------- 天空盒 ----------------
const char* kSkyVert = R"GLSL(#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uView;
uniform mat4 uProj;
out vec3 vDir;
void main() {
    vDir = aPos;
    mat4 v = uView;
    v[3] = vec4(0.0, 0.0, 0.0, 1.0);
    vec4 p = uProj * v * vec4(aPos, 1.0);
    gl_Position = p.xyww;   // 深度恒为 1，置于最远处
}
)GLSL";

const char* kSkyFrag = R"GLSL(#version 330 core
in vec3 vDir;
uniform samplerCube uEnv;
uniform float uExposure;
out vec4 fragColor;
void main() {
    vec3 c = texture(uEnv, normalize(vDir)).rgb * uExposure;
    c = c / (c + vec3(1.0));
    c = pow(c, vec3(1.0 / 2.2));
    fragColor = vec4(c, 1.0);
}
)GLSL";

// ---------------- 地面网格（fwidth 抗锯齿，10 单位主线 + 坐标轴着色） ----------------
const char* kGridVert = R"GLSL(#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uVP;
out vec3 vW;
void main() { vW = aPos; gl_Position = uVP * vec4(aPos, 1.0); }
)GLSL";

const char* kGridFrag = R"GLSL(#version 330 core
in vec3 vW;
uniform vec3 uCamPos;
uniform float uFade;
out vec4 fragColor;
void main() {
    vec2 coord = vW.xz;
    vec2 g = abs(fract(coord - 0.5) - 0.5) / fwidth(coord);
    float line = 1.0 - min(min(g.x, g.y), 1.0);
    vec2 c10 = coord / 10.0;
    vec2 g10 = abs(fract(c10 - 0.5) - 0.5) / fwidth(c10);
    float line10 = 1.0 - min(min(g10.x, g10.y), 1.0);
    float fade = clamp(1.0 - length(vW - uCamPos) / uFade, 0.0, 1.0);
    float a = max(line * 0.22, line10 * 0.45) * fade;
    if (a < 0.01) discard;
    vec3 col = vec3(0.55);
    vec2 fw = fwidth(coord);
    if (abs(vW.x) < fw.x * 1.5) col = vec3(0.85, 0.3, 0.3);
    if (abs(vW.z) < fw.y * 1.5) col = vec3(0.3, 0.45, 0.9);
    fragColor = vec4(col, a);
}
)GLSL";

// 天空盒立方体（36 顶点，位置即采样方向）
const float kSkyCube[] = {
    -1, 1, -1, -1, -1, -1, 1, -1, -1, 1, -1, -1, 1, 1, -1, -1, 1, -1,
    -1, -1, 1, -1, -1, -1, -1, 1, -1, -1, 1, -1, -1, 1, 1, -1, -1, 1,
    1, -1, -1, 1, -1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, 1, -1, -1,
    -1, -1, 1, -1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, 1, -1, -1, 1,
    -1, 1, -1, 1, 1, -1, 1, 1, 1, 1, 1, 1, -1, 1, 1, -1, 1, -1,
    -1, -1, -1, -1, -1, 1, 1, -1, -1, 1, -1, -1, -1, -1, 1, 1, -1, 1
};

float cpuMs(const QElapsedTimer& t) { return static_cast<float>(t.nsecsElapsed() / 1e6); }

// ---------------- 内置演示场景：金属度/粗糙度球阵 + 地面 + 自发光立方体 ----------------
void appendSphere(RenderScene& s, const QVector3D& center, float radius, int matIdx, const QString& name)
{
    const int latSteps = 32, lonSteps = 48;
    ScenePrimitive prim;
    prim.hasUV = true;
    prim.hasTangents = true;
    prim.materialIndex = matIdx;
    for (int la = 0; la <= latSteps; ++la) {
        const float lat = -static_cast<float>(M_PI) / 2.0f + static_cast<float>(M_PI) * la / latSteps;
        const float y = std::sin(lat), ring = std::cos(lat);
        for (int lo = 0; lo <= lonSteps; ++lo) {
            const float lon = 2.0f * static_cast<float>(M_PI) * lo / lonSteps;
            const float x = ring * std::sin(lon), z = ring * std::cos(lon);
            const float verts[] = {
                x * radius, y * radius, z * radius,
                x, y, z,
                static_cast<float>(lo) / lonSteps, static_cast<float>(la) / latSteps,
                std::cos(lon), 0.0f, -std::sin(lon), 1.0f
            };
            prim.vertices.insert(prim.vertices.end(), verts, verts + 12);
        }
    }
    for (int la = 0; la < latSteps; ++la) {
        for (int lo = 0; lo < lonSteps; ++lo) {
            const unsigned int i0 = la * (lonSteps + 1) + lo;
            const unsigned int i1 = i0 + 1;
            const unsigned int i2 = i0 + lonSteps + 1;
            const unsigned int i3 = i2 + 1;
            prim.indices.insert(prim.indices.end(), {i0, i2, i1, i1, i2, i3});
        }
    }
    SceneNode node;
    node.name = name;
    node.translation = center;
    node.primitives.push_back(static_cast<int>(s.primitives.size()));
    s.primitives.push_back(std::move(prim));
    s.roots.push_back(static_cast<int>(s.nodes.size()));
    s.nodes.push_back(node);
}

void appendBox(RenderScene& s, const QVector3D& center, const QVector3D& half, int matIdx, const QString& name)
{
    // 6 面 × 4 顶点，法线/UV 逐面给出；切线置零（无切线贴图时着色器自动兜底）
    const QVector3D nrm[6] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
    const QVector3D u[6] = {{0,0,-1},{0,0,1},{1,0,0},{1,0,0},{1,0,0},{-1,0,0}};
    const QVector3D v[6] = {{0,1,0},{0,1,0},{0,0,1},{0,0,-1},{0,1,0},{0,1,0}};
    ScenePrimitive prim;
    prim.hasUV = true;
    prim.materialIndex = matIdx;
    for (int f = 0; f < 6; ++f) {
        const QVector3D c = nrm[f] * half;
        const QVector3D uu = u[f] * half, vv = v[f] * half;
        const QVector3D corners[4] = {c - uu - vv, c + uu - vv, c + uu + vv, c - uu + vv};
        const float uvs[4][2] = {{0,0},{1,0},{1,1},{0,1}};
        const unsigned int base = static_cast<unsigned int>(prim.vertices.size() / 12);
        for (int k = 0; k < 4; ++k) {
            const float verts[] = {corners[k].x(), corners[k].y(), corners[k].z(),
                                   nrm[f].x(), nrm[f].y(), nrm[f].z(),
                                   uvs[k][0], uvs[k][1], 0, 0, 0, 0};
            prim.vertices.insert(prim.vertices.end(), verts, verts + 12);
        }
        prim.indices.insert(prim.indices.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }
    SceneNode node;
    node.name = name;
    node.translation = center;
    node.primitives.push_back(static_cast<int>(s.primitives.size()));
    s.primitives.push_back(std::move(prim));
    s.roots.push_back(static_cast<int>(s.nodes.size()));
    s.nodes.push_back(node);
}

RenderScene buildDemoScene()
{
    RenderScene s;
    s.displayName = QStringLiteral("内置演示：PBR 材质球阵");

    PbrMaterial ground;
    ground.name = QStringLiteral("地面");
    ground.baseColorFactor = QVector3D(0.32f, 0.32f, 0.33f);
    ground.metallicFactor = 0.0f;
    ground.roughnessFactor = 0.9f;
    s.materials.push_back(ground);

    // 4×4 球阵：列 = 金属度 0→1，行 = 粗糙度 0.05→0.95
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            PbrMaterial m;
            m.name = QStringLiteral("金属度 %1 / 粗糙度 %2")
                         .arg(col / 3.0f, 0, 'f', 2).arg(0.05f + row * 0.3f, 0, 'f', 2);
            m.baseColorFactor = QVector3D(1.0f, 0.766f, 0.336f); // 金
            m.metallicFactor = col / 3.0f;
            m.roughnessFactor = 0.05f + row * 0.3f;
            const int mi = static_cast<int>(s.materials.size());
            s.materials.push_back(m);
            appendSphere(s, QVector3D((col - 1.5f) * 2.4f, 0.9f, (row - 1.5f) * 2.4f), 0.85f, mi,
                         QStringLiteral("球体 %1-%2").arg(row + 1).arg(col + 1));
        }
    }

    PbrMaterial emissive;
    emissive.name = QStringLiteral("自发光");
    emissive.baseColorFactor = QVector3D(0.1f, 0.1f, 0.1f);
    emissive.metallicFactor = 0.0f;
    emissive.roughnessFactor = 0.6f;
    emissive.emissiveFactor = QVector3D(2.5f, 0.6f, 0.2f);
    const int emi = static_cast<int>(s.materials.size());
    s.materials.push_back(emissive);
    appendBox(s, QVector3D(5.6f, 0.6f, 0.0f), QVector3D(0.6f, 0.6f, 0.6f), emi, QStringLiteral("自发光立方体"));

    // 地面（24×24，两个三角形）
    ScenePrimitive gp;
    gp.hasUV = true;
    gp.materialIndex = 0;
    const float e = 12.0f;
    const float gv[] = {
        -e, 0, -e,  0, 1, 0,  0, 0,  0, 0, 0, 0,
         e, 0, -e,  0, 1, 0,  8, 0,  0, 0, 0, 0,
         e, 0,  e,  0, 1, 0,  8, 8,  0, 0, 0, 0,
        -e, 0,  e,  0, 1, 0,  0, 8,  0, 0, 0, 0
    };
    gp.vertices.insert(gp.vertices.end(), gv, gv + 48);
    gp.indices = {0, 2, 1, 0, 3, 2};
    SceneNode gn;
    gn.name = QStringLiteral("地面");
    gn.primitives.push_back(static_cast<int>(s.primitives.size()));
    s.primitives.push_back(std::move(gp));
    s.roots.push_back(static_cast<int>(s.nodes.size()));
    s.nodes.push_back(gn);

    s.computeBounds();
    return s;
}

} // namespace

// ================= SceneViewport =================

SceneViewport::SceneViewport(QWidget* parent) : QOpenGLWidget(parent)
{
    m_snapshotPath = qEnvironmentVariable("VIEWER3D_SNAPSHOT");
    // 无界面自检开关：仅显式设为 0 时关闭对应通道/着色模式
    const auto envOff = [](const char* name) {
        return qEnvironmentVariableIsSet(name) && qEnvironmentVariable(name) == QLatin1String("0");
    };
    if (envOff("VIEWER3D_SKYBOX")) m_render.skybox = false;
    if (envOff("VIEWER3D_GRID"))   m_render.grid = false;
    if (envOff("VIEWER3D_PBR"))    m_render.pbr = false;
    if (envOff("VIEWER3D_SHADOW")) m_light.castShadow = false;
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    m_frameTimer = new QTimer(this);
    m_frameTimer->setInterval(16);
    connect(m_frameTimer, &QTimer::timeout, this, [this] { update(); });
}

SceneViewport::~SceneViewport()
{
    if (isValid()) {
        makeCurrent();
        shutdownImGui();
        m_scene.clear(this);
        if (m_shadowFbo) glDeleteFramebuffers(1, &m_shadowFbo);
        if (m_shadowTex) glDeleteTextures(1, &m_shadowTex);
        if (m_envCube) glDeleteTextures(1, &m_envCube);
        if (m_dummyTex) glDeleteTextures(1, &m_dummyTex);
        if (m_skyVao) glDeleteVertexArrays(1, &m_skyVao);
        if (m_skyVbo) glDeleteBuffers(1, &m_skyVbo);
        if (m_gridVao) glDeleteVertexArrays(1, &m_gridVao);
        if (m_gridVbo) glDeleteBuffers(1, &m_gridVbo);
        delete m_pbrProg;   m_pbrProg = nullptr;
        delete m_depthProg; m_depthProg = nullptr;
        delete m_skyProg;   m_skyProg = nullptr;
        delete m_gridProg;  m_gridProg = nullptr;
        for (GpuQuery& gq : m_pendingQueries)
            glDeleteQueries(4, gq.ids);
        m_pendingQueries.clear();
        doneCurrent();
    }
}

void SceneViewport::initializeGL()
{
    initializeOpenGLFunctions();
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);
    glClearColor(0.08f, 0.09f, 0.11f, 1.0f);

    initPrograms();
    if (!m_pbrProg || !m_depthProg || !m_skyProg || !m_gridProg) {
        qWarning("SceneViewport 着色器初始化失败: %s", qUtf8Printable(m_lastError));
        return;
    }
    recreateShadowTarget();
    initEnvironment();
    rebuildGrid();

    // 1×1 白纹理：无贴图槽位的占位（避免采样未绑定纹理）
    glGenTextures(1, &m_dummyTex);
    glBindTexture(GL_TEXTURE_2D, m_dummyTex);
    const unsigned char white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    // 天空盒 VAO
    glGenVertexArrays(1, &m_skyVao);
    glGenBuffers(1, &m_skyVbo);
    glBindVertexArray(m_skyVao);
    glBindBuffer(GL_ARRAY_BUFFER, m_skyVbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kSkyCube), kSkyCube, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
    glBindVertexArray(0);

    initImGui();
    m_gpuTiming = true;   // GL 3.3 核心保证 timestamp query
    m_glReady = true;
    m_frameClock.start();

    // 补执行上下文创建前收到的加载请求（命令行启动场景 / 早期打开演示场景）
    if (!m_pendingScenePath.isEmpty()) {
        const QString path = m_pendingScenePath;
        m_pendingScenePath.clear();
        loadSceneFile(path);
    } else if (!m_pendingScene.empty()) {
        setScene(std::move(m_pendingScene));
    }
}

void SceneViewport::initPrograms()
{
    const auto make = [this](const char* v, const char* f) -> QOpenGLShaderProgram* {
        auto* p = new QOpenGLShaderProgram(this);
        if (!p->addShaderFromSourceCode(QOpenGLShader::Vertex, v)
            || !p->addShaderFromSourceCode(QOpenGLShader::Fragment, f)
            || !p->link()) {
            m_lastError = p->log();
            delete p;
            return nullptr;
        }
        return p;
    };
    m_pbrProg   = make(kPbrVert, kPbrFrag);
    m_depthProg = make(kDepthVert, kDepthFrag);
    m_skyProg   = make(kSkyVert, kSkyFrag);
    m_gridProg  = make(kGridVert, kGridFrag);
}

void SceneViewport::recreateShadowTarget()
{
    if (m_shadowFbo) { glDeleteFramebuffers(1, &m_shadowFbo); m_shadowFbo = 0; }
    if (m_shadowTex) { glDeleteTextures(1, &m_shadowTex); m_shadowTex = 0; }
    const int res = m_light.shadowRes;
    glGenTextures(1, &m_shadowTex);
    glBindTexture(GL_TEXTURE_2D, m_shadowTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, res, res, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
    const float border[] = {1.0f, 1.0f, 1.0f, 1.0f};
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, border);

    glGenFramebuffers(1, &m_shadowFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, m_shadowFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, m_shadowTex, 0);
    glDrawBuffer(GL_NONE);
    glReadBuffer(GL_NONE);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        qWarning("阴影 FBO 不完整");
    glBindFramebuffer(GL_FRAMEBUFFER, defaultFramebufferObject());
}

void SceneViewport::initEnvironment()
{
    QImage panorama(ViewerContext::dataPath(QStringLiteral("env/kloofendal_48d_partly_cloudy_puresky.jpg")));
    if (panorama.isNull()) {
        // 离线兜底：程序化渐变天空（上蓝下灰）
        panorama = QImage(512, 256, QImage::Format_RGBA8888);
        for (int y = 0; y < panorama.height(); ++y) {
            const float t = static_cast<float>(y) / panorama.height();
            const QColor c = QColor::fromRgbF(0.35 + 0.3 * t, 0.5 + 0.25 * t, 0.85 - 0.2 * t);
            for (int x = 0; x < panorama.width(); ++x)
                panorama.setPixelColor(x, y, c);
        }
    }
    m_envCube = TextureUtils::createCubeMapFromPanorama(this, panorama, 512);
    m_envMaxLod = std::log2(512.0f);
}

void SceneViewport::rebuildGrid()
{
    const float r = m_scene.empty() ? 5.0f : m_scene.boundsRadius;
    m_gridExtent = qBound(10.0f, std::pow(10.0f, std::ceil(std::log10(qMax(r * 8.0f, 1.0f)))), 10000.0f);
    const float e = m_gridExtent;
    const float verts[] = {-e, 0, -e, e, 0, -e, -e, 0, e, e, 0, e};
    if (!m_gridVao) {
        glGenVertexArrays(1, &m_gridVao);
        glGenBuffers(1, &m_gridVbo);
    }
    glBindVertexArray(m_gridVao);
    glBindBuffer(GL_ARRAY_BUFFER, m_gridVbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
    glBindVertexArray(0);
    m_gridVertexCount = 4;
}

void SceneViewport::resizeGL(int w, int h)
{
    Q_UNUSED(w);
    Q_UNUSED(h);
    update();
}

// ---------------- 场景装载 ----------------

bool SceneViewport::loadSceneFile(const QString& path)
{
    if (!isValid()) {
        // 窗口首次绘制前上下文尚未创建（如命令行直接带文件启动）：
        // 记下请求，initializeGL 完成后自动补加载
        m_pendingScenePath = path;
        return true;
    }
    makeCurrent();
    RenderScene fresh;
    QString err;
    const bool ok = GltfLoader::load(path, fresh, this, &err);
    if (ok) {
        QString upErr;
        fresh.upload(this, &upErr);
        m_scene.clear(this);
        m_scene = std::move(fresh);
        m_selectedNode = -1;
        m_selectedMaterial = 0;
        fitCameraToScene();
        rebuildGrid();
        m_lastError = err.isEmpty() ? upErr : err; // 警告（如个别纹理解码失败）
        emit sceneChanged();
        update();
    } else {
        m_lastError = err;
        fresh.clear(this);
    }
    doneCurrent();
    return ok;
}

void SceneViewport::loadBuiltinDemo()
{
    setScene(buildDemoScene());
}

void SceneViewport::setScene(RenderScene&& scene)
{
    if (!isValid()) {
        // 上下文未就绪（如启动早期打开演示场景）：暂存场景，initializeGL 后补装载
        m_pendingScene = std::move(scene);
        return;
    }
    makeCurrent();
    scene.upload(this);
    m_scene.clear(this);
    m_scene = std::move(scene);
    m_selectedNode = -1;
    m_selectedMaterial = 0;
    fitCameraToScene();
    rebuildGrid();
    m_lastError.clear();
    doneCurrent();
    emit sceneChanged();
    update();
}

void SceneViewport::openSceneDialog()
{
    // 延迟到事件循环执行，避免在 paintGL 内嵌套模态对话框
    QTimer::singleShot(0, this, [this] {
        const QString startDir = m_scene.sourcePath.isEmpty()
            ? ViewerContext::dataPath(QStringLiteral("gltf"))
            : QFileInfo(m_scene.sourcePath).absolutePath();
        const QString path = QFileDialog::getOpenFileName(
            this, QStringLiteral("打开 glTF 场景"), startDir,
            QStringLiteral("glTF 场景 (*.gltf *.glb);;所有文件 (*)"));
        if (!path.isEmpty())
            loadSceneFile(path);
    });
}

void SceneViewport::setSelectedNode(int index)
{
    m_selectedNode = (index >= 0 && index < static_cast<int>(m_scene.nodes.size())) ? index : -1;
    if (m_selectedNode >= 0 && !m_scene.nodes[m_selectedNode].primitives.empty()) {
        const int pi = m_scene.nodes[m_selectedNode].primitives.front();
        if (pi >= 0 && pi < static_cast<int>(m_scene.primitives.size()))
            m_selectedMaterial = m_scene.primitives[pi].materialIndex;
    }
    update();
}

void SceneViewport::setContinuousRender(bool on)
{
    m_continuous = on;
    if (on && isVisible())
        m_frameTimer->start();
    else
        m_frameTimer->stop();
    update();
}

void SceneViewport::setUiVisible(bool on)
{
    m_uiVisible = on;
    update();
}

// ---------------- 相机 ----------------

QVector3D SceneViewport::cameraEye() const
{
    const float yaw = qDegreesToRadians(m_camYaw);
    const float pitch = qDegreesToRadians(m_camPitch);
    const QVector3D offset(std::cos(pitch) * std::sin(yaw), std::sin(pitch),
                           std::cos(pitch) * std::cos(yaw));
    return m_camTarget + offset * m_camDistance;
}

QMatrix4x4 SceneViewport::cameraView() const
{
    QMatrix4x4 v;
    v.lookAt(cameraEye(), m_camTarget, QVector3D(0.0f, 1.0f, 0.0f));
    return v;
}

void SceneViewport::fitCameraToScene()
{
    m_camTarget = m_scene.boundsCenter;
    m_camDistance = qMax(m_scene.boundsRadius * 2.8f, 0.1f);
    m_camYaw = 35.0f;
    m_camPitch = 20.0f;
}

void SceneViewport::resetCamera()
{
    fitCameraToScene();
    update();
}

void SceneViewport::fitLightToScene()
{
    const float r = qMax(m_scene.boundsRadius, 0.1f);
    m_light.lightSpan = r * 1.3f;
    m_light.lightDist = r * 3.0f;
}

QMatrix4x4 SceneViewport::lightViewProj()
{
    if (m_light.autoFit)
        fitLightToScene();
    const QVector3D dir = m_light.direction.normalized();
    const QVector3D center = m_scene.empty() ? QVector3D(0, 0, 0) : m_scene.boundsCenter;
    const QVector3D eye = center - dir * m_light.lightDist;
    const QVector3D up = qAbs(dir.y()) > 0.99f ? QVector3D(0, 0, 1) : QVector3D(0, 1, 0);
    QMatrix4x4 view;
    view.lookAt(eye, center, up);
    QMatrix4x4 proj;
    const float r = qMax(m_scene.boundsRadius, 0.1f);
    proj.ortho(-m_light.lightSpan, m_light.lightSpan, -m_light.lightSpan, m_light.lightSpan,
               qMax(0.05f, m_light.lightDist - r * 2.0f), m_light.lightDist + r * 2.0f + 1.0f);
    return proj * view;
}

// ---------------- 绘制项收集 ----------------

void SceneViewport::collectDrawItems(std::vector<DrawItem>& opaque, std::vector<DrawItem>& blend,
                                     std::vector<DrawItem>& casters, const QVector3D& eye) const
{
    opaque.clear();
    blend.clear();
    casters.clear();
    const int nodeCount = static_cast<int>(m_scene.nodes.size());
    if (nodeCount == 0)
        return;

    // 可见性沿层级继承
    std::vector<char> vis(nodeCount, 0);
    std::vector<std::pair<int, bool>> stack;
    for (int r : m_scene.roots)
        stack.emplace_back(r, true);
    while (!stack.empty()) {
        const auto [i, inherit] = stack.back();
        stack.pop_back();
        if (i < 0 || i >= nodeCount)
            continue;
        vis[i] = inherit && m_scene.nodes[i].visible;
        for (int c : m_scene.nodes[i].children)
            stack.emplace_back(c, vis[i] != 0);
    }

    for (int ni = 0; ni < nodeCount; ++ni) {
        if (!vis[ni])
            continue;
        for (int pi : m_scene.nodes[ni].primitives) {
            if (pi < 0 || pi >= static_cast<int>(m_scene.primitives.size()))
                continue;
            const ScenePrimitive& prim = m_scene.primitives[pi];
            if (prim.indexCount == 0)
                continue;
            int mi = prim.materialIndex;
            if (mi < 0 || mi >= static_cast<int>(m_scene.materials.size()))
                mi = 0;
            const PbrMaterial& mat = m_scene.materials[mi];
            DrawItem item{ni, pi, m_world[ni]};
            if (mat.alphaMode == 2) {
                blend.push_back(item);
            } else {
                opaque.push_back(item);
                casters.push_back(item); // 半透明(BLEND)不投影，OPAQUE/MASK 投影
            }
        }
    }
    // 半透明按远→近排序
    std::sort(blend.begin(), blend.end(), [&eye, this](const DrawItem& a, const DrawItem& b) {
        const QVector3D ca = a.world.map(m_scene.primitives[a.prim].vertices.empty()
            ? QVector3D() : QVector3D(m_scene.primitives[a.prim].vertices[0],
                                      m_scene.primitives[a.prim].vertices[1],
                                      m_scene.primitives[a.prim].vertices[2]));
        const QVector3D cb = b.world.map(m_scene.primitives[b.prim].vertices.empty()
            ? QVector3D() : QVector3D(m_scene.primitives[b.prim].vertices[0],
                                      m_scene.primitives[b.prim].vertices[1],
                                      m_scene.primitives[b.prim].vertices[2]));
        return (ca - eye).lengthSquared() > (cb - eye).lengthSquared();
    });
}

// ---------------- 渲染 pass ----------------

void SceneViewport::renderShadowPass(const QMatrix4x4& lightVP, const std::vector<DrawItem>& casters)
{
    glBindFramebuffer(GL_FRAMEBUFFER, m_shadowFbo);
    glViewport(0, 0, m_light.shadowRes, m_light.shadowRes);
    glClear(GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(2.0f, 4.0f);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_FRONT);   // 正面剔除减少阴影痤疮

    m_depthProg->bind();
    m_depthProg->setUniformValue("uLightVP", lightVP);
    for (const DrawItem& item : casters) {
        const ScenePrimitive& p = m_scene.primitives[item.prim];
        if (!p.vao)
            continue;
        m_depthProg->setUniformValue("uModel", item.world);
        glBindVertexArray(p.vao);
        glDrawElements(GL_TRIANGLES, p.indexCount, GL_UNSIGNED_INT, nullptr);
    }
    glBindVertexArray(0);
    m_depthProg->release();

    glDisable(GL_POLYGON_OFFSET_FILL);
    glCullFace(GL_BACK);
    glBindFramebuffer(GL_FRAMEBUFFER, defaultFramebufferObject());
}

void SceneViewport::renderScenePass(const QMatrix4x4& view, const QMatrix4x4& proj,
                                    const QVector3D& eye, const QMatrix4x4& lightVP,
                                    const std::vector<DrawItem>& opaque, const std::vector<DrawItem>& blend)
{
    m_lastDraws = static_cast<int>(opaque.size() + blend.size());
    m_lastTriangles = 0;

    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glPolygonMode(GL_FRONT_AND_BACK, m_render.wireframe ? GL_LINE : GL_FILL);

    m_pbrProg->bind();
    m_pbrProg->setUniformValue("uView", view);
    m_pbrProg->setUniformValue("uProj", proj);
    m_pbrProg->setUniformValue("uCamPos", eye);
    m_pbrProg->setUniformValue("uLightVP", lightVP);
    m_pbrProg->setUniformValue("uLightDir", -m_light.direction.normalized());
    m_pbrProg->setUniformValue("uLightColor", m_light.color * m_light.intensity);
    m_pbrProg->setUniformValue("uAmbient", m_light.ambient);
    m_pbrProg->setUniformValue("uShadowOn", (m_light.castShadow && m_shadowTex) ? 1 : 0);
    m_pbrProg->setUniformValue("uShadowBias", m_light.shadowBias);
    m_pbrProg->setUniformValue("uShadowNormalBias", m_light.shadowNormalBias);
    m_pbrProg->setUniformValue("uShadowTexel", 1.0f / static_cast<float>(m_light.shadowRes));
    m_pbrProg->setUniformValue("uEnvMaxLod", m_envMaxLod);
    m_pbrProg->setUniformValue("uIBL", m_render.iblIntensity);
    m_pbrProg->setUniformValue("uPBR", m_render.pbr ? 1 : 0);
    m_pbrProg->setUniformValue("uTonemap", m_render.tonemap ? 1 : 0);
    m_pbrProg->setUniformValue("uGamma", m_render.gamma ? 1 : 0);
    m_pbrProg->setUniformValue("uExposure", m_render.exposure);
    glActiveTexture(GL_TEXTURE6);
    glBindTexture(GL_TEXTURE_2D, m_shadowTex ? m_shadowTex : m_dummyTex);
    m_pbrProg->setUniformValue("uShadowMap", 6);
    glActiveTexture(GL_TEXTURE7);
    glBindTexture(GL_TEXTURE_CUBE_MAP, m_envCube);
    m_pbrProg->setUniformValue("uEnv", 7);

    const auto drawItem = [this](const DrawItem& item) {
        const ScenePrimitive& p = m_scene.primitives[item.prim];
        if (!p.vao)
            return;
        int mi = p.materialIndex;
        if (mi < 0 || mi >= static_cast<int>(m_scene.materials.size()))
            mi = 0;
        const PbrMaterial& mat = m_scene.materials[mi];
        m_pbrProg->setUniformValue("uModel", item.world);
        m_pbrProg->setUniformValue("uNormalMat", QMatrix4x4(item.world.normalMatrix()));
        m_pbrProg->setUniformValue("uBaseColor", mat.baseColorFactor);
        m_pbrProg->setUniformValue("uMetallic", mat.metallicFactor);
        m_pbrProg->setUniformValue("uRoughness", mat.roughnessFactor);
        m_pbrProg->setUniformValue("uEmissive", mat.emissiveFactor);
        m_pbrProg->setUniformValue("uNormalScale", mat.normalScale);
        m_pbrProg->setUniformValue("uOcclusionStrength", mat.occlusionStrength);
        m_pbrProg->setUniformValue("uAlphaCutoff", mat.alphaCutoff);
        m_pbrProg->setUniformValue("uAlphaMode", mat.alphaMode);

        const unsigned int texs[5] = {mat.baseColorTex, mat.metallicRoughnessTex, mat.normalTex,
                                      mat.occlusionTex, mat.emissiveTex};
        const char* names[5] = {"uBaseTex", "uMRTex", "uNormalTex", "uOcclusionTex", "uEmissiveTex"};
        const char* flags[5] = {"uHasBaseTex", "uHasMRTex", "uHasNormalTex", "uHasOcclusionTex", "uHasEmissiveTex"};
        for (int t = 0; t < 5; ++t) {
            glActiveTexture(GL_TEXTURE0 + t);
            glBindTexture(GL_TEXTURE_2D, texs[t] ? texs[t] : m_dummyTex);
            m_pbrProg->setUniformValue(names[t], t);
            m_pbrProg->setUniformValue(flags[t], texs[t] ? 1 : 0);
        }
        if (mat.doubleSided || m_render.wireframe)
            glDisable(GL_CULL_FACE);
        else
            glEnable(GL_CULL_FACE);
        glBindVertexArray(p.vao);
        glDrawElements(GL_TRIANGLES, p.indexCount, GL_UNSIGNED_INT, nullptr);
        m_lastTriangles += p.indexCount / 3;
    };

    // 天空盒先画（深度恒 1 且不写深度），避免覆盖后续不写深度的网格
    if (m_render.skybox && m_envCube) {
        renderSkybox(view, proj);
        m_pbrProg->bind(); // release() 会解绑到程序 0，必须重新绑定
    }

    for (const DrawItem& item : opaque)
        drawItem(item);

    // 地面网格（深度写入关闭，半透明叠加）
    if (m_render.grid && m_gridVao) {
        renderGrid(proj * view);
        m_pbrProg->bind(); // 同上，保证半透明通道仍使用 PBR 程序
    }

    // 半透明：远→近
    if (!blend.empty()) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDepthMask(GL_FALSE);
        for (const DrawItem& item : blend)
            drawItem(item);
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
    }

    glBindVertexArray(0);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    m_pbrProg->release();
}

void SceneViewport::renderSkybox(const QMatrix4x4& view, const QMatrix4x4& proj)
{
    glDepthMask(GL_FALSE);
    glDepthFunc(GL_LEQUAL);
    glDisable(GL_CULL_FACE);
    m_skyProg->bind();
    m_skyProg->setUniformValue("uView", view);
    m_skyProg->setUniformValue("uProj", proj);
    m_skyProg->setUniformValue("uExposure", m_render.exposure);
    glActiveTexture(GL_TEXTURE7);
    glBindTexture(GL_TEXTURE_CUBE_MAP, m_envCube);
    m_skyProg->setUniformValue("uEnv", 7);
    glBindVertexArray(m_skyVao);
    glDrawArrays(GL_TRIANGLES, 0, 36);
    glBindVertexArray(0);
    m_skyProg->release();
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
}

void SceneViewport::renderGrid(const QMatrix4x4& vp)
{
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    m_gridProg->bind();
    m_gridProg->setUniformValue("uVP", vp);
    m_gridProg->setUniformValue("uCamPos", cameraEye());
    m_gridProg->setUniformValue("uFade", m_gridExtent * 0.85f);
    glBindVertexArray(m_gridVao);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, m_gridVertexCount);
    glBindVertexArray(0);
    m_gridProg->release();
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
}

// ---------------- 帧循环 ----------------

void SceneViewport::paintGL()
{
    if (!m_glReady) {
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        return;
    }

    const float interval = m_frameClock.isValid() ? cpuMs(m_frameClock) : 0.0f;
    m_frameClock.restart();
    m_paintClock.restart();
    pollGpuTimers();

    const float dpr = static_cast<float>(devicePixelRatioF());
    const int w = width(), h = height();
    const float aspect = h > 0 ? static_cast<float>(w) / static_cast<float>(h) : 1.0f;
    const float radius = qMax(m_scene.boundsRadius, 0.001f);
    QMatrix4x4 proj;
    proj.perspective(45.0f, aspect, qMax(radius * 0.01f, 0.01f),
                     qMax(radius * 100.0f, m_camDistance * 4.0f));
    const QMatrix4x4 view = cameraView();
    const QVector3D eye = cameraEye();
    m_scene.computeWorldTransforms(m_world);
    const QMatrix4x4 lightVP = lightViewProj();
    std::vector<DrawItem> opaque, blend, casters;
    collectDrawItems(opaque, blend, casters, eye);

    GpuQuery gq{};
    gq.serial = m_serial;
    if (m_gpuTiming) {
        glGenQueries(4, gq.ids);
        glQueryCounter(gq.ids[0], GL_TIMESTAMP);
    }

    // pass 1：阴影深度
    float shadowMs = 0.0f;
    {
        QElapsedTimer t;
        t.start();
        if (m_light.castShadow && m_shadowFbo && !casters.empty())
            renderShadowPass(lightVP, casters);
        shadowMs = cpuMs(t);
    }
    if (m_gpuTiming)
        glQueryCounter(gq.ids[1], GL_TIMESTAMP);

    // pass 2：主场景（PBR + 网格 + 天空盒 + 半透明）
    float sceneMs = 0.0f;
    {
        QElapsedTimer t;
        t.start();
        glBindFramebuffer(GL_FRAMEBUFFER, defaultFramebufferObject());
        glViewport(0, 0, static_cast<int>(w * dpr), static_cast<int>(h * dpr));
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        renderScenePass(view, proj, eye, lightVP, opaque, blend);
        sceneMs = cpuMs(t);
    }
    if (m_gpuTiming)
        glQueryCounter(gq.ids[2], GL_TIMESTAMP);

    // pass 3：ImGui 编辑器
    float uiMs = 0.0f;
    {
        QElapsedTimer t;
        t.start();
        renderImGui();
        uiMs = cpuMs(t);
    }
    if (m_gpuTiming) {
        glQueryCounter(gq.ids[3], GL_TIMESTAMP);
        m_pendingQueries.push_back(gq);
        // 查询积压保护：超过 32 帧未回读则丢弃最旧
        while (m_pendingQueries.size() > 32) {
            glDeleteQueries(4, m_pendingQueries.front().ids);
            m_pendingQueries.pop_front();
        }
    }

    FrameSample s;
    s.serial = m_serial++;
    s.cpuMs = cpuMs(m_paintClock);
    s.shadowMs = shadowMs;
    s.sceneMs = sceneMs;
    s.uiMs = uiMs;
    s.draws = m_lastDraws;
    s.triangles = m_lastTriangles;
    m_samples.push_back(s);
    if (m_samples.size() > 240)
        m_samples.pop_front();
    m_intervals.push_back(interval);
    if (m_intervals.size() > 120)
        m_intervals.pop_front();

    if (++m_statCounter >= 10) {
        m_statCounter = 0;
        double cpu = 0.0, gpu = 0.0, itv = 0.0;
        int gpuN = 0, itvN = 0;
        const int n = static_cast<int>(m_samples.size());
        for (int i = qMax(0, n - 30); i < n; ++i) {
            cpu += m_samples[i].cpuMs;
            if (m_samples[i].gpuMs > 0.0f) { gpu += m_samples[i].gpuMs; ++gpuN; }
        }
        for (float v : m_intervals) { if (v > 0.0f) { itv += v; ++itvN; } }
        const double cpuAvg = cpu / qMax(1, qMin(30, n));
        const double gpuAvg = gpuN ? gpu / gpuN : 0.0;
        const double fps = itvN ? 1000.0 / (itv / itvN) : 0.0;
        emit frameStatsUpdated(fps, cpuAvg, gpuAvg);
    }

    // 无桌面/CI 自检：渲染 30 帧后抓取帧缓冲存盘并退出
    if (!m_snapshotPath.isEmpty() && m_serial == 30) {
        const QString path = m_snapshotPath;
        QTimer::singleShot(0, this, [this, path] {
            grabFramebuffer().save(path);
            QCoreApplication::quit();
        });
    }
}

void SceneViewport::pollGpuTimers()
{
    while (!m_pendingQueries.empty()) {
        GpuQuery& gq = m_pendingQueries.front();
        GLint available = 0;
        glGetQueryObjectiv(gq.ids[3], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
            break;
        GLuint64 t[4] = {0, 0, 0, 0};
        for (int i = 0; i < 4; ++i)
            glGetQueryObjectui64v(gq.ids[i], GL_QUERY_RESULT, &t[i]);
        glDeleteQueries(4, gq.ids);
        const float gpuMs = static_cast<float>((t[3] - t[0]) / 1e6);
        for (FrameSample& s : m_samples) {
            if (s.serial == gq.serial) {
                s.gpuMs = gpuMs;
                break;
            }
        }
        m_pendingQueries.pop_front();
    }
}

void SceneViewport::renderImGui()
{
    if (!m_uiVisible || !ImGui::GetCurrentContext())
        return;
    ImGui_ImplOpenGL3_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(width()), static_cast<float>(height()));
    const float dpr = static_cast<float>(devicePixelRatioF());
    io.DisplayFramebufferScale = ImVec2(dpr, dpr);
    const float itv = m_intervals.empty() ? 16.7f : m_intervals.back();
    io.DeltaTime = qBound(0.0001f, itv / 1000.0f, 0.1f);
    ImGui::NewFrame();
    buildEditorUi();
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}

void SceneViewport::initImGui()
{
    shutdownImGui();
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    // 中文字体：优先系统雅黑/黑体，缺失时回退内置字体（中文显示为占位符）
    const QStringList candidates = {
        QStringLiteral("C:/Windows/Fonts/msyh.ttc"),
        QStringLiteral("C:/Windows/Fonts/simhei.ttf"),
        QStringLiteral("/usr/share/fonts/truetype/wqy/wqy-microhei.ttc"),
        QStringLiteral("/System/Library/Fonts/PingFang.ttc")
    };
    bool fontLoaded = false;
    for (const QString& path : candidates) {
        if (QFile::exists(path)) {
            ImFont* font = io.Fonts->AddFontFromFileTTF(path.toUtf8().constData(), 17.0f, nullptr,
                                                        io.Fonts->GetGlyphRangesChineseFull());
            if (font) {
                fontLoaded = true;
                break;
            }
        }
    }
    if (!fontLoaded)
        io.Fonts->AddFontDefault();
    ImGui::StyleColorsDark();
    ImGui_ImplOpenGL3_Init("#version 330");
}

void SceneViewport::shutdownImGui()
{
    if (ImGui::GetCurrentContext()) {
        ImGui_ImplOpenGL3_Shutdown();
        ImGui::DestroyContext();
    }
}

// ---------------- 交互 ----------------

void SceneViewport::mousePressEvent(QMouseEvent* event)
{
    feedImGuiMouse(event);
    if (ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureMouse) {
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton)
        m_orbiting = true;
    else if (event->button() == Qt::RightButton || event->button() == Qt::MiddleButton)
        m_panning = true;
    m_lastMousePos = event->position();
    event->accept();
}

void SceneViewport::mouseMoveEvent(QMouseEvent* event)
{
    feedImGuiMouse(event);
    if (ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureMouse) {
        event->accept();
        return;
    }
    const QPointF delta = event->position() - m_lastMousePos;
    m_lastMousePos = event->position();
    if (m_orbiting) {
        m_camYaw += static_cast<float>(delta.x()) * 0.3f;
        m_camPitch = qBound(-89.0f, m_camPitch + static_cast<float>(delta.y()) * 0.3f, 89.0f);
        update();
    } else if (m_panning) {
        const QMatrix4x4 view = cameraView();
        const QVector3D right = view.row(0).toVector3D();
        const QVector3D up = view.row(1).toVector3D();
        const float k = m_camDistance * 0.0016f;
        m_camTarget -= right * static_cast<float>(delta.x()) * k;
        m_camTarget += up * static_cast<float>(delta.y()) * k;
        update();
    }
    event->accept();
}

void SceneViewport::mouseReleaseEvent(QMouseEvent* event)
{
    feedImGuiMouse(event);
    m_orbiting = false;
    m_panning = false;
    event->accept();
}

void SceneViewport::wheelEvent(QWheelEvent* event)
{
    feedImGuiWheel(event);
    if (ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureMouse) {
        event->accept();
        return;
    }
    const float steps = static_cast<float>(event->angleDelta().y()) / 120.0f;
    m_camDistance = qBound(0.01f, m_camDistance * std::pow(0.9f, steps), 1e6f);
    update();
    event->accept();
}

void SceneViewport::keyPressEvent(QKeyEvent* event)
{
    feedImGuiKey(event);
    if (ImGui::GetCurrentContext() && ImGui::GetIO().WantCaptureKeyboard) {
        event->accept();
        return;
    }
    switch (event->key()) {
    case Qt::Key_F: resetCamera(); break;
    case Qt::Key_G: m_render.grid = !m_render.grid; update(); break;
    case Qt::Key_H: setUiVisible(!m_uiVisible); break;
    case Qt::Key_Space: setContinuousRender(!m_continuous); break;
    case Qt::Key_Escape: setSelectedNode(-1); break;
    default: QOpenGLWidget::keyPressEvent(event); return;
    }
    event->accept();
}

void SceneViewport::showEvent(QShowEvent* event)
{
    QOpenGLWidget::showEvent(event);
    if (m_continuous)
        m_frameTimer->start();
    update();
}

void SceneViewport::hideEvent(QHideEvent* event)
{
    m_frameTimer->stop();
    QOpenGLWidget::hideEvent(event);
}