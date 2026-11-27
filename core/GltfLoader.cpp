#include "GltfLoader.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QMatrix3x3>
#include <QOpenGLFunctions_3_3_Core>
#include <QQuaternion>
#include <QUrl>
#include <QVector2D>
#include <QVector3D>

#include <cmath>
#include <cstring>

#include "RenderScene.h"

#define CGLTF_IMPLEMENTATION
#include "cgltf.h"

namespace {

QString toQString(const char* s) { return s ? QString::fromUtf8(s) : QString(); }

const char* resultName(cgltf_result r)
{
    switch (r) {
    case cgltf_result_success: return "成功";
    case cgltf_result_data_too_short: return "数据不完整";
    case cgltf_result_unknown_format: return "未知格式";
    case cgltf_result_invalid_json: return "JSON 解析失败";
    case cgltf_result_invalid_gltf: return "glTF 结构非法";
    case cgltf_result_invalid_options: return "选项非法";
    case cgltf_result_file_not_found: return "文件不存在";
    case cgltf_result_io_error: return "IO 错误";
    case cgltf_result_out_of_memory: return "内存不足";
    case cgltf_result_legacy_gltf: return "glTF 1.0 旧格式（仅支持 2.0）";
    default: return "未知错误";
    }
}

struct PrimBuild
{
    ScenePrimitive prim;
    bool hasNormal = false;
};

// 解析单个三角形图元：交错 pos3+nrm3+uv2+tan4
bool buildPrimitive(const cgltf_primitive& cp, PrimBuild& build)
{
    if (cp.type != cgltf_primitive_type_triangles)
        return false;

    const cgltf_accessor* posAcc = nullptr;
    const cgltf_accessor* nrmAcc = nullptr;
    const cgltf_accessor* uvAcc  = nullptr;
    const cgltf_accessor* tanAcc = nullptr;
    for (cgltf_size a = 0; a < cp.attributes_count; ++a) {
        const cgltf_attribute& attr = cp.attributes[a];
        if (attr.index != 0)
            continue; // 仅取第 0 套 UV/切线
        switch (attr.type) {
        case cgltf_attribute_type_position: posAcc = attr.data; break;
        case cgltf_attribute_type_normal:   nrmAcc = attr.data; break;
        case cgltf_attribute_type_texcoord: uvAcc  = attr.data; break;
        case cgltf_attribute_type_tangent:  tanAcc = attr.data; break;
        default: break;
        }
    }
    if (!posAcc || posAcc->count == 0)
        return false;

    const cgltf_size count = posAcc->count;
    build.prim.hasUV       = uvAcc  && uvAcc->count  == count;
    build.prim.hasTangents = tanAcc && tanAcc->count == count;
    build.hasNormal        = nrmAcc && nrmAcc->count == count;
    build.prim.vertices.resize(static_cast<size_t>(count) * ScenePrimitive::kStrideFloats);

    for (cgltf_size i = 0; i < count; ++i) {
        float* dst = build.prim.vertices.data() + static_cast<size_t>(i) * ScenePrimitive::kStrideFloats;
        cgltf_accessor_read_float(posAcc, i, dst, 3);
        if (build.hasNormal) {
            cgltf_accessor_read_float(nrmAcc, i, dst + 3, 3);
        } else {
            dst[3] = 0.0f; dst[4] = 1.0f; dst[5] = 0.0f;
        }
        if (build.prim.hasUV) {
            cgltf_accessor_read_float(uvAcc, i, dst + 6, 2);
        } else {
            dst[6] = 0.0f; dst[7] = 0.0f;
        }
        if (build.prim.hasTangents) {
            cgltf_accessor_read_float(tanAcc, i, dst + 8, 4);
        } else {
            dst[8] = dst[9] = dst[10] = dst[11] = 0.0f;
        }
    }

    if (cp.indices) {
        build.prim.indices.resize(static_cast<size_t>(cp.indices->count));
        for (cgltf_size i = 0; i < cp.indices->count; ++i)
            build.prim.indices[i] = static_cast<unsigned int>(cgltf_accessor_read_index(cp.indices, i));
    } else {
        build.prim.indices.resize(static_cast<size_t>(count));
        for (cgltf_size i = 0; i < count; ++i)
            build.prim.indices[i] = static_cast<unsigned int>(i);
    }
    return build.prim.indices.size() >= 3;
}

// 面积加权累积法线（与 core/Mesh.cpp 的 OBJ 兜底策略一致）
void computeNormals(PrimBuild& b)
{
    const int stride = ScenePrimitive::kStrideFloats;
    std::vector<float>& v = b.prim.vertices;
    const size_t count = v.size() / stride;
    for (size_t i = 0; i < count; ++i) {
        v[i * stride + 3] = 0.0f;
        v[i * stride + 4] = 0.0f;
        v[i * stride + 5] = 0.0f;
    }
    const auto pos = [&v, stride](unsigned int idx) {
        return QVector3D(v[idx * stride], v[idx * stride + 1], v[idx * stride + 2]);
    };
    for (size_t t = 0; t + 2 < b.prim.indices.size(); t += 3) {
        const unsigned int i0 = b.prim.indices[t], i1 = b.prim.indices[t + 1], i2 = b.prim.indices[t + 2];
        const QVector3D n = QVector3D::crossProduct(pos(i1) - pos(i0), pos(i2) - pos(i0));
        for (unsigned int idx : {i0, i1, i2}) {
            v[idx * stride + 3] += n.x();
            v[idx * stride + 4] += n.y();
            v[idx * stride + 5] += n.z();
        }
    }
    for (size_t i = 0; i < count; ++i) {
        QVector3D n(v[i * stride + 3], v[i * stride + 4], v[i * stride + 5]);
        if (n.lengthSquared() < 1e-12f)
            n = QVector3D(0.0f, 1.0f, 0.0f);
        else
            n.normalize();
        v[i * stride + 3] = n.x();
        v[i * stride + 4] = n.y();
        v[i * stride + 5] = n.z();
    }
    b.hasNormal = true;
}

// Lengyel 切线：按 UV 梯度累积，Gram-Schmidt 正交化，w 存手性
void computeTangents(PrimBuild& b)
{
    if (!b.prim.hasUV || !b.hasNormal)
        return;
    const int stride = ScenePrimitive::kStrideFloats;
    std::vector<float>& v = b.prim.vertices;
    const size_t count = v.size() / stride;
    std::vector<QVector3D> tan(count), bit(count);

    const auto pos = [&v, stride](unsigned int idx) {
        return QVector3D(v[idx * stride], v[idx * stride + 1], v[idx * stride + 2]);
    };
    const auto uv = [&v, stride](unsigned int idx) {
        return QVector2D(v[idx * stride + 6], v[idx * stride + 7]);
    };
    for (size_t t = 0; t + 2 < b.prim.indices.size(); t += 3) {
        const unsigned int i0 = b.prim.indices[t], i1 = b.prim.indices[t + 1], i2 = b.prim.indices[t + 2];
        const QVector3D e1 = pos(i1) - pos(i0);
        const QVector3D e2 = pos(i2) - pos(i0);
        const QVector2D duv1 = uv(i1) - uv(i0);
        const QVector2D duv2 = uv(i2) - uv(i0);
        const float denom = duv1.x() * duv2.y() - duv2.x() * duv1.y();
        if (std::fabs(denom) < 1e-12f)
            continue;
        const float r = 1.0f / denom;
        const QVector3D s = (e1 * duv2.y() - e2 * duv1.y()) * r;
        const QVector3D bt = (e2 * duv1.x() - e1 * duv2.x()) * r;
        for (unsigned int idx : {i0, i1, i2}) {
            tan[idx] += s;
            bit[idx] += bt;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        const QVector3D n(v[i * stride + 3], v[i * stride + 4], v[i * stride + 5]);
        QVector3D t = tan[i] - n * QVector3D::dotProduct(n, tan[i]);
        if (t.lengthSquared() < 1e-12f)
            t = (qAbs(n.y()) < 0.999f) ? QVector3D::crossProduct(QVector3D(0.0f, 1.0f, 0.0f), n)
                                       : QVector3D(1.0f, 0.0f, 0.0f);
        t.normalize();
        const float w = (QVector3D::dotProduct(QVector3D::crossProduct(n, t), bit[i]) < 0.0f) ? -1.0f : 1.0f;
        v[i * stride + 8]  = t.x();
        v[i * stride + 9]  = t.y();
        v[i * stride + 10] = t.z();
        v[i * stride + 11] = w;
    }
    b.prim.hasTangents = true;
}

QImage decodeImage(const cgltf_image* img, const QString& baseDir)
{
    QImage image;
    if (img->uri) {
        const QString uri = QString::fromUtf8(img->uri);
        if (uri.startsWith(QLatin1String("data:"))) {
            const int comma = uri.indexOf(QLatin1Char(','));
            if (comma > 0) {
                const QByteArray bytes = QByteArray::fromBase64(uri.mid(comma + 1).toLatin1());
                image.loadFromData(bytes);
            }
        } else {
            const QString decoded = QUrl::fromPercentEncoding(uri.toUtf8());
            image.load(QDir(baseDir).filePath(decoded));
        }
    } else if (img->buffer_view && img->buffer_view->buffer && img->buffer_view->buffer->data) {
        const cgltf_buffer_view* bv = img->buffer_view;
        const auto* data = static_cast<const unsigned char*>(bv->buffer->data) + bv->offset;
        image.loadFromData(data, static_cast<int>(bv->size));
    }
    return image;
}

unsigned int makeTexture(QOpenGLFunctions_3_3_Core* gl, const QImage& img, bool srgb)
{
    // glTF 纹理原点在左上，OpenGL 采样原点在左下：上传前翻转 V
    const QImage rgba = img.convertToFormat(QImage::Format_RGBA8888).mirrored(false, true);
    GLuint tex = 0;
    gl->glGenTextures(1, &tex);
    gl->glBindTexture(GL_TEXTURE_2D, tex);
    gl->glTexImage2D(GL_TEXTURE_2D, 0, srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8,
                     rgba.width(), rgba.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.constBits());
    gl->glGenerateMipmap(GL_TEXTURE_2D);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    return tex;
}

// 材质/纹理转换缓存：cgltf 数组连续，用指针差做下标
struct MaterialConverter
{
    const cgltf_data* data = nullptr;
    QString baseDir;
    QOpenGLFunctions_3_3_Core* gl = nullptr;
    RenderScene* scene = nullptr;
    std::vector<unsigned int> texCache;
    std::vector<int> matCache;
    int defaultMat = -1;
    QStringList warnings;

    unsigned int texture(const cgltf_texture* tex, bool srgb)
    {
        if (!tex || !tex->image)
            return 0;
        const size_t idx = static_cast<size_t>(tex - data->textures);
        if (idx < texCache.size() && texCache[idx])
            return texCache[idx];
        const QImage img = decodeImage(tex->image, baseDir);
        if (img.isNull()) {
            warnings << QStringLiteral("纹理 %1 解码失败").arg(toQString(tex->image->uri));
            return 0;
        }
        const unsigned int id = makeTexture(gl, img, srgb);
        scene->ownedTextures.push_back(id);
        if (idx < texCache.size())
            texCache[idx] = id;
        return id;
    }

    int material(const cgltf_material* cm)
    {
        if (!cm) {
            if (defaultMat < 0) {
                PbrMaterial m;
                m.name = QStringLiteral("默认材质");
                m.baseColorFactor = QVector3D(0.8f, 0.8f, 0.8f);
                m.metallicFactor = 0.0f;
                m.roughnessFactor = 0.9f;
                defaultMat = static_cast<int>(scene->materials.size());
                scene->materials.push_back(m);
            }
            return defaultMat;
        }
        const size_t idx = static_cast<size_t>(cm - data->materials);
        if (idx < matCache.size() && matCache[idx] >= 0)
            return matCache[idx];

        PbrMaterial m;
        m.name = toQString(cm->name);
        if (cm->has_pbr_metallic_roughness) {
            const cgltf_pbr_metallic_roughness& pbr = cm->pbr_metallic_roughness;
            m.baseColorFactor = QVector3D(pbr.base_color_factor[0], pbr.base_color_factor[1], pbr.base_color_factor[2]);
            m.metallicFactor  = pbr.metallic_factor;
            m.roughnessFactor = pbr.roughness_factor;
            m.baseColorTex        = texture(pbr.base_color_texture.texture, true);
            m.metallicRoughnessTex = texture(pbr.metallic_roughness_texture.texture, false);
        }
        m.emissiveFactor = QVector3D(cm->emissive_factor[0], cm->emissive_factor[1], cm->emissive_factor[2]);
        m.emissiveTex = texture(cm->emissive_texture.texture, true);
        if (cm->normal_texture.texture) {
            m.normalTex   = texture(cm->normal_texture.texture, false);
            m.normalScale = cm->normal_texture.scale;
        }
        if (cm->occlusion_texture.texture) {
            m.occlusionTex      = texture(cm->occlusion_texture.texture, false);
            m.occlusionStrength = cm->occlusion_texture.scale;
        }
        m.alphaCutoff = cm->alpha_cutoff;
        m.alphaMode   = static_cast<int>(cm->alpha_mode); // opaque=0 mask=1 blend=2
        m.doubleSided = cm->double_sided != 0;

        const int out = static_cast<int>(scene->materials.size());
        scene->materials.push_back(m);
        if (idx < matCache.size())
            matCache[idx] = out;
        return out;
    }
};

void decomposeMatrix(const float* m16, SceneNode& n)
{
    // glTF 矩阵为列主序；QMatrix4x4(const float*) 按行主序解释，需显式转置
    float rm[16];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            rm[r * 4 + c] = m16[c * 4 + r];
    const QMatrix4x4 m(rm);
    n.translation = m.column(3).toVector3D();
    n.scale = QVector3D(m.column(0).toVector3D().length(),
                        m.column(1).toVector3D().length(),
                        m.column(2).toVector3D().length());
    QMatrix3x3 rot;
    for (int c = 0; c < 3; ++c) {
        const QVector3D col = m.column(c).toVector3D().normalized();
        rot(0, c) = col.x();
        rot(1, c) = col.y();
        rot(2, c) = col.z();
    }
    const QQuaternion q = QQuaternion::fromRotationMatrix(rot);
    n.rotation = QVector4D(q.x(), q.y(), q.z(), q.scalar());
}

} // namespace

namespace GltfLoader {

bool load(const QString& path, RenderScene& scene, QOpenGLFunctions_3_3_Core* gl, QString* error)
{
    const auto fail = [error](const QString& msg) {
        if (error) *error = msg;
        return false;
    };
    if (!gl)
        return fail(QStringLiteral("需要当前 OpenGL 上下文"));

    cgltf_options options{};
    cgltf_data* data = nullptr;
    const QByteArray nativePath = QFile::encodeName(path);
    cgltf_result result = cgltf_parse_file(&options, nativePath.constData(), &data);
    if (result != cgltf_result_success)
        return fail(QStringLiteral("解析失败：%1").arg(QString::fromUtf8(resultName(result))));
    result = cgltf_load_buffers(&options, data, nativePath.constData());
    if (result != cgltf_result_success) {
        cgltf_free(data);
        return fail(QStringLiteral("缓冲区加载失败：%1").arg(QString::fromUtf8(resultName(result))));
    }
    if (cgltf_validate(data) != cgltf_result_success) {
        cgltf_free(data);
        return fail(QStringLiteral("glTF 校验未通过"));
    }

    scene.clear(gl);
    scene.sourcePath = path;
    scene.displayName = QFileInfo(path).fileName();

    MaterialConverter conv;
    conv.data = data;
    conv.baseDir = QFileInfo(path).absolutePath();
    conv.gl = gl;
    conv.scene = &scene;
    conv.texCache.assign(static_cast<size_t>(data->textures_count), 0);
    conv.matCache.assign(static_cast<size_t>(data->materials_count), -1);

    // 节点：先分配槽位再填充，父子用下标关联（cgltf 数组顺序不保证父先于子）
    scene.nodes.resize(static_cast<size_t>(data->nodes_count));
    for (cgltf_size i = 0; i < data->nodes_count; ++i) {
        const cgltf_node& cn = data->nodes[i];
        SceneNode& n = scene.nodes[i];
        n.name = toQString(cn.name);
        if (n.name.isEmpty())
            n.name = QStringLiteral("节点 %1").arg(i);
        if (cn.has_translation)
            n.translation = QVector3D(cn.translation[0], cn.translation[1], cn.translation[2]);
        if (cn.has_rotation)
            n.rotation = QVector4D(cn.rotation[0], cn.rotation[1], cn.rotation[2], cn.rotation[3]);
        if (cn.has_scale)
            n.scale = QVector3D(cn.scale[0], cn.scale[1], cn.scale[2]);
        if (cn.has_matrix)
            decomposeMatrix(cn.matrix, n);

        for (cgltf_size j = 0; j < cn.children_count; ++j) {
            const int ci = static_cast<int>(cn.children[j] - data->nodes);
            n.children.push_back(ci);
            scene.nodes[ci].parent = static_cast<int>(i);
        }

        if (cn.mesh) {
            for (cgltf_size p = 0; p < cn.mesh->primitives_count; ++p) {
                const cgltf_primitive& cp = cn.mesh->primitives[p];
                PrimBuild build;
                if (!buildPrimitive(cp, build))
                    continue;
                if (!build.hasNormal)
                    computeNormals(build);
                if (!build.prim.hasTangents)
                    computeTangents(build);
                build.prim.materialIndex = conv.material(cp.material);
                const int pi = static_cast<int>(scene.primitives.size());
                scene.primitives.push_back(std::move(build.prim));
                n.primitives.push_back(pi);
            }
        }
    }

    // 根节点：优先默认 scene 的声明，否则取所有无父节点
    if (data->scene && data->scene->nodes_count > 0) {
        for (cgltf_size i = 0; i < data->scene->nodes_count; ++i)
            scene.roots.push_back(static_cast<int>(data->scene->nodes[i] - data->nodes));
    } else {
        for (cgltf_size i = 0; i < data->nodes_count; ++i) {
            if (scene.nodes[i].parent < 0)
                scene.roots.push_back(static_cast<int>(i));
        }
    }

    cgltf_free(data);
    scene.computeBounds();
    if (!conv.warnings.isEmpty() && error)
        *error = conv.warnings.join(QStringLiteral("；"));
    return true;
}

} // namespace GltfLoader