#include "GltfScene.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QMatrix3x3>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QRegularExpression>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gltf {
namespace {

// ---------------- glTF 常量（直接取自规范，避免 model 层包含 GL 头） ----------------
constexpr int kComponentByte = 5120;
constexpr int kComponentUnsignedByte = 5121;
constexpr int kComponentShort = 5122;
constexpr int kComponentUnsignedShort = 5123;
constexpr int kComponentUnsignedInt = 5125;
constexpr int kComponentFloat = 5126;

constexpr int kModeTriangles = 4;

constexpr quint32 kGlbMagic = 0x46546C67;      // "glTF"
constexpr quint32 kGlbChunkJson = 0x4E4F534A;  // "JSON"
constexpr quint32 kGlbChunkBin = 0x004E4942;   // "BIN\0"

int componentSize(int componentType)
{
    switch (componentType) {
    case kComponentByte:
    case kComponentUnsignedByte:
        return 1;
    case kComponentShort:
    case kComponentUnsignedShort:
        return 2;
    case kComponentUnsignedInt:
    case kComponentFloat:
        return 4;
    default:
        return 0;
    }
}

int componentCount(const QString& type)
{
    if (type == QLatin1String("SCALAR"))
        return 1;
    if (type == QLatin1String("VEC2"))
        return 2;
    if (type == QLatin1String("VEC3"))
        return 3;
    if (type == QLatin1String("VEC4"))
        return 4;
    if (type == QLatin1String("MAT2"))
        return 4;
    if (type == QLatin1String("MAT3"))
        return 9;
    if (type == QLatin1String("MAT4"))
        return 16;
    return 0;
}

// 读出一个标量并转成 double。normalized 的整数按规范映射：
// 有符号 [-128,127] -> [-1,1]，无符号 [0,255] -> [0,1]
double readComponent(const unsigned char* p, int componentType, bool normalized)
{
    switch (componentType) {
    case kComponentByte: {
        qint8 v;
        std::memcpy(&v, p, 1);
        return normalized ? qMax(-1.0, double(v) / 127.0) : double(v);
    }
    case kComponentUnsignedByte: {
        quint8 v;
        std::memcpy(&v, p, 1);
        return normalized ? double(v) / 255.0 : double(v);
    }
    case kComponentShort: {
        qint16 v;
        std::memcpy(&v, p, 2);
        return normalized ? qMax(-1.0, double(v) / 32767.0) : double(v);
    }
    case kComponentUnsignedShort: {
        quint16 v;
        std::memcpy(&v, p, 2);
        return normalized ? double(v) / 65535.0 : double(v);
    }
    case kComponentUnsignedInt: {
        quint32 v;
        std::memcpy(&v, p, 4);
        return double(v);
    }
    case kComponentFloat: {
        float v;
        std::memcpy(&v, p, 4);
        return double(v);
    }
    default:
        return 0.0;
    }
}

int jsonInt(const QJsonObject& obj, const char* key, int fallback)
{
    const QJsonValue v = obj.value(QLatin1String(key));
    return v.isDouble() ? v.toInt() : fallback;
}

float jsonFloat(const QJsonObject& obj, const char* key, float fallback)
{
    const QJsonValue v = obj.value(QLatin1String(key));
    return v.isDouble() ? float(v.toDouble()) : fallback;
}

QVector3D jsonVec3(const QJsonValue& value, const QVector3D& fallback)
{
    if (!value.isArray())
        return fallback;
    const QJsonArray a = value.toArray();
    if (a.size() < 3)
        return fallback;
    return QVector3D(float(a.at(0).toDouble()), float(a.at(1).toDouble()), float(a.at(2).toDouble()));
}

// matrix 字段是列主序的 16 个 float；QMatrix4x4 按 (行, 列) 访问
QMatrix4x4 jsonMatrix(const QJsonValue& value)
{
    QMatrix4x4 m;
    const QJsonArray a = value.toArray();
    if (a.size() != 16)
        return m;
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 4; ++row)
            m(row, col) = float(a.at(col * 4 + row).toDouble());
    return m;
}

// 把 4x4 模型矩阵拆成 平移 / 旋转 / 缩放，让编辑器能用数值控件修改
void decomposeMatrix(const QMatrix4x4& m, QVector3D* translation, QQuaternion* rotation, QVector3D* scale)
{
    *translation = QVector3D(m(0, 3), m(1, 3), m(2, 3));
    QVector3D cx(m(0, 0), m(1, 0), m(2, 0));
    QVector3D cy(m(0, 1), m(1, 1), m(2, 1));
    QVector3D cz(m(0, 2), m(1, 2), m(2, 2));
    float sx = cx.length();
    float sy = cy.length();
    float sz = cz.length();
    if (sx == 0.0f || sy == 0.0f || sz == 0.0f) {
        *scale = QVector3D(sx, sy, sz);
        *rotation = QQuaternion();
        return;
    }
    cx /= sx;
    cy /= sy;
    cz /= sz;
    // 行列式为负说明带有镜像（负缩放）：把符号归到 X 轴上，旋转矩阵才能保持右手系
    if (QVector3D::dotProduct(QVector3D::crossProduct(cx, cy), cz) < 0.0f) {
        sx = -sx;
        cx = -cx;
    }
    *scale = QVector3D(sx, sy, sz);
    // 旋转矩阵的列就是三个缩放后的坐标轴方向
    QMatrix3x3 rot;
    rot(0, 0) = cx.x(); rot(0, 1) = cy.x(); rot(0, 2) = cz.x();
    rot(1, 0) = cx.y(); rot(1, 1) = cy.y(); rot(1, 2) = cz.y();
    rot(2, 0) = cx.z(); rot(2, 1) = cy.z(); rot(2, 2) = cz.z();
    *rotation = QQuaternion::fromRotationMatrix(rot);
}

struct BufferView {
    int buffer = -1;
    int byteOffset = 0;
    int byteLength = 0;
    int byteStride = 0;   // 0 = 紧密排列
};

struct Accessor {
    int bufferView = -1;
    int byteOffset = 0;
    int componentType = 0;
    int count = 0;
    int components = 0;
    bool normalized = false;
    bool hasMin = false;
    bool hasMax = false;
    float min[3] = {0.0f, 0.0f, 0.0f};
    float max[3] = {0.0f, 0.0f, 0.0f};
    // sparse
    bool sparse = false;
    int sparseCount = 0;
    int sparseIndicesView = -1;
    int sparseIndicesOffset = 0;
    int sparseIndicesComponent = 0;
    int sparseValuesView = -1;
    int sparseValuesOffset = 0;
};

// 解析过程的中间状态：缓冲区 / 视图 / 访问器，外加输出对象
class Loader
{
public:
    QString baseDir;
    QByteArray glbBin;                    // GLB 的 BIN 分块，作为 buffer 0
    std::vector<QByteArray> buffers;
    std::vector<BufferView> views;
    std::vector<Accessor> accessors;
    std::shared_ptr<GltfScene> scene;
    QStringList warnings;

    const unsigned char* viewBytes(int viewIndex, int* byteLength) const;
    // 非 const：越界等情况会往 warnings 里追加说明
    std::vector<double> readAccessor(int index);
};

const unsigned char* Loader::viewBytes(int viewIndex, int* byteLength) const
{
    *byteLength = 0;
    if (viewIndex < 0 || viewIndex >= int(views.size()))
        return nullptr;
    const BufferView& view = views[size_t(viewIndex)];
    if (view.buffer < 0 || view.buffer >= int(buffers.size()))
        return nullptr;
    const QByteArray& data = buffers[size_t(view.buffer)];
    if (view.byteOffset < 0 || view.byteLength < 0 || view.byteOffset + view.byteLength > data.size())
        return nullptr;
    *byteLength = view.byteLength;
    return reinterpret_cast<const unsigned char*>(data.constData()) + view.byteOffset;
}

// 访问器 -> 一维 double 数组（count 个元素，每元素 components 个分量）。
// 统一转成 double 是为了用一套代码处理 6 种分量类型 + normalized + sparse；
// 模型规模通常在十万顶点以内，这点转换开销可以忽略。
std::vector<double> Loader::readAccessor(int index)
{
    std::vector<double> out;
    if (index < 0 || index >= int(accessors.size()))
        return out;
    const Accessor& a = accessors[size_t(index)];
    if (a.count <= 0 || a.components <= 0)
        return out;

    const int compSize = componentSize(a.componentType);
    const int elementSize = compSize * a.components;
    if (compSize == 0)
        return out;

    out.assign(size_t(a.count) * size_t(a.components), 0.0);

    if (a.bufferView >= 0) {
        int viewLength = 0;
        const unsigned char* base = viewBytes(a.bufferView, &viewLength);
        if (!base || a.byteOffset < 0) {
            warnings << QStringLiteral("accessor %1 的 bufferView 越界，已跳过").arg(index);
            out.clear();
            return out;
        }
        const int stride = views[size_t(a.bufferView)].byteStride > 0
                              ? views[size_t(a.bufferView)].byteStride
                              : elementSize;
        const qint64 needed = qint64(a.byteOffset) + qint64(a.count - 1) * stride + elementSize;
        if (needed > viewLength) {
            warnings << QStringLiteral("accessor %1 读取范围超过 bufferView，已跳过").arg(index);
            out.clear();
            return out;
        }
        base += a.byteOffset;
        for (int i = 0; i < a.count; ++i) {
            const unsigned char* element = base + i * stride;
            for (int c = 0; c < a.components; ++c)
                out[size_t(i) * size_t(a.components) + size_t(c)] =
                    readComponent(element + c * compSize, a.componentType, a.normalized);
        }
    }

    if (a.sparse) {
        int indicesLength = 0;
        int valuesLength = 0;
        const unsigned char* indexBytes = viewBytes(a.sparseIndicesView, &indicesLength);
        const unsigned char* valueBytes = viewBytes(a.sparseValuesView, &valuesLength);
        const int indexSize = componentSize(a.sparseIndicesComponent);
        if (!indexBytes || !valueBytes || indexSize == 0
            || a.sparseIndicesOffset + qint64(a.sparseCount) * indexSize > indicesLength
            || a.sparseValuesOffset + qint64(a.sparseCount) * elementSize > valuesLength) {
            warnings << QStringLiteral("accessor %1 的 sparse 数据越界，按非稀疏数据处理").arg(index);
            return out;
        }
        indexBytes += a.sparseIndicesOffset;
        valueBytes += a.sparseValuesOffset;
        for (int k = 0; k < a.sparseCount; ++k) {
            const int target = int(readComponent(indexBytes + k * indexSize, a.sparseIndicesComponent, false));
            if (target < 0 || target >= a.count)
                continue;
            const unsigned char* element = valueBytes + k * elementSize;
            for (int c = 0; c < a.components; ++c)
                out[size_t(target) * size_t(a.components) + size_t(c)] =
                    readComponent(element + c * compSize, a.componentType, a.normalized);
        }
    }
    return out;
}

// glTF 里的 uri 几种形态：data: URI（调用方先处理）、file:/// 绝对 URL、Windows 绝对路径、
// 相对路径（可能带百分号编码）。返回本地文件路径；远程资源（http 等）返回空串。
QString resolveUriPath(const QString& uri, const QString& baseDir)
{
    // "C:/x/y.bin" 会被 QUrl 当成 scheme 为 "c" 的 URL，先按 Windows 绝对路径拦下来
    static const QRegularExpression windowsAbsolute(QStringLiteral("^[A-Za-z]:[/\\\\]"));
    if (windowsAbsolute.match(uri).hasMatch())
        return QDir::fromNativeSeparators(uri);

    const QUrl url = QUrl::fromEncoded(uri.toUtf8());
    if (url.scheme() == QLatin1String("file"))
        return url.toLocalFile();
    if (!url.scheme().isEmpty())
        return QString();
    // 无 scheme 的相对地址：toLocalFile() 返回空串，要用解码后的 path() 再拼到基目录上
    const QString local = url.path();
    return QDir::isAbsolutePath(local) ? local : QDir(baseDir).filePath(local);
}

bool loadBuffer(const QJsonObject& bufferObj, const Loader& loader, QByteArray* out, QString* error)
{
    const QJsonValue uriValue = bufferObj.value(QLatin1String("uri"));
    if (uriValue.isString()) {
        const QString uri = uriValue.toString();
        if (uri.startsWith(QLatin1String("data:"))) {
            const int comma = uri.indexOf(QLatin1Char(','));
            if (comma < 0 || !uri.left(comma).contains(QLatin1String("base64"))) {
                *error = QStringLiteral("不支持非 base64 的 data URI");
                return false;
            }
            *out = QByteArray::fromBase64(uri.mid(comma + 1).toLatin1());
            return true;
        }
        const QString path = resolveUriPath(uri, loader.baseDir);
        if (path.isEmpty()) {
            *error = QStringLiteral("不支持远程缓冲区 uri: %1").arg(uri);
            return false;
        }
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            *error = QStringLiteral("无法打开缓冲区文件: %1").arg(path);
            return false;
        }
        *out = file.readAll();
        return true;
    }
    // 没有 uri：GLB 的 BIN 分块
    if (loader.glbBin.isEmpty()) {
        *error = QStringLiteral("buffer 没有 uri，且文件中没有 BIN 分块");
        return false;
    }
    *out = loader.glbBin;
    return true;
}

bool splitGlb(const QByteArray& bytes, QByteArray* json, QByteArray* bin, QString* error)
{
    if (bytes.size() < 20) {
        *error = QStringLiteral("GLB 文件过短");
        return false;
    }
    quint32 magic = 0;
    quint32 version = 0;
    quint32 length = 0;
    std::memcpy(&magic, bytes.constData(), 4);
    std::memcpy(&version, bytes.constData() + 4, 4);
    std::memcpy(&length, bytes.constData() + 8, 4);
    if (magic != kGlbMagic) {
        *error = QStringLiteral("不是 GLB 文件（magic 不匹配）");
        return false;
    }
    if (version != 2) {
        *error = QStringLiteral("只支持 glTF 2.0（文件版本 %1）").arg(version);
        return false;
    }
    const qint64 total = qMin<qint64>(length, bytes.size());
    qint64 offset = 12;
    while (offset + 8 <= total) {
        quint32 chunkLength = 0;
        quint32 chunkType = 0;
        std::memcpy(&chunkLength, bytes.constData() + offset, 4);
        std::memcpy(&chunkType, bytes.constData() + offset + 4, 4);
        offset += 8;
        if (offset + chunkLength > total)
            break;
        const QByteArray chunk = bytes.mid(int(offset), int(chunkLength));
        if (chunkType == kGlbChunkJson)
            *json = chunk;
        else if (chunkType == kGlbChunkBin)
            *bin = chunk;
        offset += chunkLength;
        offset = (offset + 3) & ~qint64(3);   // 分块按 4 字节对齐
    }
    if (json->isEmpty()) {
        *error = QStringLiteral("GLB 中没有 JSON 分块");
        return false;
    }
    return true;
}

void computeSmoothNormals(Primitive& prim)
{
    // 没有法线时按面累积再归一化（共享顶点得到平滑法线）
    const size_t vertexCount = size_t(prim.vertexCount);
    prim.normals.assign(vertexCount * 3, 0.0f);
    const auto accumulate = [&](size_t a, size_t b, size_t c) {
        const QVector3D pa(prim.positions[a * 3], prim.positions[a * 3 + 1], prim.positions[a * 3 + 2]);
        const QVector3D pb(prim.positions[b * 3], prim.positions[b * 3 + 1], prim.positions[b * 3 + 2]);
        const QVector3D pc(prim.positions[c * 3], prim.positions[c * 3 + 1], prim.positions[c * 3 + 2]);
        const QVector3D n = QVector3D::crossProduct(pb - pa, pc - pa);
        for (const size_t v : {a, b, c}) {
            prim.normals[v * 3] += n.x();
            prim.normals[v * 3 + 1] += n.y();
            prim.normals[v * 3 + 2] += n.z();
        }
    };
    if (!prim.indices.empty()) {
        for (size_t i = 0; i + 2 < prim.indices.size(); i += 3)
            accumulate(prim.indices[i], prim.indices[i + 1], prim.indices[i + 2]);
    } else {
        for (size_t i = 0; i + 2 < vertexCount; i += 3)
            accumulate(i, i + 1, i + 2);
    }
    for (size_t v = 0; v < vertexCount; ++v) {
        QVector3D n(prim.normals[v * 3], prim.normals[v * 3 + 1], prim.normals[v * 3 + 2]);
        const float len = n.length();
        if (len > 0.0f)
            n /= len;
        else
            n = QVector3D(0.0f, 0.0f, 1.0f);
        prim.normals[v * 3] = n.x();
        prim.normals[v * 3 + 1] = n.y();
        prim.normals[v * 3 + 2] = n.z();
    }
}

} // namespace

QMatrix4x4 Node::localMatrix() const
{
    QMatrix4x4 m;
    m.translate(translation);
    m.rotate(rotation);
    m.scale(scale);
    return m;
}

std::shared_ptr<GltfScene> GltfScene::load(const QString& path, QString* error, QStringList* warnings)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("无法打开文件: %1").arg(path);
        return nullptr;
    }
    const QByteArray bytes = file.readAll();
    const QFileInfo info(path);

    QByteArray jsonBytes;
    Loader loader;
    loader.baseDir = info.absolutePath();

    if (info.suffix().compare(QStringLiteral("glb"), Qt::CaseInsensitive) == 0) {
        QString msg;
        if (!splitGlb(bytes, &jsonBytes, &loader.glbBin, &msg)) {
            if (error)
                *error = msg;
            return nullptr;
        }
    } else {
        jsonBytes = bytes;
    }

    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = QStringLiteral("JSON 解析失败: %1").arg(parseError.errorString());
        return nullptr;
    }
    const QJsonObject root = doc.object();

    const QString version = root.value(QStringLiteral("asset")).toObject()
                                .value(QStringLiteral("version")).toString();
    if (!version.startsWith(QLatin1Char('2'))) {
        if (error)
            *error = QStringLiteral("只支持 glTF 2.0（文件版本 %1）").arg(version);
        return nullptr;
    }

    auto scene = std::make_shared<GltfScene>();
    scene->m_sourcePath = info.absoluteFilePath();
    scene->m_name = info.fileName();
    loader.scene = scene;

    // 不支持的扩展：提示但不阻断（Draco / KTX2 / 量化顶点相关内容会缺失）
    const QJsonArray extArray = root.value(QStringLiteral("extensionsUsed")).toArray();
    for (const QJsonValue& v : extArray) {
        const QString name = v.toString();
        if (name.startsWith(QLatin1String("KHR_draco")) || name.startsWith(QLatin1String("KHR_texture_basisu"))
            || name.startsWith(QLatin1String("KHR_mesh_quantization"))) {
            loader.warnings << QStringLiteral("暂不支持扩展 %1，相关内容可能缺失").arg(name);
        }
    }

    // ---------- buffers / bufferViews / accessors ----------
    const QJsonArray bufferArray = root.value(QStringLiteral("buffers")).toArray();
    for (const QJsonValue& v : bufferArray) {
        QByteArray data;
        QString msg;
        if (loadBuffer(v.toObject(), loader, &data, &msg))
            loader.buffers.push_back(data);
        else
            loader.warnings << msg;
    }
    const QJsonArray viewArray = root.value(QStringLiteral("bufferViews")).toArray();
    for (const QJsonValue& v : viewArray) {
        const QJsonObject o = v.toObject();
        BufferView view;
        view.buffer = jsonInt(o, "buffer", -1);
        view.byteOffset = jsonInt(o, "byteOffset", 0);
        view.byteLength = jsonInt(o, "byteLength", 0);
        view.byteStride = jsonInt(o, "byteStride", 0);
        loader.views.push_back(view);
    }
    const QJsonArray accessorArray = root.value(QStringLiteral("accessors")).toArray();
    for (const QJsonValue& v : accessorArray) {
        const QJsonObject o = v.toObject();
        Accessor a;
        a.bufferView = jsonInt(o, "bufferView", -1);
        a.byteOffset = jsonInt(o, "byteOffset", 0);
        a.componentType = jsonInt(o, "componentType", 0);
        a.count = jsonInt(o, "count", 0);
        a.components = componentCount(o.value(QStringLiteral("type")).toString());
        a.normalized = o.value(QStringLiteral("normalized")).toBool(false);
        const QJsonValue minValue = o.value(QStringLiteral("min"));
        const QJsonValue maxValue = o.value(QStringLiteral("max"));
        if (minValue.isArray() && minValue.toArray().size() >= 3) {
            a.hasMin = true;
            for (int k = 0; k < 3; ++k)
                a.min[k] = float(minValue.toArray().at(k).toDouble());
        }
        if (maxValue.isArray() && maxValue.toArray().size() >= 3) {
            a.hasMax = true;
            for (int k = 0; k < 3; ++k)
                a.max[k] = float(maxValue.toArray().at(k).toDouble());
        }
        const QJsonObject sparse = o.value(QStringLiteral("sparse")).toObject();
        if (!sparse.isEmpty()) {
            a.sparse = true;
            a.sparseCount = jsonInt(sparse, "count", 0);
            const QJsonObject idx = sparse.value(QStringLiteral("indices")).toObject();
            a.sparseIndicesView = jsonInt(idx, "bufferView", -1);
            a.sparseIndicesOffset = jsonInt(idx, "byteOffset", 0);
            a.sparseIndicesComponent = jsonInt(idx, "componentType", 0);
            const QJsonObject val = sparse.value(QStringLiteral("values")).toObject();
            a.sparseValuesView = jsonInt(val, "bufferView", -1);
            a.sparseValuesOffset = jsonInt(val, "byteOffset", 0);
        }
        loader.accessors.push_back(a);
    }

    // ---------- images / samplers / textures ----------
    const QJsonArray imageArray = root.value(QStringLiteral("images")).toArray();
    for (const QJsonValue& v : imageArray) {
        const QJsonObject o = v.toObject();
        Image image;
        const QJsonValue uriValue = o.value(QStringLiteral("uri"));
        const QJsonValue nameValue = o.value(QStringLiteral("name"));
        if (uriValue.isString()) {
            const QString uri = uriValue.toString();
            image.name = uri;
            if (uri.startsWith(QLatin1String("data:"))) {
                const int comma = uri.indexOf(QLatin1Char(','));
                image.image = QImage::fromData(QByteArray::fromBase64(uri.mid(comma + 1).toLatin1()));
            } else {
                const QString imagePath = resolveUriPath(uri, loader.baseDir);
                if (imagePath.isEmpty())
                    loader.warnings << QStringLiteral("不支持远程图片 uri: %1").arg(uri);
                else
                    image.image = QImage(imagePath);
            }
        } else if (o.contains(QStringLiteral("bufferView"))) {
            const int viewIndex = jsonInt(o, "bufferView", -1);
            int length = 0;
            const unsigned char* data = loader.viewBytes(viewIndex, &length);
            image.name = QStringLiteral("bufferView %1").arg(viewIndex);
            if (data)
                image.image = QImage::fromData(QByteArray(reinterpret_cast<const char*>(data), length));
        }
        if (nameValue.isString())
            image.name = nameValue.toString();
        if (image.image.isNull())
            loader.warnings << QStringLiteral("图片解码失败: %1").arg(image.name);
        scene->m_images.push_back(std::move(image));
    }
    const QJsonArray samplerArray = root.value(QStringLiteral("samplers")).toArray();
    for (const QJsonValue& v : samplerArray) {
        const QJsonObject o = v.toObject();
        Sampler s;
        s.magFilter = jsonInt(o, "magFilter", 0);
        s.minFilter = jsonInt(o, "minFilter", 0);
        s.wrapS = jsonInt(o, "wrapS", 10497);
        s.wrapT = jsonInt(o, "wrapT", 10497);
        scene->m_samplers.push_back(s);
    }
    const QJsonArray textureArray = root.value(QStringLiteral("textures")).toArray();
    for (const QJsonValue& v : textureArray) {
        const QJsonObject o = v.toObject();
        Texture t;
        t.source = jsonInt(o, "source", -1);
        t.sampler = jsonInt(o, "sampler", -1);
        scene->m_textures.push_back(t);
    }

    // ---------- materials ----------
    const QJsonArray materialArray = root.value(QStringLiteral("materials")).toArray();
    for (const QJsonValue& v : materialArray) {
        const QJsonObject o = v.toObject();
        Material mat;
        mat.name = o.value(QStringLiteral("name")).toString();
        const QJsonObject pbr = o.value(QStringLiteral("pbrMetallicRoughness")).toObject();
        const QJsonValue baseFactor = pbr.value(QStringLiteral("baseColorFactor"));
        if (baseFactor.isArray() && baseFactor.toArray().size() >= 4) {
            const QJsonArray a = baseFactor.toArray();
            for (int k = 0; k < 4; ++k)
                mat.baseColorFactor[k] = float(a.at(k).toDouble());
        }
        const QJsonValue baseTex = pbr.value(QStringLiteral("baseColorTexture"));
        if (baseTex.isObject())
            mat.baseColorTexture = jsonInt(baseTex.toObject(), "index", -1);
        mat.metallicFactor = jsonFloat(pbr, "metallicFactor", 1.0f);
        mat.roughnessFactor = jsonFloat(pbr, "roughnessFactor", 1.0f);
        const QJsonValue mrTex = pbr.value(QStringLiteral("metallicRoughnessTexture"));
        if (mrTex.isObject())
            mat.metallicRoughnessTexture = jsonInt(mrTex.toObject(), "index", -1);
        const QJsonValue normalTex = o.value(QStringLiteral("normalTexture"));
        if (normalTex.isObject()) {
            mat.normalTexture = jsonInt(normalTex.toObject(), "index", -1);
            mat.normalScale = jsonFloat(normalTex.toObject(), "scale", 1.0f);
        }
        const QJsonValue emissiveTex = o.value(QStringLiteral("emissiveTexture"));
        if (emissiveTex.isObject())
            mat.emissiveTexture = jsonInt(emissiveTex.toObject(), "index", -1);
        const QJsonValue emissiveFactor = o.value(QStringLiteral("emissiveFactor"));
        if (emissiveFactor.isArray() && emissiveFactor.toArray().size() >= 3) {
            const QJsonArray a = emissiveFactor.toArray();
            for (int k = 0; k < 3; ++k)
                mat.emissiveFactor[k] = float(a.at(k).toDouble());
        }
        const QJsonValue occlusionTex = o.value(QStringLiteral("occlusionTexture"));
        if (occlusionTex.isObject())
            mat.occlusionTexture = jsonInt(occlusionTex.toObject(), "index", -1);
        mat.doubleSided = o.value(QStringLiteral("doubleSided")).toBool(false);
        const QString alpha = o.value(QStringLiteral("alphaMode")).toString(QStringLiteral("OPAQUE"));
        if (alpha == QLatin1String("MASK"))
            mat.alphaMode = AlphaMode::Mask;
        else if (alpha == QLatin1String("BLEND"))
            mat.alphaMode = AlphaMode::Blend;
        mat.alphaCutoff = jsonFloat(o, "alphaCutoff", 0.5f);
        scene->m_materials.push_back(mat);
    }

    // ---------- meshes ----------
    bool warnedNonTriangles = false;
    bool warnedMissingPosition = false;
    const QJsonArray meshArray = root.value(QStringLiteral("meshes")).toArray();
    for (const QJsonValue& v : meshArray) {
        const QJsonObject o = v.toObject();
        Mesh mesh;
        mesh.name = o.value(QStringLiteral("name")).toString();
        for (const QJsonValue& pv : o.value(QStringLiteral("primitives")).toArray()) {
            const QJsonObject po = pv.toObject();
            if (jsonInt(po, "mode", kModeTriangles) != kModeTriangles) {
                if (!warnedNonTriangles) {
                    loader.warnings << QStringLiteral("只支持三角形图元，点/线/条带图元已跳过");
                    warnedNonTriangles = true;
                }
                continue;
            }
            const QJsonObject attributes = po.value(QStringLiteral("attributes")).toObject();
            const int positionIndex = jsonInt(attributes, "POSITION", -1);
            const std::vector<double> positions = loader.readAccessor(positionIndex);
            if (positions.empty() || positions.size() % 3 != 0) {
                if (!warnedMissingPosition) {
                    loader.warnings << QStringLiteral("有图元缺少 POSITION 属性，已跳过");
                    warnedMissingPosition = true;
                }
                continue;
            }
            Primitive prim;
            prim.vertexCount = int(positions.size() / 3);
            prim.positions.resize(positions.size());
            for (size_t k = 0; k < positions.size(); ++k)
                prim.positions[k] = float(positions[k]);

            const int normalIndex = jsonInt(attributes, "NORMAL", -1);
            if (normalIndex >= 0) {
                const std::vector<double> normals = loader.readAccessor(normalIndex);
                if (normals.size() == positions.size()) {
                    prim.normals.resize(normals.size());
                    for (size_t k = 0; k < normals.size(); ++k)
                        prim.normals[k] = float(normals[k]);
                }
            }
            if (prim.normals.empty())
                computeSmoothNormals(prim);

            const int uvIndex = jsonInt(attributes, "TEXCOORD_0", -1);
            if (uvIndex >= 0) {
                const std::vector<double> uvs = loader.readAccessor(uvIndex);
                if (uvs.size() == positions.size() / 3 * 2) {
                    prim.texCoords.resize(uvs.size());
                    for (size_t k = 0; k < uvs.size(); ++k)
                        prim.texCoords[k] = float(uvs[k]);
                }
            }

            const int indexAccessor = jsonInt(po, "indices", -1);
            if (indexAccessor >= 0) {
                const std::vector<double> indices = loader.readAccessor(indexAccessor);
                prim.indices.resize(indices.size());
                bool valid = true;
                for (size_t k = 0; k < indices.size(); ++k) {
                    const double d = indices[k];
                    if (d < 0.0 || d >= double(prim.vertexCount))
                        valid = false;
                    prim.indices[k] = static_cast<unsigned int>(qMax(0.0, d));
                }
                if (!valid) {
                    loader.warnings << QStringLiteral("网格“%1”有图元索引越界，已放弃索引改为顺序绘制").arg(mesh.name);
                    prim.indices.clear();
                }
            }

            prim.material = jsonInt(po, "material", -1);

            // 局部包围盒：优先用 accessor 自带的 min/max
            if (positionIndex >= 0 && positionIndex < int(loader.accessors.size())
                && loader.accessors[size_t(positionIndex)].hasMin) {
                const Accessor& a = loader.accessors[size_t(positionIndex)];
                prim.min = QVector3D(a.min[0], a.min[1], a.min[2]);
                prim.max = QVector3D(a.max[0], a.max[1], a.max[2]);
            } else {
                prim.min = QVector3D(1e30f, 1e30f, 1e30f);
                prim.max = QVector3D(-1e30f, -1e30f, -1e30f);
                for (int i = 0; i < prim.vertexCount; ++i) {
                    const QVector3D p(prim.positions[size_t(i) * 3], prim.positions[size_t(i) * 3 + 1],
                                      prim.positions[size_t(i) * 3 + 2]);
                    prim.min = QVector3D(qMin(prim.min.x(), p.x()), qMin(prim.min.y(), p.y()), qMin(prim.min.z(), p.z()));
                    prim.max = QVector3D(qMax(prim.max.x(), p.x()), qMax(prim.max.y(), p.y()), qMax(prim.max.z(), p.z()));
                }
            }
            mesh.primitives.push_back(std::move(prim));
        }
        scene->m_meshes.push_back(std::move(mesh));
    }

    // ---------- nodes ----------
    const QJsonArray nodeArray = root.value(QStringLiteral("nodes")).toArray();
    scene->m_nodes.resize(size_t(nodeArray.size()));
    for (int i = 0; i < nodeArray.size(); ++i) {
        const QJsonObject o = nodeArray.at(i).toObject();
        Node& node = scene->m_nodes[size_t(i)];
        node.name = o.value(QStringLiteral("name")).toString();
        if (node.name.isEmpty())
            node.name = QStringLiteral("节点 %1").arg(i);
        node.mesh = jsonInt(o, "mesh", -1);
        const QJsonValue matrixValue = o.value(QStringLiteral("matrix"));
        if (matrixValue.isArray() && matrixValue.toArray().size() == 16) {
            decomposeMatrix(jsonMatrix(matrixValue), &node.translation, &node.rotation, &node.scale);
        } else {
            node.translation = jsonVec3(o.value(QStringLiteral("translation")), QVector3D(0, 0, 0));
            node.scale = jsonVec3(o.value(QStringLiteral("scale")), QVector3D(1, 1, 1));
            const QJsonValue rot = o.value(QStringLiteral("rotation"));
            if (rot.isArray() && rot.toArray().size() >= 4) {
                const QJsonArray a = rot.toArray();
                node.rotation = QQuaternion(float(a.at(3).toDouble()), float(a.at(0).toDouble()),
                                            float(a.at(1).toDouble()), float(a.at(2).toDouble()));
            }
        }
        for (const QJsonValue& c : o.value(QStringLiteral("children")).toArray()) {
            const int child = c.toInt(-1);
            if (child < 0 || child >= nodeArray.size())
                continue;
            node.children.push_back(child);
            scene->m_nodes[size_t(child)].parent = i;
        }
    }

    // ---------- 场景根节点 ----------
    const int defaultScene = jsonInt(root, "scene", -1);
    const QJsonArray sceneArray = root.value(QStringLiteral("scenes")).toArray();
    if (defaultScene >= 0 && defaultScene < sceneArray.size()) {
        for (const QJsonValue& r : sceneArray.at(defaultScene).toObject().value(QStringLiteral("nodes")).toArray()) {
            const int index = r.toInt(-1);
            if (index >= 0 && index < int(scene->m_nodes.size()))
                scene->m_roots.push_back(index);
        }
    } else {
        // 没有 scenes：所有没有被别人当作子节点的节点都是根
        for (int i = 0; i < int(scene->m_nodes.size()); ++i)
            if (scene->m_nodes[size_t(i)].parent < 0)
                scene->m_roots.push_back(i);
    }

    // 顶点 / 索引统计，顺手丢弃空网格
    int totalVertices = 0;
    for (const Mesh& mesh : scene->m_meshes)
        for (const Primitive& p : mesh.primitives)
            totalVertices += p.vertexCount;
    if (totalVertices == 0) {
        // 失败时也要把解析过程中的线索交出去，调用方才能告诉用户是哪一步出了问题
        if (warnings)
            *warnings = loader.warnings;
        if (error)
            *error = QStringLiteral("文件中没有可渲染的三角形");
        return nullptr;
    }

    scene->m_warnings = loader.warnings;
    if (warnings)
        *warnings = loader.warnings;
    return scene;
}

void GltfScene::computeWorldMatrices() const
{
    m_world.assign(m_nodes.size(), QMatrix4x4());
    for (int root : m_roots)
        m_world[size_t(root)] = m_nodes[size_t(root)].localMatrix();
    QVector<int> stack;
    for (auto it = m_roots.rbegin(); it != m_roots.rend(); ++it)
        stack.append(*it);
    while (!stack.isEmpty()) {
        const int index = stack.takeLast();
        const Node& node = m_nodes[size_t(index)];
        const QMatrix4x4& parentWorld = m_world[size_t(index)];
        for (int child : node.children) {
            if (child < 0 || child >= int(m_nodes.size()))
                continue;
            m_world[size_t(child)] = parentWorld * m_nodes[size_t(child)].localMatrix();
            stack.append(child);
        }
    }
    m_worldDirty = false;
}

void GltfScene::recomputeIfDirty() const
{
    if (m_worldDirty) {
        computeWorldMatrices();
        m_boundsValid = false;
    }
}

const QMatrix4x4& GltfScene::worldMatrix(int nodeIndex) const
{
    recomputeIfDirty();
    return m_world[size_t(nodeIndex)];
}

namespace {
// 从一组起始节点出发做前序遍历，对每个带网格的节点调用 visit
template <typename Fn>
void forEachNodeWithMesh(const std::vector<Node>& nodes, const QVector<int>& start, Fn&& visit)
{
    QVector<int> stack = start;
    while (!stack.isEmpty()) {
        const int index = stack.takeLast();
        if (index < 0 || index >= int(nodes.size()))
            continue;
        const Node& node = nodes[size_t(index)];
        for (int child : node.children)
            stack.append(child);
        if (node.mesh >= 0)
            visit(index, node);
    }
}

void expandBox(const QMatrix4x4& world, const Primitive& prim, QVector3D* min, QVector3D* max)
{
    for (int k = 0; k < 8; ++k) {
        const QVector3D corner(k & 1 ? prim.max.x() : prim.min.x(), k & 2 ? prim.max.y() : prim.min.y(),
                               k & 4 ? prim.max.z() : prim.min.z());
        const QVector3D p = world.map(corner);
        *min = QVector3D(qMin(min->x(), p.x()), qMin(min->y(), p.y()), qMin(min->z(), p.z()));
        *max = QVector3D(qMax(max->x(), p.x()), qMax(max->y(), p.y()), qMax(max->z(), p.z()));
    }
}
} // namespace

void GltfScene::computeBounds() const
{
    m_min = QVector3D(1e30f, 1e30f, 1e30f);
    m_max = QVector3D(-1e30f, -1e30f, -1e30f);
    // 注意：computeBounds 只看可见节点，computeWorldMatrices 已经为所有节点算好了矩阵
    QVector<int> roots;
    for (int root : m_roots)
        roots.append(root);
    const int meshCount = int(m_meshes.size());
    forEachNodeWithMesh(m_nodes, roots, [&](int index, const Node& node) {
        if (!node.visible || node.mesh >= meshCount)
            return;
        for (const Primitive& prim : m_meshes[size_t(node.mesh)].primitives)
            expandBox(m_world[size_t(index)], prim, &m_min, &m_max);
    });
    if (m_min.x() > m_max.x()) {
        m_min = QVector3D(-1.0f, -1.0f, -1.0f);
        m_max = QVector3D(1.0f, 1.0f, 1.0f);
    }
    m_boundsValid = true;
}

QVector3D GltfScene::sceneMin() const
{
    recomputeIfDirty();
    if (!m_boundsValid)
        computeBounds();
    return m_min;
}

QVector3D GltfScene::sceneMax() const
{
    recomputeIfDirty();
    if (!m_boundsValid)
        computeBounds();
    return m_max;
}

QVector3D GltfScene::center() const
{
    return (sceneMin() + sceneMax()) * 0.5f;
}

float GltfScene::boundingRadius() const
{
    return (sceneMax() - sceneMin()).length() * 0.5f;
}

void GltfScene::subtreeBounds(int nodeIndex, QVector3D* min, QVector3D* max) const
{
    recomputeIfDirty();
    *min = QVector3D(1e30f, 1e30f, 1e30f);
    *max = QVector3D(-1e30f, -1e30f, -1e30f);
    if (nodeIndex < 0 || nodeIndex >= int(m_nodes.size()))
        return;
    const int meshCount = int(m_meshes.size());
    forEachNodeWithMesh(m_nodes, QVector<int>{nodeIndex}, [&](int index, const Node& node) {
        if (node.mesh >= meshCount)
            return;
        for (const Primitive& prim : m_meshes[size_t(node.mesh)].primitives)
            expandBox(m_world[size_t(index)], prim, min, max);
    });
    if (min->x() > max->x()) {
        *min = QVector3D(-1.0f, -1.0f, -1.0f);
        *max = QVector3D(1.0f, 1.0f, 1.0f);
    }
}

int GltfScene::totalTriangles() const
{
    int total = 0;
    for (const Mesh& mesh : m_meshes)
        for (const Primitive& p : mesh.primitives)
            total += p.indices.empty() ? p.vertexCount / 3 : int(p.indices.size() / 3);
    return total;
}

int GltfScene::totalVertices() const
{
    int total = 0;
    for (const Mesh& mesh : m_meshes)
        for (const Primitive& p : mesh.primitives)
            total += p.vertexCount;
    return total;
}

} // namespace gltf
