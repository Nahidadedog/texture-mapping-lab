#include "GlMesh.h"

#include <QOpenGLFunctions_3_3_Core>

#include <cstdint>

GlMesh::~GlMesh()
{
    destroy();
}

void GlMesh::uploadCustom(QOpenGLFunctions_3_3_Core* gl, const float* vertices, int vertexCount,
                          const std::vector<Attribute>& attributes,
                          const unsigned int* indices, int indexCount)
{
    destroy();
    if (vertexCount <= 0 || !vertices || attributes.empty())
        return;
    m_vertexCount = vertexCount;

    m_vao.create();
    m_vao.bind();

    // 所有属性共用同一个交错缓冲
    const int stride = attributes.front().strideBytes;
    m_vbo[0].create();
    m_vbo[0].bind();
    m_vbo[0].allocate(vertices, vertexCount * stride);
    for (const Attribute& attribute : attributes)
        attach(gl, attribute.location, attribute.components, attribute.strideBytes, attribute.offsetBytes);

    if (indices && indexCount > 0) {
        m_ibo.create();
        m_ibo.bind();
        m_ibo.allocate(indices, indexCount * int(sizeof(unsigned int)));
        m_indexCount = indexCount;
    }
    m_vao.release();
}

void GlMesh::upload(QOpenGLFunctions_3_3_Core* gl, const float* positions, const float* normals,
                    const float* uvs, const unsigned int* indices, int indexCount, int vertexCount)
{
    destroy();
    if (vertexCount <= 0 || !positions)
        return;
    m_vertexCount = vertexCount;

    m_vao.create();
    m_vao.bind();

    auto uploadBuffer = [&](int unit, const float* data, int components) {
        if (!data)
            return;
        QOpenGLBuffer& buffer = m_vbo[unit];
        buffer.create();
        buffer.bind();
        buffer.allocate(data, vertexCount * components * int(sizeof(float)));
        attach(gl, unit, components, 0, 0);
    };
    uploadBuffer(0, positions, 3);
    uploadBuffer(1, normals, 3);
    uploadBuffer(2, uvs, 2);

    if (indices && indexCount > 0) {
        m_ibo.create();
        m_ibo.bind();
        m_ibo.allocate(indices, indexCount * int(sizeof(unsigned int)));
        m_indexCount = indexCount;
    }
    m_vao.release();
}

void GlMesh::uploadInterleaved(QOpenGLFunctions_3_3_Core* gl, const float* vertices, int vertexCount,
                               const unsigned int* indices, int indexCount)
{
    constexpr int stride = 8 * int(sizeof(float));
    uploadCustom(gl, vertices, vertexCount,
                 {{0, 3, stride, 0},
                  {1, 3, stride, 3 * int(sizeof(float))},
                  {2, 2, stride, 6 * int(sizeof(float))}},
                 indices, indexCount);
}

void GlMesh::uploadPositions(QOpenGLFunctions_3_3_Core* gl, const float* positions, int vertexCount)
{
    constexpr int stride = 3 * int(sizeof(float));
    uploadCustom(gl, positions, vertexCount, {{0, 3, stride, 0}});
}

void GlMesh::attach(QOpenGLFunctions_3_3_Core* gl, int unit, int components, int strideBytes, int offsetBytes)
{
    gl->glEnableVertexAttribArray(unit);
    gl->glVertexAttribPointer(unit, components, GL_FLOAT, GL_FALSE, strideBytes,
                              reinterpret_cast<void*>(static_cast<std::intptr_t>(offsetBytes)));
}

void GlMesh::bind()
{
    m_vao.bind();
}

void GlMesh::release(QOpenGLFunctions_3_3_Core* gl) const
{
    gl->glBindVertexArray(0);
}

void GlMesh::draw(QOpenGLFunctions_3_3_Core* gl, unsigned int mode) const
{
    if (m_indexCount > 0)
        gl->glDrawElements(mode, m_indexCount, GL_UNSIGNED_INT, nullptr);
    else if (m_vertexCount > 0)
        gl->glDrawArrays(mode, 0, m_vertexCount);
}

void GlMesh::drawRange(QOpenGLFunctions_3_3_Core* gl, unsigned int mode, int offsetIndices, int indexCount) const
{
    if (indexCount <= 0 || offsetIndices < 0 || offsetIndices + indexCount > m_indexCount)
        return;
    gl->glDrawElements(mode, indexCount, GL_UNSIGNED_INT,
                       reinterpret_cast<void*>(static_cast<std::size_t>(offsetIndices) * sizeof(unsigned int)));
}

void GlMesh::destroy()
{
    if (m_ibo.isCreated())
        m_ibo.destroy();
    for (QOpenGLBuffer& buffer : m_vbo) {
        if (buffer.isCreated())
            buffer.destroy();
    }
    if (m_vao.isCreated())
        m_vao.destroy();
    m_indexCount = 0;
    m_vertexCount = 0;
}
