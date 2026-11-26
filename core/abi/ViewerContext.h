#pragma once

#include <QString>
#include <functional>

#include "viewer_core_global.h"

class QMainWindow;
class QPlainTextEdit;
class QBoxLayout;
class QWidget;
class GLViewport;
class Mesh;

namespace gltf {
class GltfScene;
} // namespace gltf

// 内核与插件共享的上下文（插件 ABI 的一部分）。
//
// 设计原则：
//  1. 插件只能通过这里暴露的“能力”影响内核，不能直接改主窗口布局；
//  2. 插件之间互不知晓（这里没有插件列表），需要协作时通过 GLViewport 的公共状态；
//  3. 耗时操作（模型解析、图片解码、立方体贴图烘焙）一律异步，插件拿到的回调
//     一定在 GUI 线程执行，可以直接操作界面。
class VIEWER_CORE_EXPORT ViewerContext
{
public:
    // ---------- 只读状态 ----------
    QMainWindow*    mainWindow = nullptr;   // 仅用于添加菜单栏/工具栏等顶层装饰
    GLViewport*     viewport = nullptr;     // OpenGL 渲染后端
    QPlainTextEdit* infoDisplay = nullptr;  // 底部信息栏
    QString         currentModelPath;
    Mesh*           currentMesh = nullptr;  // OBJ：由主窗口持有，插件只读；加载 glTF 时为 nullptr
    gltf::GltfScene* currentScene = nullptr;// glTF：由主窗口持有，插件只读；加载 OBJ 时为 nullptr

    // ---------- 插件可调用的能力 ----------
    void appendInfo(const QString& text);

    // 异步加载模型（按后缀分派 .obj / .gltf / .glb）：立即返回；解析在工作线程完成，
    // 结果在 GUI 线程回调。返回值只表示“请求已受理”，真正的错误通过信息栏和回调报告。
    bool loadModel(const QString& path, std::function<void(bool ok)> onDone = nullptr);

    // 把面板挂到右侧扩展区，所有权转移给内核。
    // 面板声明纵向 Expanding 时占用剩余高度，否则按自身高度紧凑堆叠。
    void addPanel(QWidget* panel);

    static QString dataPath(const QString& relative); // <exe 目录>/data/<relative>

    // ---------- 内核装配用（插件不要调用） ----------
    void setModelLoader(std::function<bool(const QString&, std::function<void(bool)>)> loader);
    void setPanelHost(QBoxLayout* layout);

private:
    std::function<bool(const QString&, std::function<void(bool)>)> m_modelLoader;
    QBoxLayout* m_panelHost = nullptr;
};
