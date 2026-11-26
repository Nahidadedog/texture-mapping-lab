#include "Scene.h"

#include <algorithm>
#include <cmath>

void Scene::updateWorldTransformRecursive(int nodeIndex, const QMatrix4x4& parentMatrix)
{
    SceneNode& node = nodes[static_cast<size_t>(nodeIndex)];
    QMatrix4x4 local;
    local.translate(node.translation);
    local.rotate(node.rotation);
    local.scale(node.scale);
    node.world = parentMatrix * local;
    for (int child : node.children)
        updateWorldTransformRecursive(child, node.world);
}

void Scene::updateWorldTransforms()
{
    m_activeNodes.assign(nodes.size(), 0);
    for (int root : roots)
        markActiveRecursive(root);
    for (int root : roots)
        updateWorldTransformRecursive(root, QMatrix4x4());
}

void Scene::markActiveRecursive(int nodeIndex)
{
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(nodes.size()))
        return;
    if (m_activeNodes[static_cast<size_t>(nodeIndex)])
        return;
    m_activeNodes[static_cast<size_t>(nodeIndex)] = 1;
    for (int child : nodes[static_cast<size_t>(nodeIndex)].children)
        markActiveRecursive(child);
}

bool Scene::nodeActive(int nodeIndex) const
{
    if (m_activeNodes.empty())
        return true;
    return nodeIndex >= 0 && nodeIndex < static_cast<int>(m_activeNodes.size())
           && m_activeNodes[static_cast<size_t>(nodeIndex)] != 0;
}

void Scene::computeBounds()
{
    QVector3D minP, maxP;
    bool first = true;
    for (size_t nodeIndex = 0; nodeIndex < nodes.size(); ++nodeIndex) {
        const SceneNode& node = nodes[nodeIndex];
        if (!nodeActive(static_cast<int>(nodeIndex)))
            continue;
        for (int meshIndex : node.meshes) {
            if (meshIndex < 0 || meshIndex >= static_cast<int>(meshes.size()))
                continue;
            const SceneMesh& mesh = meshes[static_cast<size_t>(meshIndex)];
            for (int corner = 0; corner < 8; ++corner) {
                const QVector3D p((corner & 1) ? mesh.aabbMax.x() : mesh.aabbMin.x(),
                                  (corner & 2) ? mesh.aabbMax.y() : mesh.aabbMin.y(),
                                  (corner & 4) ? mesh.aabbMax.z() : mesh.aabbMin.z());
                const QVector3D world = node.world.map(p);
                if (first) {
                    minP = maxP = world;
                    first = false;
                } else {
                    minP.setX(std::min(minP.x(), world.x()));
                    minP.setY(std::min(minP.y(), world.y()));
                    minP.setZ(std::min(minP.z(), world.z()));
                    maxP.setX(std::max(maxP.x(), world.x()));
                    maxP.setY(std::max(maxP.y(), world.y()));
                    maxP.setZ(std::max(maxP.z(), world.z()));
                }
            }
        }
    }
    if (first) {
        minP = QVector3D(-1.0f, -1.0f, -1.0f);
        maxP = QVector3D(1.0f, 1.0f, 1.0f);
    }
    if ((maxP - minP).lengthSquared() < 1e-8f) {
        minP -= QVector3D(0.5f, 0.5f, 0.5f);
        maxP += QVector3D(0.5f, 0.5f, 0.5f);
    }
    boundsMin = minP;
    boundsMax = maxP;
}

float Scene::radius() const
{
    return std::max((boundsMax - boundsMin).length() * 0.5f, 1e-3f);
}

int Scene::triangleCount() const
{
    int total = 0;
    for (const SceneMesh& mesh : meshes)
        total += mesh.triangleCount();
    return total;
}

int Scene::vertexCount() const
{
    int total = 0;
    for (const SceneMesh& mesh : meshes)
        total += mesh.vertexCount();
    return total;
}

bool Scene::nodeVisibleInHierarchy(int nodeIndex) const
{
    int index = nodeIndex;
    while (index >= 0 && index < static_cast<int>(nodes.size())) {
        if (!nodes[static_cast<size_t>(index)].visible)
            return false;
        index = nodes[static_cast<size_t>(index)].parent;
    }
    return true;
}

QVector3D Scene::nodeWorldCenter(int nodeIndex) const
{
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(nodes.size()))
        return center();
    QVector3D minP, maxP;
    bool first = true;
    const SceneNode& node = nodes[static_cast<size_t>(nodeIndex)];
    for (int meshIndex : node.meshes) {
        if (meshIndex < 0 || meshIndex >= static_cast<int>(meshes.size()))
            continue;
        const SceneMesh& mesh = meshes[static_cast<size_t>(meshIndex)];
        for (int corner = 0; corner < 8; ++corner) {
            const QVector3D p((corner & 1) ? mesh.aabbMax.x() : mesh.aabbMin.x(),
                              (corner & 2) ? mesh.aabbMax.y() : mesh.aabbMin.y(),
                              (corner & 4) ? mesh.aabbMax.z() : mesh.aabbMin.z());
            const QVector3D world = node.world.map(p);
            if (first) {
                minP = maxP = world;
                first = false;
            } else {
                minP.setX(std::min(minP.x(), world.x()));
                minP.setY(std::min(minP.y(), world.y()));
                minP.setZ(std::min(minP.z(), world.z()));
                maxP.setX(std::max(maxP.x(), world.x()));
                maxP.setY(std::max(maxP.y(), world.y()));
                maxP.setZ(std::max(maxP.z(), world.z()));
            }
        }
    }
    return first ? center() : (minP + maxP) * 0.5f;
}

float Scene::nodeWorldRadius(int nodeIndex) const
{
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(nodes.size()))
        return radius();
    const SceneNode& node = nodes[static_cast<size_t>(nodeIndex)];
    float r = 0.0f;
    for (int meshIndex : node.meshes) {
        if (meshIndex < 0 || meshIndex >= static_cast<int>(meshes.size()))
            continue;
        const SceneMesh& mesh = meshes[static_cast<size_t>(meshIndex)];
        for (int corner = 0; corner < 8; ++corner) {
            const QVector3D p((corner & 1) ? mesh.aabbMax.x() : mesh.aabbMin.x(),
                              (corner & 2) ? mesh.aabbMax.y() : mesh.aabbMin.y(),
                              (corner & 4) ? mesh.aabbMax.z() : mesh.aabbMin.z());
            r = std::max(r, (node.world.map(p) - nodeWorldCenter(nodeIndex)).length());
        }
    }
    return std::max(r, 0.01f);
}
