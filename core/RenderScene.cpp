#include "RenderScene.h"

#include <QOpenGLFunctions_3_3_Core>
#include <QQuaternion>

#include "Mesh.h"

QMatrix4x4 SceneNode::localMatrix() const
{
    QMatrix4x4 m;
    m.translate(translation);
    m.rotate(QQuaternion(rotation.w(), rotation.x(), rotation.y(), rotation.z()));
    m.scale(scale);
    return m;
}

bool RenderScene::upload(QOpenGLFunctions_3_3_Core* gl, QString* error)
{
    if (!gl) {
        if (error) *error = QStringLiteral("OpenGL 函数表不可用");
        return false;
    }
    if (m_uploaded) {
        for (ScenePrimitive& p : primitives) {
            if (p.vao) gl->glDeleteVertexArrays(1, &p.vao);
            if (p.vbo) gl->glDeleteBuffers(1, &p.vbo);
            if (p.ebo) gl->glDeleteBuffers(1, &p.ebo);
            p.vao = p.vbo = p.ebo = 0;
        }
    }

    for (ScenePrimitive& prim : primitives) {
        prim.indexCount = static_cast<int>(prim.indices.size());
        if (prim.vertices.empty() || prim.indexCount == 0)
            continue;

        gl->glGenVertexArrays(1, &prim.vao);
        gl->glGenBuffers(1, &prim.vbo);
        gl->glGenBuffers(1, &prim.ebo);
        gl->glBindVertexArray(prim.vao);

        gl->glBindBuffer(GL_ARRAY_BUFFER, prim.vbo);
        gl->glBufferData(GL_ARRAY_BUFFER,
                         static_cast<GLsizeiptr>(prim.vertices.size() * sizeof(float)),
                         prim.vertices.data(), GL_STATIC_DRAW);
        gl->glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, prim.ebo);
        gl->glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                         static_cast<GLsizeiptr>(prim.indices.size() * sizeof(unsigned int)),
                         prim.indices.data(), GL_STATIC_DRAW);

        const GLsizei stride = ScenePrimitive::kStrideFloats * static_cast<GLsizei>(sizeof(float));
        // location 0: position
        gl->glEnableVertexAttribArray(0);
        gl->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(0));
        // location 1: normal
        gl->glEnableVertexAttribArray(1);
        gl->glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride,
                                  reinterpret_cast<const void*>(3 * sizeof(float)));
        // location 2: texcoord
        gl->glEnableVertexAttribArray(2);
        gl->glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride,
                                  reinterpret_cast<const void*>(6 * sizeof(float)));
        // location 3: tangent (xyz + handedness w)
        gl->glEnableVertexAttribArray(3);
        gl->glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, stride,
                                  reinterpret_cast<const void*>(8 * sizeof(float)));

        gl->glBindVertexArray(0);
    }
    gl->glBindBuffer(GL_ARRAY_BUFFER, 0);
    m_uploaded = true;
    return true;
}

void RenderScene::clear(QOpenGLFunctions_3_3_Core* gl)
{
    if (gl) {
        for (ScenePrimitive& p : primitives) {
            if (p.vao) gl->glDeleteVertexArrays(1, &p.vao);
            if (p.vbo) gl->glDeleteBuffers(1, &p.vbo);
            if (p.ebo) gl->glDeleteBuffers(1, &p.ebo);
            p.vao = p.vbo = p.ebo = 0;
        }
        for (unsigned int tex : ownedTextures) {
            if (tex) gl->glDeleteTextures(1, &tex);
        }
    }
    ownedTextures.clear();
    nodes.clear();
    roots.clear();
    materials.clear();
    primitives.clear();
    boundsCenter = QVector3D(0.0f, 0.0f, 0.0f);
    boundsRadius = 1.0f;
    vertexCount = 0;
    triangleCount = 0;
    sourcePath.clear();
    displayName.clear();
    m_uploaded = false;
}

void RenderScene::computeWorldTransforms(std::vector<QMatrix4x4>& out) const
{
    out.assign(nodes.size(), QMatrix4x4());
    // 从根 DFS：父节点世界矩阵先于子节点计算，不依赖数组拓扑序
    std::vector<int> stack(roots.begin(), roots.end());
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        if (i < 0 || i >= static_cast<int>(nodes.size()))
            continue;
        const SceneNode& n = nodes[i];
        const QMatrix4x4 local = n.localMatrix();
        out[i] = (n.parent >= 0 && n.parent < static_cast<int>(out.size())) ? out[n.parent] * local : local;
        for (int c : n.children)
            stack.push_back(c);
    }
}

void RenderScene::computeBounds()
{
    std::vector<QMatrix4x4> world;
    computeWorldTransforms(world);
    computeNodeBounds(world);
}

void RenderScene::computeNodeBounds(const std::vector<QMatrix4x4>& world)
{
    vertexCount = 0;
    triangleCount = 0;
    QVector3D mn(1e30f, 1e30f, 1e30f);
    QVector3D mx(-1e30f, -1e30f, -1e30f);
    bool any = false;
    for (size_t ni = 0; ni < nodes.size(); ++ni) {
        const QMatrix4x4& w = world[ni];
        for (int pi : nodes[ni].primitives) {
            if (pi < 0 || pi >= static_cast<int>(primitives.size()))
                continue;
            const ScenePrimitive& p = primitives[pi];
            vertexCount += static_cast<int>(p.vertices.size() / ScenePrimitive::kStrideFloats);
            triangleCount += static_cast<int>(p.indices.size() / 3);
            for (size_t v = 0; v + 2 < p.vertices.size(); v += ScenePrimitive::kStrideFloats) {
                const QVector3D pos = w.map(QVector3D(p.vertices[v], p.vertices[v + 1], p.vertices[v + 2]));
                mn = QVector3D(qMin(mn.x(), pos.x()), qMin(mn.y(), pos.y()), qMin(mn.z(), pos.z()));
                mx = QVector3D(qMax(mx.x(), pos.x()), qMax(mx.y(), pos.y()), qMax(mx.z(), pos.z()));
                any = true;
            }
        }
    }
    if (any) {
        boundsCenter = (mn + mx) * 0.5f;
        boundsRadius = qMax((mx - mn).length() * 0.5f, 0.001f);
    } else {
        boundsCenter = QVector3D(0.0f, 0.0f, 0.0f);
        boundsRadius = 1.0f;
    }
}

RenderScene RenderScene::fromMesh(const Mesh& mesh, const QString& name)
{
    RenderScene s;

    PbrMaterial mat;
    mat.name = QStringLiteral("OBJ 默认材质");
    mat.baseColorFactor = QVector3D(0.8f, 0.8f, 0.8f);
    mat.metallicFactor = 0.0f;
    mat.roughnessFactor = 0.85f;
    s.materials.push_back(mat);

    ScenePrimitive prim;
    const std::vector<float>& pos = mesh.positions();
    const std::vector<float>& nrm = mesh.normals();
    const std::vector<float>& uv  = mesh.texCoords();
    const int n = mesh.vertexCount();
    prim.hasUV = static_cast<int>(uv.size()) >= n * 2;
    prim.vertices.reserve(static_cast<size_t>(n) * ScenePrimitive::kStrideFloats);
    for (int i = 0; i < n; ++i) {
        prim.vertices.push_back(pos[static_cast<size_t>(i) * 3 + 0]);
        prim.vertices.push_back(pos[static_cast<size_t>(i) * 3 + 1]);
        prim.vertices.push_back(pos[static_cast<size_t>(i) * 3 + 2]);
        const bool hasN = static_cast<int>(nrm.size()) >= (i + 1) * 3;
        prim.vertices.push_back(hasN ? nrm[static_cast<size_t>(i) * 3 + 0] : 0.0f);
        prim.vertices.push_back(hasN ? nrm[static_cast<size_t>(i) * 3 + 1] : 1.0f);
        prim.vertices.push_back(hasN ? nrm[static_cast<size_t>(i) * 3 + 2] : 0.0f);
        prim.vertices.push_back(prim.hasUV ? uv[static_cast<size_t>(i) * 2 + 0] : 0.0f);
        prim.vertices.push_back(prim.hasUV ? uv[static_cast<size_t>(i) * 2 + 1] : 0.0f);
        prim.vertices.push_back(0.0f); // tangent xyzw = 0：着色器用导数重建
        prim.vertices.push_back(0.0f);
        prim.vertices.push_back(0.0f);
        prim.vertices.push_back(0.0f);
    }
    prim.indices = mesh.indices();
    prim.materialIndex = 0;
    s.primitives.push_back(std::move(prim));

    SceneNode root;
    root.name = name;
    root.primitives.push_back(0);
    s.nodes.push_back(root);
    s.roots.push_back(0);
    s.displayName = name;
    s.computeBounds();
    return s;
}