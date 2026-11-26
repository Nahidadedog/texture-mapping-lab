#include "Skybox.h"

#include <QOpenGLFunctions_3_3_Core>
#include <QOpenGLShaderProgram>
#include <QVector4D>

#include "GlProgram.h"

Skybox::Skybox() = default;

Skybox::~Skybox() = default;

namespace {

// 去掉平移的视图矩阵让天空盒始终包围相机；xyww 使深度恒为 1（最远处）
const char* kSkyVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
uniform mat4 uProj;
uniform mat4 uViewRot;
out vec3 vDir;
void main()
{
    vDir = aPos;
    vec4 p = uProj * uViewRot * vec4(aPos, 1.0);
    gl_Position = p.xyww;
}
)GLSL";

const char* kSkyFrag = R"GLSL(
#version 330 core
in vec3 vDir;
uniform samplerCube uEnv;
out vec4 fragColor;
void main() { fragColor = vec4(texture(uEnv, vDir).rgb, 1.0); }
)GLSL";

// 单位立方体 36 个顶点
constexpr float kSkyCube[] = {
    -1,  1, -1,  -1, -1, -1,   1, -1, -1,   1, -1, -1,   1,  1, -1,  -1,  1, -1,
    -1, -1,  1,  -1, -1, -1,  -1,  1, -1,  -1,  1, -1,  -1,  1,  1,  -1, -1,  1,
     1, -1, -1,   1, -1,  1,   1,  1,  1,   1,  1,  1,   1,  1, -1,   1, -1, -1,
    -1, -1,  1,  -1,  1,  1,   1,  1,  1,   1,  1,  1,   1, -1,  1,  -1, -1,  1,
    -1,  1, -1,   1,  1, -1,   1,  1,  1,   1,  1,  1,  -1,  1,  1,  -1,  1, -1,
    -1, -1, -1,  -1, -1,  1,   1, -1, -1,   1, -1, -1,  -1, -1,  1,   1, -1,  1,
};

} // namespace

bool Skybox::initialize(QOpenGLFunctions_3_3_Core* gl)
{
    m_program = GlProgram::create(kSkyVert, kSkyFrag);
    if (!m_program)
        return false;
    m_cube.uploadPositions(gl, kSkyCube, 36);
    return true;
}

void Skybox::destroy()
{
    m_cube.destroy();
    m_program.reset();
}

void Skybox::draw(QOpenGLFunctions_3_3_Core* gl, const QMatrix4x4& proj, const QMatrix4x4& view,
                  unsigned int cubeTexture)
{
    if (!m_program || !cubeTexture)
        return;

    QMatrix4x4 viewRot = view;
    viewRot.setColumn(3, QVector4D(0, 0, 0, 1)); // 去掉平移，只保留旋转

    gl->glDepthFunc(GL_LEQUAL); // 深度恒为 1.0，需要 <= 才能通过深度测试
    m_program->bind();
    m_program->setUniformValue("uProj", proj);
    m_program->setUniformValue("uViewRot", viewRot);
    m_program->setUniformValue("uEnv", 0);
    gl->glActiveTexture(GL_TEXTURE0);
    gl->glBindTexture(GL_TEXTURE_CUBE_MAP, cubeTexture);
    m_cube.bind();
    m_cube.draw(gl, GL_TRIANGLES);
    m_cube.release(gl);
    gl->glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    m_program->release();
    gl->glDepthFunc(GL_LESS);
}
