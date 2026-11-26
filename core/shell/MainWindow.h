#pragma once

#include <QMainWindow>
#include <QFileSystemModel>

#include <functional>
#include <memory>
#include <vector>

#include "PluginManager.h"
#include "ViewerContext.h"
#include "viewer_core_global.h"

class QCloseEvent;
class QPlainTextEdit;
class QResizeEvent;
class QTreeView;
class QAction;
class PluginInterface;
class Mesh;
class ImGuiLayer;
class SceneEditor;

namespace gltf {
class GltfScene;
} // namespace gltf

class VIEWER_CORE_EXPORT MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    ViewerContext* context() { return &m_ctx; }
    void registerPlugin(PluginInterface* plugin);

    // 扫描 plugins/ 目录并加载全部插件（main 里在 show() 之前调用一次）
    void loadPlugins();

    // 异步加载模型：按后缀分派，.obj 走 OBJ 路径，.gltf / .glb 走 glTF 场景路径。
    // 立即返回 true 表示请求已受理（文件存在且可读），解析在工作线程完成，
    // 结果通过 onDone(ok) 在 GUI 线程回调。连续调用时只有最后一次的结果会生效。
    bool loadModel(const QString& path, std::function<void(bool ok)> onDone = nullptr);

    SceneEditor* editor() const { return m_editor.get(); }

protected:
    void closeEvent(QCloseEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    void buildLayout();
    void createMenus();
    void setupEditor();
    void openFolder();
    void openGltfDialog();
    void onTreeClicked(const QModelIndex& index);
    bool loadGltfScene(const QString& path, std::function<void(bool ok)> onDone);
    void applyModel(std::unique_ptr<Mesh> mesh, const QString& path);
    void applyScene(std::shared_ptr<gltf::GltfScene> scene, const QString& path,
                    const QStringList& warnings, double loadMilliseconds);
    void toggleEditor();
    void shutdownPlugins();

    ViewerContext m_ctx;
    QTreeView* m_treeView = nullptr;
    QFileSystemModel* m_fileModel = nullptr;
    std::unique_ptr<Mesh> m_mesh;
    std::shared_ptr<gltf::GltfScene> m_scene;

    std::unique_ptr<ImGuiLayer> m_imgui;    // ImGui 粘合层（在视口销毁前先关闭）
    std::unique_ptr<SceneEditor> m_editor;  // 编辑器窗口与编辑状态
    QAction* m_editorAction = nullptr;

    std::vector<PluginInterface*> m_plugins;
    PluginManager m_pluginManager;   // 声明在 m_plugins 之后，析构时先卸载 DLL
    bool m_pluginsShutdown = false;
    quint64 m_loadSerial = 0;
};
