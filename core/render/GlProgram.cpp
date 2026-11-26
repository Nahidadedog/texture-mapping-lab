#include "GlProgram.h"

#include <QDebug>
#include <QOpenGLShaderProgram>

namespace GlProgram {

std::unique_ptr<QOpenGLShaderProgram> create(const char* vertexSource, const char* fragmentSource)
{
    auto program = std::make_unique<QOpenGLShaderProgram>();
    if (!program->addShaderFromSourceCode(QOpenGLShader::Vertex, vertexSource)) {
        qWarning().noquote() << QStringLiteral("顶点着色器编译失败:\n%1").arg(program->log());
        return nullptr;
    }
    if (!program->addShaderFromSourceCode(QOpenGLShader::Fragment, fragmentSource)) {
        qWarning().noquote() << QStringLiteral("片元着色器编译失败:\n%1").arg(program->log());
        return nullptr;
    }
    if (!program->link()) {
        qWarning().noquote() << QStringLiteral("着色器链接失败:\n%1").arg(program->log());
        return nullptr;
    }
    return program;
}

} // namespace GlProgram
