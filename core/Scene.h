#pragma once

#include <vector>

#include <QImage>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QString>
#include <QVector3D>
#include <QVector4D>

#include "TextureUtils.h"
#include "viewer_core_global.h"

// glTF 场景的 CPU 端数据（节点层次 + 网格 + PBR 材质 + 纹理 + 灯光）。
// OBJ 仍走旧的单网格 Phong 路径，glTF 走这里的多节点 PBR 路径。
struct VIEWER_CORE_EXPORT SceneTexture
{
    QImage image;
    QString source; // 文件路径或 "嵌入图像" 描述
    TextureUtils::Filter minFilter = TextureUtils::Filter::LinearMipmapLinear;
    bool magLinear = true;
    bool wrapRepeatS = true;
    bool wrapRepeatT = true;
};

struct VIEWER_CORE_EXPORT SceneMaterial
{
    QString name;
    QVector4D baseColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
    float metallicFactor = 1.0f;
    float roughnessFactor = 1.0f;
    QVector3D emissiveFactor{0.0f, 0.0f, 0.0f};
    float emissiveStrength = 1.0f;
    float normalScale = 1.0f;
    float occlusionStrength = 1.0f;
    float alphaCutoff = 0.5f;
    bool alphaMask = false;
    bool alphaBlend = false;
    bool doubleSided = false;
    int baseColorTex = -1;
    int metallicRoughnessTex = -1;
    int normalTex = -1;
    int occlusionTex = -1;
    int emissiveTex = -1;
};

struct VIEWER_CORE_EXPORT SceneMesh
{
    static constexpr int kFloatsPerVertex = 12; // pos3 normal3 uv2 tangent4

    QString name;
    int material = -1;
    std::vector<float> vertices;
    std::vector<unsigned int> indices;
    QVector3D aabbMin{-1.0f, -1.0f, -1.0f};
    QVector3D aabbMax{1.0f, 1.0f, 1.0f};

    int vertexCount() const { return static_cast<int>(vertices.size() / kFloatsPerVertex); }
    int triangleCount() const { return static_cast<int>(indices.size() / 3); }
};

struct VIEWER_CORE_EXPORT SceneNode
{
    QString name;
    std::vector<int> meshes;
    int parent = -1;
    std::vector<int> children;

    QVector3D translation;
    QQuaternion rotation;
    QVector3D scale{1.0f, 1.0f, 1.0f};
    bool visible = true;

    QMatrix4x4 world;
};

struct VIEWER_CORE_EXPORT SceneLight
{
    enum Type { Directional = 0, Point = 1, Spot = 2 };

    QString name;
    Type type = Point;
    QVector3D color{1.0f, 1.0f, 1.0f};
    float intensity = 1.0f;
    QVector3D position;
    QVector3D direction{0.0f, -1.0f, 0.0f};
    float range = 0.0f;
};

class VIEWER_CORE_EXPORT Scene
{
public:
    QString sourcePath;
    QString name;

    std::vector<SceneTexture> textures;
    std::vector<SceneMaterial> materials;
    std::vector<SceneMesh> meshes;
    std::vector<SceneNode> nodes;
    std::vector<int> roots;
    std::vector<SceneLight> lights;

    void updateWorldTransforms();
    void computeBounds();

    QVector3D boundsMin{-1.0f, -1.0f, -1.0f};
    QVector3D boundsMax{1.0f, 1.0f, 1.0f};

    QVector3D center() const { return (boundsMin + boundsMax) * 0.5f; }
    float radius() const;
    int triangleCount() const;
    int vertexCount() const;

    bool nodeVisibleInHierarchy(int node) const;
    bool nodeActive(int node) const; // 是否属于默认场景的可达节点
    QVector3D nodeWorldCenter(int node) const;
    float nodeWorldRadius(int node) const;

private:
    void updateWorldTransformRecursive(int node, const QMatrix4x4& parentMatrix);
    void markActiveRecursive(int node);

    std::vector<char> m_activeNodes;
};
