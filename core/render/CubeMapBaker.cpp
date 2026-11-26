#include "CubeMapBaker.h"

#include <QDebug>
#include <QOpenGLFunctions_3_3_Core>
#include <QOpenGLShaderProgram>

#include "GlProgram.h"

namespace {

// 无顶点缓冲的全屏三角形：用 gl_VertexID 生成三个顶点
const char* kBakeVert = R"GLSL(
#version 330 core
out vec2 vNdc;
void main()
{
    vec2 p = vec2((gl_VertexID == 1) ? 3.0 : -1.0,
                  (gl_VertexID == 2) ? 3.0 : -1.0);
    vNdc = p;
    gl_Position = vec4(p, 0.0, 1.0);
}
)GLSL";

// 与 CPU 版 equirectToCubeFaces 完全相同的 (面, a, b) -> 方向映射
const char* kBakeFrag = R"GLSL(
#version 330 core
in vec2 vNdc;
uniform sampler2D uPano;
uniform int uFace;
out vec4 fragColor;
const float PI = 3.14159265358979;
void main()
{
    float a = vNdc.x;
    float b = vNdc.y;   // FBO 的 t=0 在底部，与 CPU 版 QImage 的行方向相反，
                        // 但立方体贴图 t=0 本来就对应"上"，所以这里直接用 b = NDC.y
    vec3 dir;
    if (uFace == 0)      dir = vec3( 1.0, -b, -a); // +X
    else if (uFace == 1) dir = vec3(-1.0, -b,  a); // -X
    else if (uFace == 2) dir = vec3( a,  1.0,  b); // +Y
    else if (uFace == 3) dir = vec3( a, -1.0, -b); // -Y
    else if (uFace == 4) dir = vec3( a, -b,  1.0); // +Z
    else                 dir = vec3(-a, -b, -1.0); // -Z
    dir = normalize(dir);

    float lon = atan(dir.x, -dir.z);              // [-π, π]
    float lat = asin(clamp(dir.y, -1.0, 1.0));    // [-π/2, π/2]
    vec2 uv = vec2(0.5 + lon / (2.0 * PI), 0.5 - lat / PI);
    fragColor = texture(uPano, uv);
}
)GLSL";

} // namespace

unsigned int CubeMapBaker::bake(QOpenGLFunctions_3_3_Core* gl, const QImage& panorama, int faceSize)
{
    if (panorama.isNull() || faceSize <= 0)
        return 0;

    // 保存会被修改的 GL 状态：QOpenGLWidget 在 paintGL 里绑着自己的 FBO，
    // 烘焙完必须原样还回去，否则后续绘制会画到错误的缓冲上。
    GLint previousFramebuffer = 0;
    GLint previousViewport[4] = {0, 0, 0, 0};
    GLint previousActiveTexture = 0;
    GLint previousProgram = 0;
    gl->glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    gl->glGetIntegerv(GL_VIEWPORT, previousViewport);
    gl->glGetIntegerv(GL_ACTIVE_TEXTURE, &previousActiveTexture);
    gl->glGetIntegerv(GL_CURRENT_PROGRAM, &previousProgram);
    const GLboolean previousDepthTest = gl->glIsEnabled(GL_DEPTH_TEST);

    // 1) 全景图上传为 2D 纹理；水平方向 REPEAT 消除经度 0/360 的接缝
    const QImage src = panorama.convertToFormat(QImage::Format_RGBA8888);
    GLuint panoramaTexture = 0;
    gl->glGenTextures(1, &panoramaTexture);
    gl->glBindTexture(GL_TEXTURE_2D, panoramaTexture);
    gl->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, src.width(), src.height(), 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, src.constBits());
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    // 2) 立方体贴图：先只分配 6 个面的存储
    GLuint cubeTexture = 0;
    gl->glGenTextures(1, &cubeTexture);
    gl->glBindTexture(GL_TEXTURE_CUBE_MAP, cubeTexture);
    for (int face = 0; face < 6; ++face) {
        gl->glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA8,
                         faceSize, faceSize, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }

    // 3) FBO 逐面渲染
    GLuint framebuffer = 0;
    GLuint vao = 0;
    auto program = GlProgram::create(kBakeVert, kBakeFrag);
    bool complete = false;

    if (program) {
        gl->glGenFramebuffers(1, &framebuffer);
        gl->glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        gl->glGenVertexArrays(1, &vao);
        gl->glBindVertexArray(vao);

        program->bind();
        program->setUniformValue("uPano", 0);
        gl->glActiveTexture(GL_TEXTURE0);
        gl->glBindTexture(GL_TEXTURE_2D, panoramaTexture);
        gl->glDisable(GL_DEPTH_TEST);
        gl->glViewport(0, 0, faceSize, faceSize);

        complete = true;
        for (int face = 0; face < 6 && complete; ++face) {
            gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                       GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, cubeTexture, 0);
            if (gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                qWarning() << "CubeMapBaker: 面绑定的 FBO 不完整，退回 CPU 路径";
                complete = false;
                break;
            }
            program->setUniformValue("uFace", face);
            gl->glDrawArrays(GL_TRIANGLES, 0, 3);
        }

        program->release();
    }

    if (complete) {
        gl->glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
        gl->glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        gl->glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl->glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl->glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl->glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
        gl->glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS); // 消除面与面之间的接缝
    }

    // 4) 清理临时对象
    if (vao)
        gl->glDeleteVertexArrays(1, &vao);
    if (framebuffer)
        gl->glDeleteFramebuffers(1, &framebuffer);
    program.reset();
    gl->glDeleteTextures(1, &panoramaTexture);
    if (!complete) {
        gl->glDeleteTextures(1, &cubeTexture);
        cubeTexture = 0;
    }
    gl->glBindTexture(GL_TEXTURE_CUBE_MAP, 0);

    // 5) 恢复 GL 状态
    gl->glBindFramebuffer(GL_FRAMEBUFFER, GLuint(previousFramebuffer));
    gl->glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
    gl->glActiveTexture(GLenum(previousActiveTexture));
    gl->glUseProgram(GLuint(previousProgram));
    if (previousDepthTest)
        gl->glEnable(GL_DEPTH_TEST);
    else
        gl->glDisable(GL_DEPTH_TEST);

    return cubeTexture;
}
