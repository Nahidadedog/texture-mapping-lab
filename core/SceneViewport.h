#pragma once

#include <deque>
#include <vector>

#include <QElapsedTimer>
#include <QMatrix4x4>
#include <QOpenGLFunctions_3_3_Core>
#include <QOpenGLWidget>
#include <QVector3D>

#include "RenderScene.h"
#include "viewer_core_global.h"

class QOpenGLShaderProgram;
class QTimer;
struct ImGuiContext;

// 单帧耗时样本：CPU 绘制耗时 + GPU 计时（timestamp query）+ 分 pass 明细
struct VIEWER_CORE_EXPORT FrameSample
{
    quint64 serial = 0;
    float cpuMs    = 0.0f;
    float gpuMs    = 0.0f;   // 0 = GPU 计时不可用或尚未回读
    float shadowMs = 0.0f;
    float sceneMs  = 0.0f;
    float uiMs     = 0.0f;
    int   draws    = 0;
    int   triangles = 0;
};

// 场景编辑器视口：glTF 场景 + PBR（金属度/粗糙度）+ 方向光阴影贴图 + ImGui 编辑器 + 帧耗时分析。
// 与 GLViewport（纹理实验模式）并列，由 MainWindow 中央堆叠页切换，互不影响插件 ABI。
class VIEWER_CORE_EXPORT SceneViewport : public QOpenGLWidget, protected QOpenGLFunctions_3_3_Core
{
    Q_OBJECT

public:
    explicit SceneViewport(QWidget* parent = nullptr);
    ~SceneViewport() override;

    // 加载 .gltf/.glb（内部 makeCurrent，纹理解码后立即上传）
    bool loadSceneFile(const QString& path);
    // 内置演示场景（程序化生成，离线可用）
    void loadBuiltinDemo();
    // 接管已构建场景（如 OBJ 包装），上传并取景
    void setScene(RenderScene&& scene);
    // 弹出文件对话框（排队到事件循环，避免在 paintGL 内嵌套模态）
    void openSceneDialog();

    RenderScene* scene() { return &m_scene; }
    QString lastError() const { return m_lastError; }

    void resetCamera();
    void setSelectedNode(int index);
    int  selectedNode() const { return m_selectedNode; }
    void setContinuousRender(bool on);
    bool continuousRender() const { return m_continuous; }
    void setUiVisible(bool on);
    bool uiVisible() const { return m_uiVisible; }

signals:
    void sceneChanged();
    void frameStatsUpdated(double fps, double cpuMs, double gpuMs);

protected:
    void initializeGL() override;
    void resizeGL(int w, int h) override;
    void paintGL() override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    struct LightSettings
    {
        QVector3D direction{-0.45f, -1.0f, -0.35f}; // 光线传播方向（指向场景）
        QVector3D color{1.0f, 1.0f, 1.0f};
        float intensity = 3.0f;
        QVector3D ambient{0.03f, 0.03f, 0.03f};
        bool  castShadow = true;
        float shadowBias = 0.0015f;
        float shadowNormalBias = 0.02f;
        int   shadowRes = 2048;
        float lightSpan = 10.0f;  // 正交半宽
        float lightDist = 20.0f;
        bool  autoFit = true;
    };
    struct RenderSettings
    {
        bool  pbr = true;
        bool  wireframe = false;
        bool  skybox = true;
        bool  grid = true;
        bool  tonemap = true;
        bool  gamma = true;
        bool  freezeCulling = false;
        float exposure = 1.0f;
        float iblIntensity = 1.0f;
    };
    struct GpuQuery
    {
        quint64 serial = 0;
        unsigned int ids[4] = {0, 0, 0, 0}; // t0 帧首 / t1 阴影后 / t2 场景后 / t3 UI 后
    };
    struct DrawItem
    {
        int node = -1;
        int prim = -1;
        QMatrix4x4 world;
    };

    // ---- GL 初始化 ----
    void initPrograms();
    void recreateShadowTarget();
    void initEnvironment();
    void rebuildGrid();
    void initImGui();
    void shutdownImGui();

    // ---- 渲染 pass ----
    void renderShadowPass(const QMatrix4x4& lightVP, const std::vector<DrawItem>& casters);
    void renderScenePass(const QMatrix4x4& view, const QMatrix4x4& proj,
                         const QVector3D& eye, const QMatrix4x4& lightVP,
                         const std::vector<DrawItem>& opaque, const std::vector<DrawItem>& blend);
    void renderSkybox(const QMatrix4x4& view, const QMatrix4x4& proj);
    void renderGrid(const QMatrix4x4& vp);
    void renderImGui();
    void buildEditorUi();       // SceneEditorUi.cpp：ImGui 面板
    void pollGpuTimers();

    // ---- 相机 / 光照 ----
    QVector3D cameraEye() const;
    QMatrix4x4 cameraView() const;
    QMatrix4x4 lightViewProj();
    void fitCameraToScene();
    void fitLightToScene();
    void collectDrawItems(std::vector<DrawItem>& opaque, std::vector<DrawItem>& blend,
                          std::vector<DrawItem>& casters, const QVector3D& eye) const;

    // ---- ImGui 输入转发（SceneEditorUi.cpp）----
    void feedImGuiMouse(QMouseEvent* event);
    void feedImGuiWheel(QWheelEvent* event);
    void feedImGuiKey(QKeyEvent* event);
    void requestOpenSceneDialog();

    // 场景与 GPU 资源
    RenderScene m_scene;
    std::vector<QMatrix4x4> m_world;
    QOpenGLShaderProgram* m_pbrProg  = nullptr;
    QOpenGLShaderProgram* m_depthProg = nullptr;
    QOpenGLShaderProgram* m_skyProg  = nullptr;
    QOpenGLShaderProgram* m_gridProg = nullptr;
    unsigned int m_shadowFbo = 0, m_shadowTex = 0;
    unsigned int m_envCube = 0;
    unsigned int m_dummyTex = 0;
    unsigned int m_skyVao = 0, m_skyVbo = 0;
    unsigned int m_gridVao = 0, m_gridVbo = 0;
    int m_gridVertexCount = 0;
    float m_gridExtent = 10.0f;
    float m_envMaxLod = 9.0f;
    bool m_glReady = false;
    bool m_gpuTiming = false;

    // 状态
    LightSettings  m_light;
    RenderSettings m_render;
    QString m_lastError;
    QString m_pendingScenePath; // 上下文创建前收到的加载请求，initializeGL 完成后补执行
    RenderScene m_pendingScene; // 上下文创建前收到的演示场景，initializeGL 完成后补装载
    QString m_snapshotPath;   // VIEWER3D_SNAPSHOT 环境变量：第 30 帧抓帧存盘后退出（CI/无桌面自检）
    int  m_selectedNode = -1;
    int  m_selectedMaterial = 0;
    bool m_uiVisible = true;
    bool m_continuous = true;
    bool m_openDialogQueued = false;
    QTimer* m_frameTimer = nullptr;

    // 相机（轨道式）
    QVector3D m_camTarget{0.0f, 0.0f, 0.0f};
    float m_camYaw = 35.0f, m_camPitch = 20.0f, m_camDistance = 8.0f;
    QPointF m_lastMousePos;
    bool m_orbiting = false, m_panning = false;

    // 帧耗时
    QElapsedTimer m_frameClock;   // 帧间隔
    QElapsedTimer m_paintClock;   // 单帧 CPU 绘制
    std::deque<FrameSample> m_samples;      // 最近 240 帧
    std::deque<GpuQuery> m_pendingQueries;
    std::deque<float> m_intervals;          // 最近 120 帧间隔
    quint64 m_serial = 0;
    int m_statCounter = 0;
    int m_lastDraws = 0, m_lastTriangles = 0;

    friend struct SceneViewportUiAccess;
};