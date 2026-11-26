#pragma once

#include <vector>

#include <QMatrix4x4>
#include <QString>
#include <QVector3D>

#include "viewer_core_global.h"

class Scene;
class QMatrix4x4;
class QOpenGLShaderProgram;
class QOpenGLFunctions_3_3_Core;

// PBR 渲染设置，ImGui 编辑器直接编辑该结构
struct VIEWER_CORE_EXPORT RenderSettings
{
    enum DebugView {
        Shaded = 0,
        Albedo,
        NormalView,
        RoughnessView,
        MetallicView,
        OcclusionView,
        ShadowView,
        DebugViewCount
    };

    float exposure = 1.1f;
    float envIntensity = 0.8f;
    bool directLighting = true;
    bool shadows = true;
    float shadowSoftness = 1.0f;
    float shadowBias = 0.0018f;
    bool skybox = true;
    bool grid = true;
    bool showSelection = true;
    float sunAzimuth = 280.0f;
    float sunElevation = 38.0f;
    float sunIntensity = 3.0f;
    QVector3D sunColor{1.0f, 0.97f, 0.92f};
    int debugView = Shaded;
};

// 帧耗时统计（CPU 由 GLViewport 汇报，GPU 由 GL_TIME_ELAPSED 查询）
struct VIEWER_CORE_EXPORT FrameStats
{
    static constexpr int kHistorySize = 180;

    double cpuMs = 0.0;
    double fps = 0.0;
    double gpuShadowMs = 0.0;
    double gpuMainMs = 0.0;
    int drawCalls = 0;
    int shadowDrawCalls = 0;
    long long triangles = 0;
    int framebufferWidth = 0;
    int framebufferHeight = 0;

    double history[kHistorySize] = {};
    int historyCount = 0;
    int historyOffset = 0;
    double avgMs = 0.0;
    double minMs = 0.0;
    double maxMs = 0.0;

    void pushSample(double ms);
};

class VIEWER_CORE_EXPORT SceneRenderer
{
public:
    SceneRenderer();
    ~SceneRenderer();

    void setScene(Scene* scene);
    Scene* scene() const { return m_scene; }

    RenderSettings& settings() { return m_settings; }
    const RenderSettings& settings() const { return m_settings; }

    // 空字符串关闭环境贴图；非空路径在下一次 render 中解码并上传
    bool setEnvironmentPath(const QString& path);
    QString environmentPath() const { return m_envPath; }

    void render(QOpenGLFunctions_3_3_Core* gl, int defaultFbo, int fbWidth, int fbHeight,
                const QMatrix4x4& view, const QMatrix4x4& proj, const QVector3D& eye,
                int selectedNode, bool wireframeMode);

    const FrameStats& stats() const { return m_stats; }
    void reportCpuFrame(double ms, double fps, int fbWidth, int fbHeight);

    QVector3D sunDirection() const;

    // 需在 GL 上下文当前时调用
    void destroy(QOpenGLFunctions_3_3_Core* gl);

private:
    struct MeshGpu
    {
        unsigned int vao = 0;
        unsigned int vbo = 0;
        unsigned int ibo = 0;
        int indexCount = 0;
    };

    bool ensurePrograms(QOpenGLFunctions_3_3_Core* gl);
    void ensureWhiteTexture(QOpenGLFunctions_3_3_Core* gl);
    void rebuildSceneResources(QOpenGLFunctions_3_3_Core* gl);
    void releaseSceneResources(QOpenGLFunctions_3_3_Core* gl);
    void rebuildEnvironment(QOpenGLFunctions_3_3_Core* gl);
    void ensureShadowMap(QOpenGLFunctions_3_3_Core* gl);
    bool ensureRenderTargets(QOpenGLFunctions_3_3_Core* gl, int width, int height);
    void releaseRenderTargets(QOpenGLFunctions_3_3_Core* gl);
    void ensureLineResources(QOpenGLFunctions_3_3_Core* gl);
    void ensureTimerQueries(QOpenGLFunctions_3_3_Core* gl);

    void drawShadowPass(QOpenGLFunctions_3_3_Core* gl);
    void drawSkybox(QOpenGLFunctions_3_3_Core* gl, const QMatrix4x4& viewRot, const QMatrix4x4& proj);
    void drawGrid(QOpenGLFunctions_3_3_Core* gl, const QMatrix4x4& viewProj);
    void drawSelection(QOpenGLFunctions_3_3_Core* gl, const QMatrix4x4& viewProj, int selectedNode);
    void drawTonemap(QOpenGLFunctions_3_3_Core* gl, unsigned int hdrTexture);
    void destroyPrograms();

    Scene* m_scene = nullptr;
    RenderSettings m_settings;
    FrameStats m_stats;

    QString m_envPath;
    bool m_envDirty = false;
    unsigned int m_envTexture = 0;
    int m_envMaxLod = 10;

    bool m_sceneResourcesDirty = false;
    std::vector<MeshGpu> m_meshGpu;
    std::vector<unsigned int> m_textureGpu;
    unsigned int m_whiteTexture = 0;

    QOpenGLShaderProgram* m_pbrProgram = nullptr;
    QOpenGLShaderProgram* m_shadowProgram = nullptr;
    QOpenGLShaderProgram* m_skyProgram = nullptr;
    QOpenGLShaderProgram* m_lineProgram = nullptr;
    QOpenGLShaderProgram* m_tonemapProgram = nullptr;

    unsigned int m_skyVao = 0;
    unsigned int m_skyVbo = 0;
    unsigned int m_gridVao = 0;
    unsigned int m_gridVbo = 0;
    unsigned int m_axisVao = 0;
    unsigned int m_axisVbo = 0;
    unsigned int m_lineVao = 0;
    unsigned int m_lineVbo = 0;
    unsigned int m_emptyVao = 0;

    unsigned int m_shadowFbo = 0;
    unsigned int m_shadowTexture = 0;
    static constexpr int kShadowSize = 2048;

    unsigned int m_hdrFbo = 0;
    unsigned int m_hdrColor = 0;
    unsigned int m_hdrDepth = 0;
    unsigned int m_resolveFbo = 0;
    unsigned int m_resolveColor = 0;
    int m_targetWidth = 0;
    int m_targetHeight = 0;
    int m_msaaSamples = 4;
    bool m_hdrReady = false;

    unsigned int m_timerQueries[2][2] = {};
    bool m_timerPending[2][2] = {};
    int m_timerSlot = 0;

    QMatrix4x4 m_lightSpaceMatrix;
};
