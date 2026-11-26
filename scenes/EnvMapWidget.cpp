#include "EnvMapWidget.h"

#include <QActionGroup>
#include <QContextMenuEvent>
#include <QFileInfo>
#include <QKeyEvent>
#include <QLabel>
#include <QMatrix4x4>
#include <QMenu>
#include <QMouseEvent>
#include <QOpenGLShaderProgram>
#include <QWheelEvent>
#include <QtMath>

#include <memory>

#include "CubeMapBaker.h"
#include "GlProgram.h"
#include "Primitives.h"
#include "TextureUtils.h"
#include "Async.h"

namespace {

// ---------------- 物体着色器：环境映射 ----------------
const char* kObjVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
uniform mat4 uModel;
uniform mat4 uViewProj;
uniform mat3 uNormalMat;
out vec3 vWorldPos;
out vec3 vNormal;
void main()
{
    vec4 world = uModel * vec4(aPos, 1.0);
    vWorldPos = world.xyz;
    vNormal = uNormalMat * aNormal;   // 法线变换到世界坐标
    gl_Position = uViewProj * world;
}
)GLSL";

const char* kObjFrag = R"GLSL(
#version 330 core
in vec3 vWorldPos;
in vec3 vNormal;
uniform samplerCube uEnv;
uniform vec3 uEye;
uniform int uMode;        // 0 反射  1 折射  2 菲涅耳（反射+折射）
uniform float uEta;       // 折射率之比 n1/n2（空气→玻璃 = 1/1.52）
uniform vec3 uTint;
out vec4 fragColor;
void main()
{
    vec3 I = normalize(vWorldPos - uEye);   // 入射方向：从眼睛指向表面点
    vec3 N = normalize(vNormal);
    vec3 reflColor = texture(uEnv, reflect(I, N)).rgb;          // R = I - 2(N·I)N
    vec3 refrColor = texture(uEnv, refract(I, N, uEta)).rgb;    // 斯涅尔定律
    vec3 color;
    if (uMode == 0) {
        color = reflColor;
    } else if (uMode == 1) {
        color = refrColor;
    } else {
        // Schlick 近似：掠射角处反射更强
        float F0 = 0.04;
        float F = F0 + (1.0 - F0) * pow(1.0 - max(dot(-I, N), 0.0), 5.0);
        color = mix(refrColor, reflColor, F);
    }
    fragColor = vec4(color * uTint, 1.0);
}
)GLSL";

constexpr float kMinDist = 2.2f;
constexpr float kMaxDist = 40.0f;

} // namespace

EnvMapWidget::EnvMapWidget(QWidget* parent) : QOpenGLWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(640, 400);
    setWindowTitle(QStringLiteral("任务2：环境映射 —— 天空盒 + 反射球（右键菜单）"));

    // 默认全景图：优先 rooitou_park，否则取目录中的第一张
    const QStringList panos = TextureUtils::listImages(envDir());
    for (const QString& p : panos)
        if (QFileInfo(p).completeBaseName() == QLatin1String("rooitou_park"))
            m_panoPath = p;
    if (m_panoPath.isEmpty() && !panos.isEmpty())
        m_panoPath = panos.first();

    m_hud = new QLabel(this);
    m_hud->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_hud->setStyleSheet(QStringLiteral(
        "QLabel{background:rgba(0,0,0,150);color:#f0f0f0;padding:8px;border-radius:6px;"
        "font-family:'Microsoft YaHei';font-size:13px;}"));
    m_hud->move(10, 10);

    // 立方体自转动画：只在可见时运行
    m_timer.setInterval(16);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        const float dt = qMin(0.1f, m_clock.restart() / 1000.0f);
        if (m_spinCube && m_showCube) {
            m_cubeAngle += 40.0f * dt;
            update();
        }
    });
    m_clock.start();

    updateHud();
}

EnvMapWidget::~EnvMapWidget()
{
    makeCurrent();
    if (m_envTex)
        glDeleteTextures(1, &m_envTex);
    m_sphere.destroy();
    m_cube.destroy();
    m_skybox.destroy();
    m_objProg.reset();
    doneCurrent();
}

QString EnvMapWidget::materialName(Material m)
{
    switch (m) {
    case Reflect: return QStringLiteral("镜面反射");
    case Refract: return QStringLiteral("玻璃折射");
    case Fresnel: return QStringLiteral("菲涅耳（反射+折射）");
    default:      return {};
    }
}

QString EnvMapWidget::envDir()
{
    return TextureUtils::dataDir() + QStringLiteral("/env");
}

// ============================================================
// 对外接口
// ============================================================

void EnvMapWidget::setPanorama(const QString& path)
{
    m_panoPath = path;
    if (isValid())
        loadPanorama(path);
    else
        m_panoSerial++; // 尚未初始化，initializeGL 会按 m_panoPath 加载
    updateHud();
    update();
}

void EnvMapWidget::setCubeVisible(bool on)
{
    m_showCube = on;
    updateHud();
    update();
}

void EnvMapWidget::setCubeSpinning(bool on)
{
    m_spinCube = on;
    updateHud();
}

void EnvMapWidget::setMaterial(Material m)
{
    m_material = m;
    updateHud();
    update();
}

void EnvMapWidget::setDistance(float d)
{
    m_distance = qBound(kMinDist, d, kMaxDist);
    updateHud();
    update();
}

void EnvMapWidget::resetView()
{
    m_yaw = 20.0f;
    m_pitch = 10.0f;
    setDistance(6.0f);
}

// ============================================================
// OpenGL
// ============================================================

void EnvMapWidget::initializeGL()
{
    initializeOpenGLFunctions();
    glClearColor(0.1f, 0.1f, 0.12f, 1.0f);
    glEnable(GL_DEPTH_TEST);

    m_objProg = GlProgram::create(kObjVert, kObjFrag);

    const Primitives::MeshData sphere = Primitives::makeSphere(1.0f, 96, 48);
    m_sphere.uploadInterleaved(this, sphere.vertices.data(),
                               int(sphere.vertices.size() / Primitives::MeshData::kStride),
                               sphere.indices.data(), int(sphere.indices.size()));
    const Primitives::MeshData cube = Primitives::makeCube(0.75f);
    m_cube.uploadInterleaved(this, cube.vertices.data(),
                             int(cube.vertices.size() / Primitives::MeshData::kStride),
                             cube.indices.data(), int(cube.indices.size()));
    m_skybox.initialize(this);

    loadPanorama(m_panoPath);
}

void EnvMapWidget::loadPanorama(const QString& path)
{
    const quint64 serial = ++m_panoSerial;
    auto image = std::make_shared<QImage>();
    async_util::run(this,
        [path, image] { *image = QImage(path); },
        [this, image, serial] {
            if (serial != m_panoSerial)
                return; // 已被更新的全景图取代
            makeCurrent();
            if (m_envTex) {
                glDeleteTextures(1, &m_envTex);
                m_envTex = 0;
            }
            if (!image->isNull()) {
                // GPU 烘焙（约几毫秒）；失败时退回 CPU 逐像素重采样
                m_envTex = CubeMapBaker::bake(this, *image, 1024);
                if (!m_envTex)
                    m_envTex = TextureUtils::createCubeMapFromPanorama(this, *image, 1024);
            }
            doneCurrent();
            update();
        });
}

void EnvMapWidget::paintGL()
{
    glEnable(GL_DEPTH_TEST);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (!m_envTex)
        return;

    QMatrix4x4 proj;
    proj.perspective(60.0f, height() > 0 ? float(width()) / float(height()) : 1.0f, 0.1f, 200.0f);
    const QVector3D eye = eyePosition();
    QMatrix4x4 view;
    view.lookAt(eye, QVector3D(0, 0, 0), QVector3D(0, 1, 0));

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_CUBE_MAP, m_envTex);

    // ① 物体：显示立方体时球在左、立方体在右；否则球居中
    QMatrix4x4 sphereModel;
    if (m_showCube)
        sphereModel.translate(-1.4f, 0.0f, 0.0f);
    const QVector3D tint = m_material == Reflect ? QVector3D(0.95f, 0.95f, 0.95f)
                                                 : QVector3D(0.92f, 0.97f, 1.0f);
    drawObject(m_sphere, sphereModel, view, proj, eye, tint);

    if (m_showCube) {
        QMatrix4x4 cubeModel;
        cubeModel.translate(1.5f, 0.0f, 0.0f);
        cubeModel.rotate(m_cubeAngle, 0.3f, 1.0f, 0.2f);
        drawObject(m_cube, cubeModel, view, proj, eye, tint);
    }

    // ② 天空盒最后画（深度恒为 1，只填补物体以外的像素）
    m_skybox.draw(this, proj, view, m_envTex);

    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
}

void EnvMapWidget::drawObject(GlMesh& mesh, const QMatrix4x4& model, const QMatrix4x4& view,
                              const QMatrix4x4& proj, const QVector3D& eye, const QVector3D& tint)
{
    if (!m_objProg)
        return;
    m_objProg->bind();
    m_objProg->setUniformValue("uModel", model);
    m_objProg->setUniformValue("uViewProj", proj * view);
    m_objProg->setUniformValue("uNormalMat", model.normalMatrix());
    m_objProg->setUniformValue("uEye", eye);
    m_objProg->setUniformValue("uMode", int(m_material));
    m_objProg->setUniformValue("uEta", 1.0f / 1.52f);
    m_objProg->setUniformValue("uTint", tint);
    m_objProg->setUniformValue("uEnv", 0);
    mesh.bind();
    mesh.draw(this, GL_TRIANGLES);
    mesh.release(this);
    m_objProg->release();
}

QVector3D EnvMapWidget::eyePosition() const
{
    const float y = qDegreesToRadians(m_yaw);
    const float p = qDegreesToRadians(m_pitch);
    return QVector3D(qCos(p) * qSin(y), qSin(p), qCos(p) * qCos(y)) * m_distance;
}

void EnvMapWidget::showEvent(QShowEvent* e)
{
    m_timer.start();
    m_clock.start();
    QOpenGLWidget::showEvent(e);
}

void EnvMapWidget::hideEvent(QHideEvent* e)
{
    m_timer.stop();
    QOpenGLWidget::hideEvent(e);
}

// ============================================================
// 交互
// ============================================================

void EnvMapWidget::keyPressEvent(QKeyEvent* e)
{
    const QStringList panos = TextureUtils::listImages(envDir());
    const int k = e->key();
    if (k == Qt::Key_Plus || k == Qt::Key_Equal || k == Qt::Key_W) {
        setDistance(m_distance * 0.9f);              // 物体拉近
    } else if (k == Qt::Key_Minus || k == Qt::Key_S) {
        setDistance(m_distance / 0.9f);              // 物体推远
    } else if (k == Qt::Key_Left) {
        m_yaw -= 5; update();
    } else if (k == Qt::Key_Right) {
        m_yaw += 5; update();
    } else if (k == Qt::Key_Up) {
        m_pitch = qMin(85.0f, m_pitch + 5); update();
    } else if (k == Qt::Key_Down) {
        m_pitch = qMax(-85.0f, m_pitch - 5); update();
    } else if (k == Qt::Key_C) {
        setCubeVisible(!m_showCube);
    } else if (k == Qt::Key_R) {
        setCubeSpinning(!m_spinCube);
    } else if (k == Qt::Key_M) {
        setMaterial(Material((m_material + 1) % MaterialCount));
    } else if (k >= Qt::Key_1 && k <= Qt::Key_9 && k - Qt::Key_1 < panos.size()) {
        setPanorama(panos[k - Qt::Key_1]);
    } else if (k == Qt::Key_Space) {
        resetView();
    } else if (k == Qt::Key_Escape && isWindow()) {
        close();
    }
    QOpenGLWidget::keyPressEvent(e);
}

void EnvMapWidget::mousePressEvent(QMouseEvent* e)
{
    m_lastMouse = e->pos();
    m_rightDragged = false;
    setFocus();
}

void EnvMapWidget::mouseReleaseEvent(QMouseEvent* e)
{
    QOpenGLWidget::mouseReleaseEvent(e);
}

void EnvMapWidget::mouseMoveEvent(QMouseEvent* e)
{
    const QPoint d = e->pos() - m_lastMouse;
    m_lastMouse = e->pos();
    if (e->buttons() & Qt::LeftButton) {
        // 左键拖动：绕物体环视（天空盒随之旋转，反射内容同步变化）
        m_yaw -= d.x() * 0.4f;
        m_pitch = qBound(-85.0f, m_pitch + d.y() * 0.4f, 85.0f);
        update();
    } else if (e->buttons() & Qt::RightButton) {
        // 右键上下拖动：物体远近
        if (qAbs(d.y()) > 0)
            m_rightDragged = true;
        setDistance(m_distance * qPow(1.01, d.y()));
    }
}

void EnvMapWidget::wheelEvent(QWheelEvent* e)
{
    // 滚轮：物体远近（向前滚拉近）
    setDistance(m_distance * qPow(0.9, e->angleDelta().y() / 120.0));
    e->accept();
}

void EnvMapWidget::contextMenuEvent(QContextMenuEvent* e)
{
    if (m_rightDragged) { // 刚刚是右键拖动调整远近，不弹菜单
        m_rightDragged = false;
        return;
    }
    QMenu menu(this);

    QAction* cube = menu.addAction(QStringLiteral("显示立方体\tC"));
    cube->setCheckable(true);
    cube->setChecked(m_showCube);
    connect(cube, &QAction::toggled, this, &EnvMapWidget::setCubeVisible);

    QAction* spin = menu.addAction(QStringLiteral("立方体自转\tR"));
    spin->setCheckable(true);
    spin->setChecked(m_spinCube);
    connect(spin, &QAction::toggled, this, &EnvMapWidget::setCubeSpinning);

    QMenu* matMenu = menu.addMenu(QStringLiteral("表面材质"));
    auto* matGroup = new QActionGroup(matMenu);
    for (int i = 0; i < MaterialCount; ++i) {
        QAction* a = matMenu->addAction(materialName(Material(i)));
        a->setCheckable(true);
        a->setChecked(i == m_material);
        matGroup->addAction(a);
        connect(a, &QAction::triggered, this, [this, i] { setMaterial(Material(i)); });
    }

    QMenu* panoMenu = menu.addMenu(QStringLiteral("环境全景图"));
    auto* panoGroup = new QActionGroup(panoMenu);
    const QStringList panos = TextureUtils::listImages(envDir());
    for (int i = 0; i < panos.size(); ++i) {
        const QString path = panos[i];
        QAction* a = panoMenu->addAction(QStringLiteral("%1\t%2").arg(QFileInfo(path).completeBaseName()).arg(i + 1));
        a->setCheckable(true);
        a->setChecked(path == m_panoPath);
        panoGroup->addAction(a);
        connect(a, &QAction::triggered, this, [this, path] { setPanorama(path); });
    }

    menu.addSeparator();
    connect(menu.addAction(QStringLiteral("物体拉近\t+")), &QAction::triggered, this,
            [this] { setDistance(m_distance * 0.8f); });
    connect(menu.addAction(QStringLiteral("物体推远\t-")), &QAction::triggered, this,
            [this] { setDistance(m_distance / 0.8f); });
    connect(menu.addAction(QStringLiteral("复位视角\tSpace")), &QAction::triggered, this, &EnvMapWidget::resetView);

    menu.exec(e->globalPos());
}

void EnvMapWidget::updateHud()
{
    m_hud->setText(QStringLiteral(
        "<b style='color:#80deea;font-size:15px'>环境映射：%1</b><br>"
        "全景图：%2<br>立方体：%3　自转：%4　物体距离：%5<br>"
        "<span style='color:#aaa'>右键：菜单　滚轮 / 右键上下拖 / +-：物体远近<br>"
        "左键拖动 / 方向键：环视　C：立方体　M：材质　R：自转　1~9：全景图　空格：复位</span>")
        .arg(materialName(m_material),
             m_panoPath.isEmpty() ? QStringLiteral("（data/env 中没有全景图）")
                                  : QFileInfo(m_panoPath).completeBaseName(),
             m_showCube ? QStringLiteral("显示") : QStringLiteral("隐藏"),
             m_spinCube ? QStringLiteral("开") : QStringLiteral("关"))
        .arg(m_distance, 0, 'f', 1));
    m_hud->adjustSize();
}
