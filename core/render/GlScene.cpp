#include "GlScene.h"

#include <QOpenGLFunctions_3_3_Core>

#include <cstring>

#include "GltfScene.h"

namespace {

// GL_ARB/EXT_texture_filter_anisotropic 的枚举值（核心 3.3 头文件里没有这两个名字）
constexpr unsigned int kGlTextureMaxAnisotropy = 0x84FE;
constexpr unsigned int kGlMaxTextureMaxAnisotropy = 0x84F2;

bool hasExtension(QOpenGLFunctions_3_3_Core* gl, const char* name)
{
    GLint count = 0;
    gl->glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; ++i) {
        const char* ext = reinterpret_cast<const char*>(gl->glGetStringi(GL_EXTENSIONS, GLuint(i)));
        if (ext && std::strcmp(ext, name) == 0)
            return true;
    }
    return false;
}

// glTF 规范里的 sampler 常量与 GL 枚举值一一相同，这里显式对照便于查阅
unsigned int toGlMagFilter(int value)
{
    return value == 9728 ? GL_NEAREST : GL_LINEAR;
}

// 返回最小化过滤方式；mipmap 同时告诉调用方这张贴图是否需要 mip 链
unsigned int toGlMinFilter(int value, bool* mipmap)
{
    *mipmap = true;
    switch (value) {
    case 9728: *mipmap = false; return GL_NEAREST;
    case 9729: *mipmap = false; return GL_LINEAR;
    case 9984: return GL_NEAREST_MIPMAP_NEAREST;
    case 9985: return GL_LINEAR_MIPMAP_NEAREST;
    case 9986: return GL_NEAREST_MIPMAP_LINEAR;
    case 9987:
    default:
        return GL_LINEAR_MIPMAP_LINEAR;
    }
}

unsigned int toGlWrap(int value)
{
    switch (value) {
    case 33071: return GL_CLAMP_TO_EDGE;
    case 33648: return GL_MIRRORED_REPEAT;
    case 10497:
    default:
        return GL_REPEAT;
    }
}

unsigned int uploadTexture(QOpenGLFunctions_3_3_Core* gl, const QImage& image,
                           const gltf::Sampler& sampler, bool srgb)
{
    if (image.isNull())
        return 0;
    // QImage 的第 0 行就是图片顶部；glTF 的 uv(0,0) 也定义在图片左上角，
    // 所以这里不做上下翻转，着色器直接用原始 uv 采样即可。
    const QImage rgba = image.convertToFormat(QImage::Format_RGBA8888);
    unsigned int id = 0;
    gl->glGenTextures(1, &id);
    gl->glBindTexture(GL_TEXTURE_2D, id);
    gl->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl->glTexImage2D(GL_TEXTURE_2D, 0, srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8,
                     rgba.width(), rgba.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.constBits());

    bool mipmap = true;
    const unsigned int minFilter = toGlMinFilter(sampler.minFilter, &mipmap);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, toGlMagFilter(sampler.magFilter));
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minFilter);
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, toGlWrap(sampler.wrapS));
    gl->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, toGlWrap(sampler.wrapT));
    if (mipmap) {
        gl->glGenerateMipmap(GL_TEXTURE_2D);
        // 各向异性过滤能明显改善掠射角下的贴图模糊；只查询一次，不支持时 maxAniso 保持 0
        static float maxAniso = -1.0f;
        if (maxAniso < 0.0f) {
            if (hasExtension(gl, "GL_ARB_texture_filter_anisotropic")
                || hasExtension(gl, "GL_EXT_texture_filter_anisotropic")) {
                maxAniso = 0.0f;
                gl->glGetFloatv(kGlMaxTextureMaxAnisotropy, &maxAniso);
            } else {
                maxAniso = 0.0f;
            }
        }
        if (maxAniso > 1.0f)
            gl->glTexParameterf(GL_TEXTURE_2D, kGlTextureMaxAnisotropy, qMin(8.0f, maxAniso));
    }
    gl->glBindTexture(GL_TEXTURE_2D, 0);
    return id;
}

} // namespace

GlScene::~GlScene()
{
    // GL 对象必须在上下文仍 current 时释放：SceneRenderer 会在视口析构时显式调用 destroy()
}

bool GlScene::build(QOpenGLFunctions_3_3_Core* gl, gltf::GltfScene* scene)
{
    destroy(gl);
    if (!gl || !scene)
        return false;

    m_meshes.reserve(scene->meshes().size());
    for (const gltf::Mesh& mesh : scene->meshes()) {
        GpuMesh gpuMesh;
        for (const gltf::Primitive& prim : mesh.primitives) {
            auto gpuPtr = std::make_unique<GpuPrimitive>();
            GpuPrimitive& gpu = *gpuPtr;
            gpu.material = prim.material;
            gpu.vertexCount = prim.vertexCount;
            gpu.triangleCount = prim.indices.empty() ? prim.vertexCount / 3 : int(prim.indices.size() / 3);
            gpu.hasTexCoords = !prim.texCoords.empty();
            gpu.mesh.upload(gl, prim.positions.data(), prim.normals.data(),
                            gpu.hasTexCoords ? prim.texCoords.data() : nullptr,
                            prim.indices.empty() ? nullptr : prim.indices.data(),
                            int(prim.indices.size()), prim.vertexCount);
            gpuMesh.primitives.push_back(std::move(gpuPtr));
        }
        m_meshes.push_back(std::move(gpuMesh));
    }

    // 贴图：被基础色 / 自发光引用的用 sRGB 内部格式（采样时硬件解码到线性空间），
    // 只被数据类贴图（金属度粗糙度 / 法线）引用的保持 RGBA8。
    // 同一张图既当颜色又当数据时按数据格式上传，着色器里不再做 gamma 校正。
    const int textureCount = int(scene->textures().size());
    std::vector<bool> colorUse(size_t(textureCount), false);
    std::vector<bool> dataUse(size_t(textureCount), false);
    for (const gltf::Material& mat : scene->materials()) {
        if (mat.baseColorTexture >= 0 && mat.baseColorTexture < textureCount)
            colorUse[size_t(mat.baseColorTexture)] = true;
        if (mat.emissiveTexture >= 0 && mat.emissiveTexture < textureCount)
            colorUse[size_t(mat.emissiveTexture)] = true;
        if (mat.metallicRoughnessTexture >= 0 && mat.metallicRoughnessTexture < textureCount)
            dataUse[size_t(mat.metallicRoughnessTexture)] = true;
        if (mat.normalTexture >= 0 && mat.normalTexture < textureCount)
            dataUse[size_t(mat.normalTexture)] = true;
    }

    m_textures.assign(size_t(textureCount), 0);
    m_textureSrgb.assign(size_t(textureCount), false);
    for (int i = 0; i < textureCount; ++i) {
        const gltf::Texture& tex = scene->textures()[size_t(i)];
        if (tex.source < 0 || tex.source >= int(scene->images().size()))
            continue;
        gltf::Sampler sampler;
        sampler.minFilter = 9987;   // 规范默认：LINEAR_MIPMAP_LINEAR
        if (tex.sampler >= 0 && tex.sampler < int(scene->samplers().size()))
            sampler = scene->samplers()[size_t(tex.sampler)];
        m_textureSrgb[size_t(i)] = colorUse[size_t(i)] && !dataUse[size_t(i)];
        m_textures[size_t(i)] = uploadTexture(gl, scene->images()[size_t(tex.source)].image, sampler,
                                              m_textureSrgb[size_t(i)]);
    }

    return !m_meshes.empty();
}

unsigned int GlScene::texture(int index) const
{
    if (index < 0 || index >= int(m_textures.size()))
        return 0;
    return m_textures[size_t(index)];
}

bool GlScene::textureIsSrgb(int index) const
{
    if (index < 0 || index >= int(m_textureSrgb.size()))
        return false;
    return m_textureSrgb[size_t(index)];
}

void GlScene::destroy(QOpenGLFunctions_3_3_Core* gl)
{
    for (GpuMesh& mesh : m_meshes)
        for (auto& prim : mesh.primitives)
            prim->mesh.destroy();
    m_meshes.clear();
    if (gl) {
        for (unsigned int id : m_textures)
            if (id)
                gl->glDeleteTextures(1, &id);
    }
    m_textures.clear();
    m_textureSrgb.clear();
}
