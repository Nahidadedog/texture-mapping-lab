#pragma once

#include <memory>

#include <QMainWindow>
#include <QStringList>

#include "ViewerContext.h"
#include "viewer_core_global.h"

class QTreeView;
class QFileSystemModel;
class QModelIndex;
class QStackedWidget;
class QSplitter;
class QAction;
class PluginInterface;
class Mesh;
class SceneViewport;

// 框架内核主窗口（对应 Python 版 VTKViewerCore）。
// 只保留基础能力：文件树、OBJ 加载、OpenGL 视口、底部信息栏，
// 所有扩展功能经 registerPlugin 挂载，事件统一分发到插件钩子。
class VIEWER_CORE_EXPORT MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    ViewerContext* context() { return &m_ctx; }

    // 插件注册入口：initialize -> createUi -> 挂载右侧面板
    void registerPlugin(PluginInterface* plugin);

    // 加载 OBJ 模型（实验模式，也可由命令行参数调用）
    bool loadModel(const QString& path);
    // 加载 glTF/GLB 场景（自动切换到场景编辑模式）
    bool loadScene(const QString& path);
    // 打开内置 PBR 演示场景（场景编辑模式）
    void openDemoScene();
    // 中央视口模式切换：false=纹理实验（GLViewport），true=场景编辑器（SceneViewport）
    void setSceneEditorMode(bool on);
    bool sceneEditorMode() const;
    SceneViewport* sceneViewport() { return m_sceneViewport; }

protected:
    void resizeEvent(QResizeEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private:
    void buildLayout();
    void createMenus();
    void openFolder();
    void onTreeClicked(const QModelIndex& index);
    void refreshSceneInfo();

    ViewerContext m_ctx;
    QTreeView* m_treeView = nullptr;
    QFileSystemModel* m_fileModel = nullptr;
    QStackedWidget* m_viewStack = nullptr;
    QSplitter* m_splitter = nullptr;
    QWidget* m_rightContainer = nullptr;
    SceneViewport* m_sceneViewport = nullptr;
    QAction* m_editorModeAction = nullptr;
    std::unique_ptr<Mesh> m_mesh;
    bool m_sceneMode = false;

    static QStringList modelFileFilters();
};
