#pragma once

#include <vector>

#include <QStringList>
#include <QVector3D>

#include "ViewerContext.h"
#include "viewer_core_global.h"

class GLViewport;
class Scene;
class SceneRenderer;

// ImGui 编辑器：场景面板 / 节点检查器 / 渲染设置 / 帧耗时分析。
class VIEWER_CORE_EXPORT EditorUi
{
public:
    void draw(GLViewport* viewport, ViewerContext* context);

    int selectedNode() const { return m_selectedNode; }
    void setSelectedNode(int node) { m_selectedNode = node; }
    void resetLayout() { m_applyLayout = true; }

private:
    void drawMenuBar(GLViewport* viewport, ViewerContext* context, Scene* scene, SceneRenderer* renderer);
    void drawScenePanel(GLViewport* viewport, ViewerContext* context, Scene* scene, SceneRenderer* renderer);
    void drawInspectorPanel(GLViewport* viewport, Scene* scene);
    void drawRendererPanel(SceneRenderer* renderer, Scene* scene);
    void drawPerformancePanel(SceneRenderer* renderer, Scene* scene);
    void drawAboutWindow();
    void drawNodeTree(Scene* scene, int nodeIndex);
    void placeWindow(float x, float y, float width, float height);

    int m_selectedNode = -1;
    int m_lastInspected = -1;
    Scene* m_lastScene = nullptr;
    bool m_layoutPlaced = false;
    bool m_applyLayout = true;

    bool m_showScene = true;
    bool m_showInspector = true;
    bool m_showRenderer = true;
    bool m_showPerformance = true;
    bool m_showAbout = false;

    std::vector<QVector3D> m_eulerDeg;
    QStringList m_envFiles;
};
