#include "GltfLoader.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUrl>
#include <QVector2D>

#include "Scene.h"

#define CGLTF_IMPLEMENTATION
#include "cgltf.h"

namespace {

QString fromUtf8(const char* text)
{
    return text ? QString::fromUtf8(text) : QString();
}

TextureUtils::Filter toFilter(cgltf_filter_type type)
{
    switch (type) {
    case cgltf_filter_type_nearest: return TextureUtils::Filter::Nearest;
    case cgltf_filter_type_linear: return TextureUtils::Filter::Linear;
    case cgltf_filter_type_nearest_mipmap_nearest: return TextureUtils::Filter::NearestMipmapNearest;
    case cgltf_filter_type_linear_mipmap_nearest: return TextureUtils::Filter::LinearMipmapNearest;
    case cgltf_filter_type_nearest_mipmap_linear: return TextureUtils::Filter::NearestMipmapLinear;
    case cgltf_filter_type_linear_mipmap_linear: return TextureUtils::Filter::LinearMipmapLinear;
    default: return TextureUtils::Filter::LinearMipmapLinear;
    }
}

QImage decodeDataUri(const QString& uri)
{
    const int comma = uri.indexOf(QLatin1Char(','));
    if (comma < 0 || !uri.startsWith(QLatin1String("data:")) || !uri.contains(QLatin1String(";base64")))
        return QImage();
    return QImage::fromData(QByteArray::fromBase64(uri.mid(comma + 1).toLatin1()));
}

QImage decodeImage(const cgltf_image* image, const QDir& baseDir)
{
    if (!image)
        return QImage();
    if (image->buffer_view && image->buffer_view->buffer->data) {
        const unsigned char* data = static_cast<const unsigned char*>(image->buffer_view->buffer->data)
                                    + image->buffer_view->offset;
        return QImage::fromData(data, static_cast<int>(image->buffer_view->size));
    }
    if (image->uri) {
        const QString uri = QString::fromUtf8(image->uri);
        if (uri.startsWith(QLatin1String("data:")))
            return decodeDataUri(uri);
        const QString decoded = QUrl::fromPercentEncoding(uri.toUtf8());
        return QImage(baseDir.absoluteFilePath(decoded));
    }
    return QImage();
}

QImage decodeTextureImage(const cgltf_texture* texture, const QDir& baseDir)
{
    if (!texture)
        return QImage();
    const cgltf_image* image = texture->has_webp ? texture->webp_image : texture->image;
    if (!image)
        image = texture->image;
    if (!image && texture->has_basisu)
        image = texture->basisu_image; // KTX2 无法用 QImage 解码，交给调用方兜底
    return decodeImage(image, baseDir);
}

bool readFloats(const cgltf_accessor* accessor, int components, std::vector<float>* out)
{
    if (!accessor)
        return false;
    out->resize(static_cast<size_t>(accessor->count) * static_cast<size_t>(components));
    for (cgltf_size i = 0; i < accessor->count; ++i) {
        if (!cgltf_accessor_read_float(accessor, i,
                                       out->data() + i * static_cast<size_t>(components),
                                       static_cast<cgltf_size>(components)))
            return false;
    }
    return true;
}

void computeVertexNormals(std::vector<float>* vertices, const std::vector<unsigned int>& indices)
{
    constexpr int stride = SceneMesh::kFloatsPerVertex;
    std::vector<QVector3D> normals(vertices->size() / stride, QVector3D());
    for (size_t i = 0; i + 2 < indices.size(); i += 3) {
        const size_t ia = indices[i], ib = indices[i + 1], ic = indices[i + 2];
        const QVector3D a(vertices->at(ia * stride), vertices->at(ia * stride + 1), vertices->at(ia * stride + 2));
        const QVector3D b(vertices->at(ib * stride), vertices->at(ib * stride + 1), vertices->at(ib * stride + 2));
        const QVector3D c(vertices->at(ic * stride), vertices->at(ic * stride + 1), vertices->at(ic * stride + 2));
        const QVector3D n = QVector3D::crossProduct(b - a, c - a); // 面积加权
        normals[ia] += n;
        normals[ib] += n;
        normals[ic] += n;
    }
    for (size_t v = 0; v < normals.size(); ++v) {
        QVector3D n = normals[v];
        n.normalize();
        if (n.isNull())
            n = QVector3D(0.0f, 1.0f, 0.0f);
        (*vertices)[v * stride + 3] = n.x();
        (*vertices)[v * stride + 4] = n.y();
        (*vertices)[v * stride + 5] = n.z();
    }
}

// 为法线贴图准备切线空间：按三角形 UV 梯度累积，再做 Gram-Schmidt 正交化
void generateTangents(std::vector<float>* vertices, const std::vector<unsigned int>& indices)
{
    constexpr int stride = SceneMesh::kFloatsPerVertex;
    const size_t vertexCount = vertices->size() / stride;
    std::vector<QVector3D> tanAccum(vertexCount, QVector3D());
    std::vector<QVector3D> bitAccum(vertexCount, QVector3D());

    for (size_t i = 0; i + 2 < indices.size(); i += 3) {
        const size_t ia = indices[i], ib = indices[i + 1], ic = indices[i + 2];
        auto pos = [&](size_t v) {
            return QVector3D(vertices->at(v * stride), vertices->at(v * stride + 1), vertices->at(v * stride + 2));
        };
        auto uv = [&](size_t v) {
            return QVector2D(vertices->at(v * stride + 6), vertices->at(v * stride + 7));
        };
        const QVector3D edge1 = pos(ib) - pos(ia);
        const QVector3D edge2 = pos(ic) - pos(ia);
        const QVector2D duv1 = uv(ib) - uv(ia);
        const QVector2D duv2 = uv(ic) - uv(ia);
        const float det = duv1.x() * duv2.y() - duv2.x() * duv1.y();
        if (std::abs(det) < 1e-12f)
            continue;
        const float r = 1.0f / det;
        const QVector3D tangent = (edge1 * duv2.y() - edge2 * duv1.y()) * r;
        const QVector3D bitangent = (edge2 * duv1.x() - edge1 * duv2.x()) * r;
        for (size_t v : {ia, ib, ic}) {
            tanAccum[v] += tangent;
            bitAccum[v] += bitangent;
        }
    }

    for (size_t v = 0; v < vertexCount; ++v) {
        const QVector3D n(vertices->at(v * stride + 3), vertices->at(v * stride + 4), vertices->at(v * stride + 5));
        QVector3D t = tanAccum[v] - n * QVector3D::dotProduct(n, tanAccum[v]);
        if (t.lengthSquared() < 1e-12f) {
            // 退化 UV：任选一条与法线正交的方向，至少保证 TBN 可用
            t = QVector3D::crossProduct(n, std::abs(n.y()) < 0.9f ? QVector3D(0, 1, 0) : QVector3D(1, 0, 0));
        }
        t.normalize();
        const float w = QVector3D::dotProduct(QVector3D::crossProduct(n, t), bitAccum[v]) < 0.0f ? -1.0f : 1.0f;
        (*vertices)[v * stride + 8] = t.x();
        (*vertices)[v * stride + 9] = t.y();
        (*vertices)[v * stride + 10] = t.z();
        (*vertices)[v * stride + 11] = w;
    }
}

void decomposeMatrix(const cgltf_float m[16], QVector3D* translation, QQuaternion* rotation, QVector3D* scale)
{
    const QMatrix4x4 matrix(m); // cgltf 与 Qt 均为列主序
    *translation = matrix.column(3).toVector3D();
    QVector3D c0 = matrix.column(0).toVector3D();
    QVector3D c1 = matrix.column(1).toVector3D();
    QVector3D c2 = matrix.column(2).toVector3D();
    *scale = QVector3D(c0.length(), c1.length(), c2.length());
    if (c0.lengthSquared() > 1e-12f) c0 /= c0.length();
    if (c1.lengthSquared() > 1e-12f) c1 /= c1.length();
    if (c2.lengthSquared() > 1e-12f) c2 /= c2.length();
    QMatrix3x3 rot;
    for (int row = 0; row < 3; ++row) {
        rot(row, 0) = c0[row];
        rot(row, 1) = c1[row];
        rot(row, 2) = c2[row];
    }
    *rotation = QQuaternion::fromRotationMatrix(rot).normalized();
}

int nodeIndex(const cgltf_data* data, const cgltf_node* node)
{
    if (!node)
        return -1;
    return static_cast<int>(node - data->nodes);
}

int textureIndexOf(const cgltf_data* data, const cgltf_texture* texture)
{
    if (!texture)
        return -1;
    return static_cast<int>(texture - data->textures);
}

bool loadPrimitive(const cgltf_data* data, const cgltf_primitive* primitive,
                   int materialIndex, const QString& meshName, SceneMesh* out)
{
    if (primitive->type != cgltf_primitive_type_triangles) {
        qWarning().noquote() << QStringLiteral("跳过非三角形图元（仅支持 TRIANGLES）: %1").arg(meshName);
        return false;
    }

    const cgltf_accessor* positionAccessor = nullptr;
    const cgltf_accessor* normalAccessor = nullptr;
    const cgltf_accessor* uvAccessor = nullptr;
    const cgltf_accessor* tangentAccessor = nullptr;
    for (cgltf_size i = 0; i < primitive->attributes_count; ++i) {
        const cgltf_attribute& attribute = primitive->attributes[i];
        switch (attribute.type) {
        case cgltf_attribute_type_position: positionAccessor = attribute.data; break;
        case cgltf_attribute_type_normal: normalAccessor = attribute.data; break;
        case cgltf_attribute_type_texcoord:
            if (attribute.index == 0) uvAccessor = attribute.data;
            break;
        case cgltf_attribute_type_tangent: tangentAccessor = attribute.data; break;
        default: break;
        }
    }
    if (!positionAccessor) {
        qWarning().noquote() << QStringLiteral("图元缺少 POSITION 属性: %1").arg(meshName);
        return false;
    }

    std::vector<float> positions;
    if (!readFloats(positionAccessor, 3, &positions))
        return false;
    const size_t vertexCount = positions.size() / 3;
    if (vertexCount == 0)
        return false;

    std::vector<float> normals, uvs, tangents;
    readFloats(normalAccessor, 3, &normals);
    readFloats(uvAccessor, 2, &uvs);
    readFloats(tangentAccessor, 4, &tangents);

    out->name = meshName;
    out->material = materialIndex;
    out->vertices.assign(vertexCount * SceneMesh::kFloatsPerVertex, 0.0f);
    for (size_t v = 0; v < vertexCount; ++v) {
        float* dst = out->vertices.data() + v * SceneMesh::kFloatsPerVertex;
        dst[0] = positions[v * 3];
        dst[1] = positions[v * 3 + 1];
        dst[2] = positions[v * 3 + 2];
        dst[11] = 1.0f; // 切线 w 默认 1
    }
    const bool hasNormals = normals.size() == vertexCount * 3;
    if (hasNormals) {
        for (size_t v = 0; v < vertexCount; ++v) {
            float* dst = out->vertices.data() + v * SceneMesh::kFloatsPerVertex;
            dst[3] = normals[v * 3];
            dst[4] = normals[v * 3 + 1];
            dst[5] = normals[v * 3 + 2];
        }
    }
    if (uvs.size() == vertexCount * 2) {
        for (size_t v = 0; v < vertexCount; ++v) {
            float* dst = out->vertices.data() + v * SceneMesh::kFloatsPerVertex;
            dst[6] = uvs[v * 2];
            dst[7] = uvs[v * 2 + 1];
        }
    }
    const bool hasTangents = tangents.size() == vertexCount * 4;
    if (hasTangents) {
        for (size_t v = 0; v < vertexCount; ++v) {
            float* dst = out->vertices.data() + v * SceneMesh::kFloatsPerVertex;
            dst[8] = tangents[v * 4];
            dst[9] = tangents[v * 4 + 1];
            dst[10] = tangents[v * 4 + 2];
            dst[11] = tangents[v * 4 + 3];
        }
    }

    out->indices.clear();
    if (primitive->indices) {
        out->indices.resize(primitive->indices->count);
        for (cgltf_size i = 0; i < primitive->indices->count; ++i)
            out->indices[i] = static_cast<unsigned int>(cgltf_accessor_read_index(primitive->indices, i));
    } else {
        out->indices.resize(vertexCount);
        for (size_t i = 0; i < vertexCount; ++i)
            out->indices[i] = static_cast<unsigned int>(i);
    }

    if (!hasNormals)
        computeVertexNormals(&out->vertices, out->indices);
    if (!hasTangents)
        generateTangents(&out->vertices, out->indices);

    QVector3D minP(std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
    QVector3D maxP(-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max());
    for (size_t v = 0; v < vertexCount; ++v) {
        const float* p = out->vertices.data() + v * SceneMesh::kFloatsPerVertex;
        minP.setX(std::min(minP.x(), p[0]));
        minP.setY(std::min(minP.y(), p[1]));
        minP.setZ(std::min(minP.z(), p[2]));
        maxP.setX(std::max(maxP.x(), p[0]));
        maxP.setY(std::max(maxP.y(), p[1]));
        maxP.setZ(std::max(maxP.z(), p[2]));
    }
    out->aabbMin = minP;
    out->aabbMax = maxP;
    return true;
}

} // namespace

bool GltfLoader::load(const QString& path, Scene* scene, QString* errorMessage)
{
    scene->sourcePath = path;
    const QFileInfo fileInfo(path);
    const QDir baseDir = fileInfo.absoluteDir();
    const QString baseName = fileInfo.completeBaseName();

    cgltf_options options = {};
    cgltf_data* data = nullptr;
    const QByteArray nativePath = QFile::encodeName(path);
    cgltf_result result = cgltf_parse_file(&options, nativePath.constData(), &data);
    if (result != cgltf_result_success) {
        if (errorMessage)
            *errorMessage = QStringLiteral("glTF 解析失败（错误码 %1）").arg(static_cast<int>(result));
        return false;
    }
    const QByteArray nativeDir = QFile::encodeName(baseDir.absolutePath());
    result = cgltf_load_buffers(&options, data, nativeDir.constData());
    if (result != cgltf_result_success) {
        if (errorMessage)
            *errorMessage = QStringLiteral("glTF 缓冲区加载失败（错误码 %1）").arg(static_cast<int>(result));
        cgltf_free(data);
        return false;
    }

    scene->name = data->scene ? fromUtf8(data->scene->name) : QString();
    if (scene->name.isEmpty())
        scene->name = baseName;

    // 纹理：1:1 对应 glTF textures 数组，材质里直接用索引
    scene->textures.resize(data->textures_count);
    for (cgltf_size i = 0; i < data->textures_count; ++i) {
        const cgltf_texture& texture = data->textures[i];
        SceneTexture& target = scene->textures[i];
        target.image = decodeTextureImage(&texture, baseDir);
        const QImage& img = target.image;
        target.source = img.isNull()
                            ? QStringLiteral("无法解码")
                            : QStringLiteral("%1x%2").arg(img.width()).arg(img.height());
        const cgltf_sampler* sampler = texture.sampler;
        if (sampler) {
            target.minFilter = toFilter(sampler->min_filter);
            target.magLinear = sampler->mag_filter != cgltf_filter_type_nearest;
            target.wrapRepeatS = sampler->wrap_s != cgltf_wrap_mode_clamp_to_edge
                                 && sampler->wrap_s != cgltf_wrap_mode_mirrored_repeat;
            target.wrapRepeatT = sampler->wrap_t != cgltf_wrap_mode_clamp_to_edge
                                 && sampler->wrap_t != cgltf_wrap_mode_mirrored_repeat;
        }
        if (img.isNull())
            qWarning().noquote() << QStringLiteral("纹理 %1 解码失败: %2").arg(i).arg(fromUtf8(texture.name));
    }

    // 材质
    scene->materials.reserve(data->materials_count + 1);
    for (cgltf_size i = 0; i < data->materials_count; ++i) {
        const cgltf_material& source = data->materials[i];
        SceneMaterial material;
        material.name = fromUtf8(source.name);
        if (material.name.isEmpty())
            material.name = QStringLiteral("材质 %1").arg(i);
        const cgltf_pbr_metallic_roughness& pbr = source.pbr_metallic_roughness;
        material.baseColorFactor = QVector4D(pbr.base_color_factor[0], pbr.base_color_factor[1],
                                             pbr.base_color_factor[2], pbr.base_color_factor[3]);
        material.metallicFactor = pbr.metallic_factor;
        material.roughnessFactor = pbr.roughness_factor;
        material.emissiveFactor = QVector3D(source.emissive_factor[0], source.emissive_factor[1],
                                            source.emissive_factor[2]);
        if (source.has_emissive_strength)
            material.emissiveStrength = source.emissive_strength.emissive_strength;
        material.normalScale = source.normal_texture.scale != 0.0f ? source.normal_texture.scale : 1.0f;
        material.occlusionStrength = source.occlusion_texture.scale != 0.0f ? source.occlusion_texture.scale : 1.0f;
        material.alphaMask = source.alpha_mode == cgltf_alpha_mode_mask;
        material.alphaBlend = source.alpha_mode == cgltf_alpha_mode_blend;
        material.alphaCutoff = source.alpha_cutoff;
        material.doubleSided = source.double_sided != 0;
        material.baseColorTex = textureIndexOf(data, pbr.base_color_texture.texture);
        material.metallicRoughnessTex = textureIndexOf(data, pbr.metallic_roughness_texture.texture);
        material.normalTex = textureIndexOf(data, source.normal_texture.texture);
        material.occlusionTex = textureIndexOf(data, source.occlusion_texture.texture);
        material.emissiveTex = textureIndexOf(data, source.emissive_texture.texture);
        scene->materials.push_back(material);
    }
    const int defaultMaterial = static_cast<int>(scene->materials.size());
    {
        SceneMaterial fallback;
        fallback.name = QStringLiteral("默认材质");
        fallback.metallicFactor = 0.0f;
        fallback.roughnessFactor = 0.8f;
        scene->materials.push_back(fallback);
    }

    // 节点与网格
    scene->nodes.resize(data->nodes_count);
    for (cgltf_size i = 0; i < data->nodes_count; ++i) {
        const cgltf_node& source = data->nodes[i];
        SceneNode& node = scene->nodes[i];
        node.name = fromUtf8(source.name);
        if (node.name.isEmpty())
            node.name = QStringLiteral("节点 %1").arg(i);
        node.parent = nodeIndex(data, source.parent);
        if (source.has_matrix) {
            decomposeMatrix(source.matrix, &node.translation, &node.rotation, &node.scale);
        } else {
            if (source.has_translation)
                node.translation = QVector3D(source.translation[0], source.translation[1], source.translation[2]);
            if (source.has_rotation)
                node.rotation = QQuaternion(source.rotation[3], source.rotation[0],
                                            source.rotation[1], source.rotation[2]).normalized();
            if (source.has_scale)
                node.scale = QVector3D(source.scale[0], source.scale[1], source.scale[2]);
        }
        for (cgltf_size c = 0; c < source.children_count; ++c) {
            const int child = nodeIndex(data, source.children[c]);
            if (child >= 0) {
                node.children.push_back(child);
                scene->nodes[static_cast<size_t>(child)].parent = static_cast<int>(i);
            }
        }

        if (source.mesh) {
            const size_t meshBase = static_cast<size_t>(source.mesh - data->meshes);
            for (cgltf_size p = 0; p < source.mesh->primitives_count; ++p) {
                const cgltf_primitive& primitive = source.mesh->primitives[p];
                const int materialIndex = primitive.material
                                              ? static_cast<int>(primitive.material - data->materials)
                                              : defaultMaterial;
                const QString meshName = QStringLiteral("%1%2")
                                             .arg(fromUtf8(source.mesh->name).isEmpty()
                                                      ? QStringLiteral("网格_%1").arg(meshBase)
                                                      : fromUtf8(source.mesh->name))
                                             .arg(source.mesh->primitives_count > 1
                                                      ? QStringLiteral("_%1").arg(p)
                                                      : QString());
                SceneMesh mesh;
                if (loadPrimitive(data, &primitive, materialIndex, meshName, &mesh)) {
                    node.meshes.push_back(static_cast<int>(scene->meshes.size()));
                    scene->meshes.push_back(std::move(mesh));
                }
            }
        }
    }

    // 根节点：优先使用默认场景的节点列表
    scene->roots.clear();
    if (data->scene && data->scene->nodes_count > 0) {
        for (cgltf_size i = 0; i < data->scene->nodes_count; ++i) {
            const int index = nodeIndex(data, data->scene->nodes[i]);
            if (index >= 0)
                scene->roots.push_back(index);
        }
    } else {
        for (size_t i = 0; i < scene->nodes.size(); ++i)
            if (scene->nodes[i].parent < 0)
                scene->roots.push_back(static_cast<int>(i));
    }

    scene->updateWorldTransforms();

    // KHR_lights_punctual：灯光挂在节点上，使用节点世界变换求位置/朝向
    for (cgltf_size i = 0; i < data->nodes_count; ++i) {
        const cgltf_node& source = data->nodes[i];
        if (!source.light)
            continue;
        SceneLight light;
        light.name = fromUtf8(source.light->name);
        if (light.name.isEmpty())
            light.name = QStringLiteral("灯光 %1").arg(i);
        switch (source.light->type) {
        case cgltf_light_type_directional: light.type = SceneLight::Directional; break;
        case cgltf_light_type_spot: light.type = SceneLight::Spot; break;
        case cgltf_light_type_point:
        default: light.type = SceneLight::Point; break;
        }
        light.color = QVector3D(source.light->color[0], source.light->color[1], source.light->color[2]);
        light.intensity = source.light->intensity;
        light.range = source.light->range;
        const QMatrix4x4& world = scene->nodes[i].world;
        light.position = world.map(QVector3D(0.0f, 0.0f, 0.0f));
        light.direction = world.mapVector(QVector3D(0.0f, 0.0f, -1.0f)).normalized();
        scene->lights.push_back(light);
    }

    scene->computeBounds();

    qInfo().noquote() << QStringLiteral("glTF 场景已加载: %1（节点 %2，网格 %3，材质 %4，灯光 %5）")
                             .arg(path)
                             .arg(scene->nodes.size())
                             .arg(scene->meshes.size())
                             .arg(scene->materials.size())
                             .arg(scene->lights.size());

    cgltf_free(data);
    return true;
}
