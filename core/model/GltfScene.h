#pragma once

#include <QImage>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QString>
#include <QStringList>
#include <QVector3D>

#include <memory>
#include <vector>

#include "viewer_core_global.h"

// glTF 2.0 场景数据（纯数据层：不依赖 OpenGL，整份解析可以放在工作线程）。
//
// 支持：
//   - .gltf（JSON + 外部 .bin / data URI）与 .glb（二进制容器，BIN 分块 + 内嵌图片）
//   - 节点层级，matrix 或 TRS 变换（matrix 会被分解成 TRS，便于编辑器修改）
//   - PBR metallic-roughness 材质：基础色 / 金属度粗糙度 / 法线 / 自发光 / 遮蔽贴图
//   - 稀疏访问器（sparse accessor）
//
// 不支持（解析时写入 warnings 并跳过，不影响其余内容）：
//   蒙皮与动画、Draco / KTX2 压缩、点 / 线 / 三角带图元、相机与灯光类扩展、顶点色。
namespace gltf {

enum class AlphaMode { Opaque, Mask, Blend };

// 一个绘制单元：所有顶点属性已去交错展开成 float 数组
struct Primitive {
    std::vector<float> positions;        // 每顶点 3 个
    std::vector<float> normals;          // 每顶点 3 个，模型没给时为空（渲染层按面计算）
    std::vector<float> texCoords;        // 每顶点 2 个，没有时为空
    std::vector<unsigned int> indices;   // 为空表示非索引绘制
    int vertexCount = 0;
    int material = -1;
    QVector3D min;                       // 局部坐标包围盒
    QVector3D max;
};

struct Material {
    QString name;
    float baseColorFactor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    int baseColorTexture = -1;
    float metallicFactor = 1.0f;
    float roughnessFactor = 1.0f;
    int metallicRoughnessTexture = -1;
    int normalTexture = -1;
    float normalScale = 1.0f;
    int emissiveTexture = -1;
    float emissiveFactor[3] = {0.0f, 0.0f, 0.0f};
    int occlusionTexture = -1;
    bool doubleSided = false;
    AlphaMode alphaMode = AlphaMode::Opaque;
    float alphaCutoff = 0.5f;
};

struct Sampler {
    // 取值直接使用 glTF 规范里的常量；0 表示"未指定"（按线性处理）
    int magFilter = 0;
    int minFilter = 0;
    int wrapS = 10497;   // REPEAT
    int wrapT = 10497;
};

struct Image {
    QString name;        // 来源（文件名或 bufferView 序号），仅用于界面显示
    QImage image;
};

struct Texture {
    int source = -1;     // images 下标
    int sampler = -1;
};

struct Mesh {
    QString name;
    std::vector<Primitive> primitives;
};

struct Node {
    QString name;
    int mesh = -1;
    int parent = -1;
    std::vector<int> children;
    QVector3D translation{0.0f, 0.0f, 0.0f};
    QQuaternion rotation = QQuaternion();   // 单位四元数
    QVector3D scale{1.0f, 1.0f, 1.0f};
    bool visible = true;

    QMatrix4x4 localMatrix() const;
};

class VIEWER_CORE_EXPORT GltfScene
{
public:
    // 解析 glTF / GLB。失败返回 nullptr 并把原因写进 error；
    // 非致命问题（不支持的扩展、解码失败的贴图等）写进 warnings。
    static std::shared_ptr<GltfScene> load(const QString& path, QString* error = nullptr,
                                           QStringList* warnings = nullptr);

    const QString& name() const { return m_name; }
    const QString& sourcePath() const { return m_sourcePath; }
    const QStringList& warnings() const { return m_warnings; }

    std::vector<Node>& nodes() { return m_nodes; }
    const std::vector<Node>& nodes() const { return m_nodes; }
    std::vector<Mesh>& meshes() { return m_meshes; }
    const std::vector<Mesh>& meshes() const { return m_meshes; }
    std::vector<Material>& materials() { return m_materials; }
    const std::vector<Material>& materials() const { return m_materials; }
    const std::vector<Texture>& textures() const { return m_textures; }
    const std::vector<Sampler>& samplers() const { return m_samplers; }
    const std::vector<Image>& images() const { return m_images; }
    const std::vector<int>& roots() const { return m_roots; }

    // 任意节点的 TRS / 可见性被改过后调用一次，下一帧重新计算世界矩阵与包围盒
    void notifyTransformsChanged() { m_worldDirty = true; }
    void recomputeIfDirty() const;

    const QMatrix4x4& worldMatrix(int nodeIndex) const;

    // 整个场景（可见节点）的世界坐标 AABB 与包围球
    QVector3D sceneMin() const;
    QVector3D sceneMax() const;
    QVector3D center() const;
    float boundingRadius() const;

    // 某节点及其子树的包围球（编辑器"聚焦选中物体"用）
    void subtreeBounds(int nodeIndex, QVector3D* min, QVector3D* max) const;

    int totalTriangles() const;
    int totalVertices() const;

private:
    void computeWorldMatrices() const;
    void computeBounds() const;

    QString m_name;
    QString m_sourcePath;
    QStringList m_warnings;

    std::vector<Node> m_nodes;
    std::vector<Mesh> m_meshes;
    std::vector<Material> m_materials;
    std::vector<Texture> m_textures;
    std::vector<Sampler> m_samplers;
    std::vector<Image> m_images;
    std::vector<int> m_roots;

    mutable std::vector<QMatrix4x4> m_world;
    mutable bool m_worldDirty = true;
    mutable QVector3D m_min;
    mutable QVector3D m_max;
    mutable bool m_boundsValid = false;
};

} // namespace gltf
