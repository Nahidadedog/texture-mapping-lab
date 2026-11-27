#pragma once

#include <vector>

#include <QMatrix4x4>
#include <QString>
#include <QVector3D>
#include <QVector4D>

#include "viewer_core_global.h"

class QOpenGLFunctions_3_3_Core;
class Mesh;

// PBR 材质（glTF 2.0 金属度-粗糙度工作流）。
// 纹理 id 由 RenderScene 持有并在 clear() 时统一释放。
struct VIEWER_CORE_EXPORT PbrMaterial
{
    QString   name;
    QVector3D baseColorFactor{1.0f, 1.0f, 1.0f};
    float     metallicFactor  = 1.0f;   // glTF 规范默认值
    float     roughnessFactor = 1.0f;
    QVector3D emissiveFactor{0.0f, 0.0f, 0.0f};
    float     normalScale     = 1.0f;
    float     occlusionStrength = 1.0f;
    float     alphaCutoff     = 0.5f;
    int       alphaMode       = 0;      // 0=OPAQUE 1=MASK 2=BLEND
    bool      doubleSided     = false;

    unsigned int baseColorTex        = 0;  // sRGB
    unsigned int metallicRoughnessTex = 0; // 线性：G=roughness B=metallic
    unsigned int normalTex           = 0;  // 线性
    unsigned int occlusionTex        = 0;  // 线性：R
    unsigned int emissiveTex         = 0;  // sRGB
};

// 图元：交错顶点 pos3 + normal3 + uv2 + tangent4（12 float）。
// 无切线时 tangent 置零，着色器用屏幕空间导数重建 TBN。
struct VIEWER_CORE_EXPORT ScenePrimitive
{
    std::vector<float>        vertices;
    std::vector<unsigned int> indices;
    int  materialIndex = 0;
    bool hasUV         = false;
    bool hasTangents   = false;

    unsigned int vao = 0, vbo = 0, ebo = 0;
    int indexCount = 0;

    static constexpr int kStrideFloats = 12;
};

// 场景节点：TRS 局部变换 + 子节点索引（父子关系用下标表达，避免指针失效）。
struct VIEWER_CORE_EXPORT SceneNode
{
    QString   name;
    int       parent = -1;
    std::vector<int> children;
    std::vector<int> primitives;
    QVector3D translation{0.0f, 0.0f, 0.0f};
    QVector4D rotation{0.0f, 0.0f, 0.0f, 1.0f}; // xyzw
    QVector3D scale{1.0f, 1.0f, 1.0f};
    bool      visible = true;

    QMatrix4x4 localMatrix() const;
};

// 渲染场景：glTF 加载结果 / OBJ 包装 / 内置演示场景的统一数据模型。
// GPU 资源生命周期：upload() 创建，clear(gl) 释放（必须在 GL 上下文内调用）。
class VIEWER_CORE_EXPORT RenderScene
{
public:
    RenderScene() = default;
    ~RenderScene() = default;
    RenderScene(const RenderScene&) = delete;
    RenderScene& operator=(const RenderScene&) = delete;
    // 仅在 GPU 上传前允许移动（fromMesh 按值返回）；上传后移动会导致资源双重释放
    RenderScene(RenderScene&&) = default;
    RenderScene& operator=(RenderScene&&) = default;

    std::vector<SceneNode>      nodes;
    std::vector<int>            roots;      // 默认场景的根节点下标
    std::vector<PbrMaterial>    materials;
    std::vector<ScenePrimitive> primitives;
    std::vector<unsigned int>   ownedTextures;

    QVector3D boundsCenter{0.0f, 0.0f, 0.0f};
    float     boundsRadius = 1.0f;
    int       vertexCount   = 0;
    int       triangleCount = 0;
    QString   sourcePath;
    QString   displayName;

    bool empty() const { return primitives.empty(); }
    bool uploaded() const { return m_uploaded; }

    // 上传全部图元到 GPU（重复调用先释放旧资源）
    bool upload(QOpenGLFunctions_3_3_Core* gl, QString* error = nullptr);
    // 释放 GPU 资源并清空 CPU 数据
    void clear(QOpenGLFunctions_3_3_Core* gl);

    // 按层级计算全部节点的世界矩阵（下标与 nodes 对齐）
    void computeWorldTransforms(std::vector<QMatrix4x4>& out) const;
    void computeBounds();

    // 旧 OBJ 网格包装成单节点场景（供实验模型在编辑器中查看）
    static RenderScene fromMesh(const Mesh& mesh, const QString& name);

private:
    void computeNodeBounds(const std::vector<QMatrix4x4>& world);
    bool m_uploaded = false;
};