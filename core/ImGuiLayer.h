#pragma once

#include <QString>

#include "viewer_core_global.h"

// ImGui 集成层：负责上下文生命周期、字体、Qt 事件转发与 OpenGL3 后端绘制。
// 渲染在 QOpenGLWidget 内部完成，无需额外的平台窗口后端。
class VIEWER_CORE_EXPORT ImGuiLayer
{
public:
    ImGuiLayer();
    ~ImGuiLayer();

    bool initialize(float devicePixelRatio);
    void shutdown();
    bool isInitialized() const { return m_initialized; }

    void beginFrame(int logicalWidth, int logicalHeight, float devicePixelRatio, float deltaSeconds);
    void endFrame();

    void onMouseMove(float x, float y);
    void onMouseButton(int qtButton, bool down, float x, float y);
    void onWheel(float deltaX, float deltaY, float x, float y);
    void onKey(int qtKey, bool down);
    void onText(const QString& text);
    void onFocus(bool focused);
    void onMouseLeave();

    bool wantsMouse() const;
    bool wantsKeyboard() const;

private:
    bool m_initialized = false;
    float m_dpr = 1.0f;
};
