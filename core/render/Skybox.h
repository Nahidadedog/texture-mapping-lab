#pragma once

#include <QMatrix4x4>

#include <memory>

#include "GlMesh.h"
#include "viewer_core_global.h"

class QOpenGLFunctions_3_3_Core;
class QOpenGLShaderProgram;

// 天空盒：一个单位立方体 + "去掉平移"的视图矩阵。
// GLViewport（主视口）和 EnvMapWidget（任务2演示）共用同一份实现，
// 之前这两个类各有一套几乎相同的着色器与绘制代码。
class VIEWER_CORE_EXPORT Skybox
{
public:
    // 构造/析构都放在 .cpp：头文件里 QOpenGLShaderProgram 只是前置声明，
    // 而 MSVC 会为默认构造函数的异常清理路径实例化成员析构，导致"删除不完整类型"。
    Skybox();
    ~Skybox();

    // 创建着色器与立方体（需要当前 GL 上下文）
    bool initialize(QOpenGLFunctions_3_3_Core* gl);
    void destroy();

    // 天空盒最后画：深度恒为 1，只填充模型没有覆盖的像素，节省片元计算
    void draw(QOpenGLFunctions_3_3_Core* gl, const QMatrix4x4& proj, const QMatrix4x4& view,
              unsigned int cubeTexture);

private:
    std::unique_ptr<QOpenGLShaderProgram> m_program;
    GlMesh m_cube;
};
