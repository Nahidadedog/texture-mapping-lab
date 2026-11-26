#pragma once

#include <memory>

#include "viewer_core_global.h"

class QOpenGLShaderProgram;

// 着色器程序工厂。
// 原来两个场景控件各写了一份 makeProgram()，而且丢弃了 link() 的返回值：
// 着色器写错时只会得到黑屏，没有任何日志。这里统一入口并打印编译/链接日志。
namespace GlProgram {

VIEWER_CORE_EXPORT std::unique_ptr<QOpenGLShaderProgram> create(const char* vertexSource,
                                                                const char* fragmentSource);

} // namespace GlProgram
