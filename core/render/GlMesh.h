#pragma once

#include <QOpenGLBuffer>
#include <QOpenGLVertexArrayObject>

#include <vector>

#include "viewer_core_global.h"

class QOpenGLFunctions_3_3_Core;

// GPU 网格资源：VAO + VBO + IBO，RAII 管理。
// GLViewport（OBJ 模型）和 EnvMapWidget（球/立方体/天空盒）共用，
// 避免"每个场景各写一套上传/绑定/绘制"的重复代码。
class VIEWER_CORE_EXPORT GlMesh
{
public:
    // 顶点属性描述：位置/法线/UV 都用它表达
    struct Attribute {
        int location;
        int components;
        int strideBytes;
        int offsetBytes;
    };

    GlMesh() = default;
    ~GlMesh();

    GlMesh(const GlMesh&) = delete;
    GlMesh& operator=(const GlMesh&) = delete;

    // 通用入口：一个交错顶点缓冲 + 可选索引缓冲
    void uploadCustom(QOpenGLFunctions_3_3_Core* gl, const float* vertices, int vertexCount,
                      const std::vector<Attribute>& attributes,
                      const unsigned int* indices = nullptr, int indexCount = 0);

    // 位置 / 法线 / UV 分开存放（OBJ 网格）。传 nullptr 表示该属性缺失，
    // 对应顶点属性保持禁用，着色器读到的是常量 (0,0,0,1)。
    void upload(QOpenGLFunctions_3_3_Core* gl, const float* positions, const float* normals,
                const float* uvs, const unsigned int* indices, int indexCount, int vertexCount);

    // 位置(3) + 法线(3) + UV(2) 交错存放（程序生成的几何体），stride = 8 float
    void uploadInterleaved(QOpenGLFunctions_3_3_Core* gl, const float* vertices, int vertexCount,
                           const unsigned int* indices, int indexCount);

    // 只有位置(3)（天空盒），stride = 3 float
    void uploadPositions(QOpenGLFunctions_3_3_Core* gl, const float* positions, int vertexCount);

    void bind();
    void release(QOpenGLFunctions_3_3_Core* gl) const;
    void draw(QOpenGLFunctions_3_3_Core* gl, unsigned int mode) const;
    // 有索引缓冲走 glDrawElements，没有（天空盒、坐标轴）走 glDrawArrays
    // 只绘制索引缓冲里的一段（多个网格合批时使用）
    void drawRange(QOpenGLFunctions_3_3_Core* gl, unsigned int mode, int offsetIndices, int indexCount) const;
    void destroy();

    bool isValid() const { return m_vao.isCreated(); }
    int indexCount() const { return m_indexCount; }

private:
    void attach(QOpenGLFunctions_3_3_Core* gl, int unit, int components, int strideBytes, int offsetBytes);

    QOpenGLVertexArrayObject m_vao;
    QOpenGLBuffer m_vbo[3];
    QOpenGLBuffer m_ibo{QOpenGLBuffer::IndexBuffer};
    int m_indexCount = 0;
    int m_vertexCount = 0; // 无索引缓冲时用 glDrawArrays 绘制这么多个顶点
};
