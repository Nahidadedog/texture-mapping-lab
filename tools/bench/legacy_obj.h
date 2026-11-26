#pragma once

#include <QString>
#include <QVector3D>

#include <vector>

// 基线解析器：原样拷贝自重构前的 core/Mesh.cpp（master 分支），只改了类名、
// 去掉导出宏。只用于 tools/bench 里的新旧对比，不参与程序本身。
class LegacyMesh
{
public:
    LegacyMesh() = default;

    bool loadFromObj(const QString& path, QString* errorMessage = nullptr);

    const std::vector<float>& positions() const { return m_positions; }
    const std::vector<float>& normals()   const { return m_normals; }
    const std::vector<float>& texCoords() const { return m_texCoords; }
    const std::vector<unsigned int>& indices() const { return m_indices; }

    int vertexCount() const { return static_cast<int>(m_positions.size() / 3); }
    int triangleCount() const { return static_cast<int>(m_indices.size() / 3); }

    QVector3D center() const { return m_center; }
    float boundingRadius() const { return m_radius; }

private:
    void computeNormals();
    void generateCylindricalTexCoords();
    void computeBounds();

    std::vector<float> m_positions;
    std::vector<float> m_normals;
    std::vector<float> m_texCoords;
    std::vector<unsigned int> m_indices;
    QVector3D m_center{0.0f, 0.0f, 0.0f};
    float m_radius = 1.0f;
};
