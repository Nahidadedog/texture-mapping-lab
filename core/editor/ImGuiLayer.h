#pragma once

#include <QElapsedTimer>
#include <QObject>

#include <functional>

class GLViewport;
class QEvent;
class QKeyEvent;
class QMouseEvent;
class QObject;
class QWheelEvent;

// Dear ImGui 与 Qt/OpenGL 的粘合层。
//
// 职责：
//   1. 生命周期：视口 initializeGL 后创建 ImGui 上下文 / 字体 / GL 后端对象，
//      视口析构前（上下文仍 current）释放它们
//   2. 输入：在视口上装事件过滤器，把 Qt 的鼠标 / 滚轮 / 键盘事件翻译给 ImGui；
//      当 ImGui 需要鼠标或键盘时吞掉事件，不让相机的拖拽逻辑误触发
//   3. 帧循环：每帧 paintGL 末尾 NewFrame -> drawCallback -> Render，
//      并请求下一帧（编辑器有曲线 / 动画，需要连续渲染）
//
// 编辑器本身的窗口代码不在这里，见 SceneEditor。
class ImGuiLayer : public QObject
{
    Q_OBJECT

public:
    explicit ImGuiLayer(GLViewport* viewport);
    ~ImGuiLayer() override;

    void setEnabled(bool enabled);
    bool isEnabled() const { return m_enabled; }
    bool isReady() const { return m_initialized; }
    // 正在往输入框里打字：外层不应再处理快捷键
    bool wantsTextInput() const;

    // 在 NewFrame 与 Render 之间被调用（画编辑器窗口）
    void setDrawCallback(std::function<void()> callback) { m_draw = std::move(callback); }
    // 在 Render 之后被调用：放文件对话框等会进入嵌套事件循环的操作
    void setPostDrawCallback(std::function<void()> callback) { m_postDraw = std::move(callback); }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void onGlInitialized();
    void onOverlayPaint();
    void onGlAboutToDestroy();

    void forwardMouseButton(QMouseEvent* event, bool pressed);
    void forwardKey(QKeyEvent* event, bool pressed);

    GLViewport* m_viewport;
    std::function<void()> m_draw;
    std::function<void()> m_postDraw;
    QElapsedTimer m_clock;
    bool m_enabled = true;
    bool m_initialized = false;
    bool m_pressInOverlay = false;   // 按下发生在编辑器窗口上：对应的释放也一并吞掉
};
