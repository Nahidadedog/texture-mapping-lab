#pragma once

#include <memory>

#include <QMainWindow>

#include "ViewerContext.h"
#include "viewer_core_global.h"

class QTreeView;
class QFileSystemModel;
class QModelIndex;
class QDragEnterEvent;
class QDropEvent;
class PluginInterface;
class Mesh;
class Scene;

// 框架内核主窗口：文件树、模型加载、OpenGL 视口、底部信息栏。
// 支持 OBJ（传统 Phong 路径）与 glTF / GLB（PBR 场景渲染器）。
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

    // 按扩展名路由：.obj 走旧的单网格路径，.gltf/.glb 走 PBR 场景路径
    bool loadModel(const QString& path);
    void closeModel();

protected:
    void resizeEvent(QResizeEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    void buildLayout();
    void createMenus();
    void openFolder();
    void openModelDialog();
    void onTreeClicked(const QModelIndex& index);
    bool loadObj(const QString& path);
    bool loadScene(const QString& path);
    static bool isSupportedModel(const QString& path);

    ViewerContext m_ctx;
    QTreeView* m_treeView = nullptr;
    QFileSystemModel* m_fileModel = nullptr;
    std::unique_ptr<Mesh> m_mesh;
    std::unique_ptr<Scene> m_scene;
};
