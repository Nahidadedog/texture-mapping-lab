#include "Mesh.h"

#include <QFile>
#include <QFileInfo>

#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace {

// ---------------- OBJ 解析（零拷贝、零分配热路径） ----------------
// 旧实现对每个面角点都 split('/') 一次（QList<QByteArray> 分配），
// 大模型上这是主要开销；这里直接在原缓冲区上扫描，不产生临时对象。

struct ObjCorner {
    int v = -1, t = -1, n = -1;
};

// 去重键：三个索引直接比较，避免 QHash<自定义结构> 的哈希/装箱开销
struct CornerKey {
    int v, t, n;
    bool operator==(const CornerKey& other) const noexcept
    {
        return v == other.v && t == other.t && n == other.n;
    }
};

struct CornerKeyHash {
    std::size_t operator()(const CornerKey& k) const noexcept
    {
        // FNV-1a：把三个索引混进 64 位
        std::size_t h = 1469598103934665603ull;
        for (int x : {k.v, k.t, k.n}) {
            h ^= static_cast<std::size_t>(x);
            h *= 1099511628211ull;
        }
        return h;
    }
};

inline const char* skipSpaces(const char* p, const char* end) noexcept
{
    while (p < end && (*p == ' ' || *p == '\t'))
        ++p;
    return p;
}

inline bool parseFloat(const char*& p, const char* end, float& out) noexcept
{
    p = skipSpaces(p, end);
    if (p < end && *p == '+') // std::from_chars 不接受前导 '+'
        ++p;
    const auto result = std::from_chars(p, end, out);
    if (result.ec != std::errc() || result.ptr == p)
        return false;
    p = result.ptr;
    return true;
}

inline bool parseInt(const char*& p, const char* end, int& out) noexcept
{
    p = skipSpaces(p, end);
    if (p < end && *p == '+')
        ++p;
    const auto result = std::from_chars(p, end, out);
    if (result.ec != std::errc() || result.ptr == p)
        return false;
    p = result.ptr;
    return true;
}

inline bool resolveIndex(int index, int count, int& out) noexcept
{
    if (index == 0)
        return false;
    // OBJ 索引 1 基，负数表示相对末尾
    index = index > 0 ? index - 1 : count + index;
    if (index < 0 || index >= count)
        return false;
    out = index;
    return true;
}

// 解析一个面角点："v"、"v/t"、"v//n"、"v/t/n"，缺失部分保持 -1
bool parseCorner(const char*& p, const char* end, int positionCount, int uvCount, int normalCount,
                 ObjCorner& out) noexcept
{
    p = skipSpaces(p, end);
    if (p >= end)
        return false;

    int index = 0;
    if (!parseInt(p, end, index) || !resolveIndex(index, positionCount, out.v))
        return false;

    if (p < end && *p == '/') {
        ++p;
        if (p < end && *p != '/' && *p != ' ' && *p != '\t') {
            if (!parseInt(p, end, index) || !resolveIndex(index, uvCount, out.t))
                return false;
        }
        if (p < end && *p == '/') {
            ++p;
            if (p < end && *p != ' ' && *p != '\t') {
                if (!parseInt(p, end, index) || !resolveIndex(index, normalCount, out.n))
                    return false;
            }
        }
    }
    return true;
}

struct Aabb {
    QVector3D min;
    QVector3D max;
    bool valid = false;
};

Aabb computeAabb(const std::vector<float>& positions)
{
    Aabb box;
    for (std::size_t i = 0; i + 2 < positions.size(); i += 3) {
        const QVector3D p(positions[i], positions[i + 1], positions[i + 2]);
        if (!box.valid) {
            box.min = box.max = p;
            box.valid = true;
            continue;
        }
        box.min.setX(std::min(box.min.x(), p.x()));
        box.min.setY(std::min(box.min.y(), p.y()));
        box.min.setZ(std::min(box.min.z(), p.z()));
        box.max.setX(std::max(box.max.x(), p.x()));
        box.max.setY(std::max(box.max.y(), p.y()));
        box.max.setZ(std::max(box.max.z(), p.z()));
    }
    return box;
}

} // namespace

bool Mesh::loadFromObj(const QString& path, QString* errorMessage)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (errorMessage)
            *errorMessage = QStringLiteral("无法打开文件: %1").arg(path);
        return false;
    }
    const QByteArray bytes = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        if (errorMessage)
            *errorMessage = QStringLiteral("读取文件失败: %1").arg(path);
        return false;
    }

    m_positions.clear();
    m_normals.clear();
    m_texCoords.clear();
    m_indices.clear();

    std::vector<QVector3D> rawPositions;
    std::vector<QVector2D> rawUvs;
    std::vector<QVector3D> rawNormals;
    std::vector<std::array<ObjCorner, 3>> triangles; // 已扇形三角化
    std::vector<ObjCorner> corners;
    corners.reserve(16);

    bool needNormals = false;   // 存在缺法线索引的面
    bool needTexCoords = false; // 存在缺纹理坐标的面

    const char* p = bytes.constData();
    const char* const end = p + bytes.size();

    while (p < end) {
        const char* lineEnd = static_cast<const char*>(
            std::memchr(p, '\n', static_cast<std::size_t>(end - p)));
        if (!lineEnd)
            lineEnd = end;
        const char* contentEnd = lineEnd;
        if (contentEnd > p && contentEnd[-1] == '\r')
            --contentEnd;

        p = skipSpaces(p, contentEnd);
        if (p < contentEnd && *p != '#') {
            const char tag = *p++;
            if (tag == 'v') {
                const char next = p < contentEnd ? *p : '\0';
                if (next == 't') {
                    ++p;
                    float u = 0.0f, v = 0.0f;
                    if (parseFloat(p, contentEnd, u) && parseFloat(p, contentEnd, v))
                        rawUvs.emplace_back(u, v);
                } else if (next == 'n') {
                    ++p;
                    float x = 0, y = 0, z = 0;
                    if (parseFloat(p, contentEnd, x) && parseFloat(p, contentEnd, y)
                        && parseFloat(p, contentEnd, z)) {
                        rawNormals.emplace_back(x, y, z);
                    }
                } else {
                    float x = 0, y = 0, z = 0;
                    if (parseFloat(p, contentEnd, x) && parseFloat(p, contentEnd, y)
                        && parseFloat(p, contentEnd, z)) {
                        rawPositions.emplace_back(x, y, z);
                    }
                }
            } else if (tag == 'f') {
                corners.clear();
                const int nv = int(rawPositions.size());
                const int nt = int(rawUvs.size());
                const int nn = int(rawNormals.size());
                while (true) {
                    const char* tokenStart = skipSpaces(p, contentEnd);
                    if (tokenStart >= contentEnd)
                        break;
                    p = tokenStart;
                    ObjCorner corner;
                    if (!parseCorner(p, contentEnd, nv, nt, nn, corner)) {
                        if (errorMessage) {
                            *errorMessage = QStringLiteral("面片索引非法: %1")
                                                .arg(QString::fromUtf8(tokenStart, int(contentEnd - tokenStart)));
                        }
                        return false;
                    }
                    corners.push_back(corner);
                }
                // 扇形三角化
                for (std::size_t i = 1; i + 1 < corners.size(); ++i) {
                    triangles.push_back({corners[0], corners[i], corners[i + 1]});
                    for (const ObjCorner& c : triangles.back()) {
                        if (c.n < 0)
                            needNormals = true;
                        if (c.t < 0)
                            needTexCoords = true;
                    }
                }
            }
        }
        p = (lineEnd < end) ? lineEnd + 1 : end;
    }

    if (triangles.empty()) {
        if (errorMessage)
            *errorMessage = QStringLiteral("文件不含任何三角面片");
        return false;
    }

    // 顶点去重：(v, vt, vn) 三元组唯一 -> 输出顶点。
    // 若需重算法线/纹理坐标，则该项与位置绑定，键中按常量处理。
    std::unordered_map<CornerKey, unsigned int, CornerKeyHash> remap;
    remap.reserve(triangles.size() * 2);
    m_indices.reserve(triangles.size() * 3);

    auto emitVertex = [&](const ObjCorner& src) -> unsigned int {
        const CornerKey key{src.v, needTexCoords ? 0 : src.t, needNormals ? 0 : src.n};
        auto it = remap.find(key);
        if (it != remap.end())
            return it->second;

        const unsigned int newIndex = static_cast<unsigned int>(m_positions.size() / 3);
        const QVector3D& pos = rawPositions[static_cast<std::size_t>(src.v)];
        m_positions.insert(m_positions.end(), {pos.x(), pos.y(), pos.z()});

        if (!needNormals && src.n >= 0) {
            const QVector3D& n = rawNormals[static_cast<std::size_t>(src.n)];
            m_normals.insert(m_normals.end(), {n.x(), n.y(), n.z()});
        }
        if (!needTexCoords && src.t >= 0) {
            const QVector2D& t = rawUvs[static_cast<std::size_t>(src.t)];
            m_texCoords.insert(m_texCoords.end(), {t.x(), t.y()});
        }
        remap.emplace(key, newIndex);
        return newIndex;
    };

    for (const auto& tri : triangles)
        for (const ObjCorner& corner : tri)
            m_indices.push_back(emitVertex(corner));

    if (needNormals)
        computeNormals();
    if (needTexCoords)
        generateCylindricalTexCoords();
    computeBounds();
    return true;
}

void Mesh::computeNormals()
{
    m_normals.assign(m_positions.size(), 0.0f);
    for (std::size_t i = 0; i + 2 < m_indices.size(); i += 3) {
        const unsigned int ia = m_indices[i], ib = m_indices[i + 1], ic = m_indices[i + 2];
        const QVector3D a(m_positions[ia * 3], m_positions[ia * 3 + 1], m_positions[ia * 3 + 2]);
        const QVector3D b(m_positions[ib * 3], m_positions[ib * 3 + 1], m_positions[ib * 3 + 2]);
        const QVector3D c(m_positions[ic * 3], m_positions[ic * 3 + 1], m_positions[ic * 3 + 2]);
        const QVector3D n = QVector3D::crossProduct(b - a, c - a); // 面积加权
        for (unsigned int idx : {ia, ib, ic}) {
            m_normals[idx * 3]     += n.x();
            m_normals[idx * 3 + 1] += n.y();
            m_normals[idx * 3 + 2] += n.z();
        }
    }
    for (std::size_t i = 0; i < m_normals.size(); i += 3) {
        QVector3D n(m_normals[i], m_normals[i + 1], m_normals[i + 2]);
        n.normalize();
        m_normals[i] = n.x(); m_normals[i + 1] = n.y(); m_normals[i + 2] = n.z();
    }
}

void Mesh::generateCylindricalTexCoords()
{
    // 绕 Y 轴的柱面投影（对应 VTK 版 vtkTextureMapToCylinder）
    const Aabb box = computeAabb(m_positions);
    const QVector3D c = (box.min + box.max) * 0.5f;
    const float height = std::max(box.max.y() - box.min.y(), 1e-6f);
    constexpr float twoPi = 6.283185307179586f;

    m_texCoords.assign(m_positions.size() / 3 * 2, 0.0f);
    for (std::size_t i = 0, v = 0; i < m_positions.size(); i += 3, v += 2) {
        const float u = std::atan2(m_positions[i + 2] - c.z(), m_positions[i] - c.x()) / twoPi + 0.5f;
        m_texCoords[v]     = u;
        m_texCoords[v + 1] = (m_positions[i + 1] - box.min.y()) / height;
    }
}

void Mesh::computeBounds()
{
    if (m_positions.empty())
        return;
    const Aabb box = computeAabb(m_positions);
    m_center = (box.min + box.max) * 0.5f;
    m_radius = 0.0f;
    for (std::size_t i = 0; i < m_positions.size(); i += 3) {
        const QVector3D p(m_positions[i], m_positions[i + 1], m_positions[i + 2]);
        m_radius = std::max(m_radius, (p - m_center).length());
    }
    m_radius = std::max(m_radius, 1e-3f);
}
