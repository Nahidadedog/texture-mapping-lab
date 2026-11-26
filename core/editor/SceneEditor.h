#pragma once

#include <QString>
#include <QStringList>
#include <QVector3D>

#include <functional>
#include <memory>
#include <vector>

#include "SceneRenderer.h"

class GLViewport;

namespace gltf {
class GltfScene;
} // namespace gltf

// 场景编辑器：ImGui 界面 + 编辑状态 + 编辑结果持久化（sidecar JSON）。
//
// 编辑的数据直接写回 GltfScene（节点 TRS / 可见性 / 材质参数）与 SceneRenderer 的
// 光照、渲染设置；"保存"时把这些写进 <模型路径>.scene.json，下次打开同一模型自动恢复，
// 这样不会改动原始 .gltf / .glb 文件。
class SceneEditor
{
public:
    explicit SceneEditor(GLViewport* viewport);
    ~SceneEditor();

    // 主窗口加载完 glTF 后调用
    void setScene(std::shared_ptr<gltf::GltfScene> scene, const QString& path,
                  const QStringList& warnings = QStringList(), double loadMilliseconds = 0.0);
    gltf::GltfScene* scene() const { return m_scene.get(); }
    bool hasUnsavedChanges() const { return m_dirty; }

    int selectedNode() const { return m_selected; }
    void frameSelected();        // 相机对准选中节点（含子树）

    bool save();                 // 写到 sidecar（<模型>.scene.json）
    bool saveAs();               // 弹"另存为"对话框

    // ImGuiLayer 在 NewFrame / Render 之间调用
    void draw();
    // Render 之后调用：执行文件对话框等会进入嵌套事件循环的动作
    void runPostDrawActions();

    void setLoadSceneHandler(std::function<bool(const QString&)> handler) { m_loadScene = std::move(handler); }
    void setLogHandler(std::function<void(const QString&)> handler) { m_log = std::move(handler); }

private:
    void drawMainMenu();
    void drawHierarchy();
    void drawNodeTree(int nodeIndex, bool forceOpen);
    void drawInspector();
    void drawMaterialEditor(int materialIndex, int primitiveIndex);
    void drawLighting();
    void drawRendererSettings();
    void drawProfiler();
    void drawSceneInfo();

    void selectNode(int nodeIndex);
    void markEdited();            // 节点变换 / 可见性改动：下一帧重算世界矩阵
    void deferAction(std::function<void()> action);
    void openSceneDialog();
    void reloadScene();
    QString sidecarPath() const;
    bool loadSidecar(const QString& path);
    bool writeSidecar(const QString& path);
    void log(const QString& text);

    GLViewport* m_viewport;
    SceneRenderer& m_renderer;
    std::shared_ptr<gltf::GltfScene> m_scene;
    QString m_scenePath;
    QStringList m_warnings;
    double m_loadMs = 0.0;
    bool m_dirty = false;
    int m_selected = -1;
    std::vector<std::function<void()>> m_postDrawActions;
    std::function<bool(const QString&)> m_loadScene;
    std::function<void(const QString&)> m_log;

    // 默认只打开层级 / 属性 / 帧耗时三个窗口，给 3D 视口留出中间区域；
    // 其余窗口从编辑器菜单栏"窗口"里勾选打开，位置在首次显示时排好
    struct WindowState {
        bool hierarchy = true;
        bool inspector = true;
        bool lighting = false;
        bool renderer = false;
        bool profiler = true;
        bool info = false;
    };
    WindowState m_window;
    bool m_forceOpenAll = false;
};
