#include "MainWindow.h"

#include <QCoreApplication>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QMimeData>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QTreeView>
#include <QUrl>
#include <QVBoxLayout>

#include "GLViewport.h"
#include "GltfLoader.h"
#include "Mesh.h"
#include "PluginInterface.h"
#include "Scene.h"

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent)
{
    setWindowTitle(QStringLiteral("3D 渲染器 / 场景编辑器"));
    resize(1600, 800);
    setAcceptDrops(true);

    m_ctx.mainWindow = this;

    buildLayout();
    createMenus();
}

MainWindow::~MainWindow() = default;

void MainWindow::buildLayout()
{
    auto* central = new QWidget(this);
    setCentralWidget(central);
    auto* mainLayout = new QVBoxLayout(central);
    mainLayout->setSpacing(4);

    auto* splitter = new QSplitter(Qt::Horizontal);
    mainLayout->addWidget(splitter, 8);

    auto* info = new QPlainTextEdit;
    info->setReadOnly(true);
    info->setMaximumHeight(160);
    mainLayout->addWidget(info, 1);
    m_ctx.infoDisplay = info;

    // 左侧文件树：OBJ / glTF / GLB
    m_treeView = new QTreeView;
    m_fileModel = new QFileSystemModel(this);
    m_fileModel->setFilter(QDir::NoDotAndDotDot | QDir::AllDirs | QDir::Files);
    m_fileModel->setNameFilters({QStringLiteral("*.obj"), QStringLiteral("*.gltf"), QStringLiteral("*.glb")});
    m_fileModel->setNameFilterDisables(false);
    m_treeView->setModel(m_fileModel);
    for (int col = 1; col < m_fileModel->columnCount(); ++col)
        m_treeView->hideColumn(col);
    // 默认打开程序目录下的 data/（同时可见 obj 与 gltf 示例），不存在时显示整个文件系统
    const QString dataDir = QCoreApplication::applicationDirPath() + QStringLiteral("/data");
    const QString objDir = dataDir + QStringLiteral("/obj");
    const QString rootDir = QDir(dataDir).exists() ? dataDir : (QDir(objDir).exists() ? objDir : QString());
    m_treeView->setRootIndex(m_fileModel->setRootPath(rootDir));
    connect(m_treeView, &QTreeView::clicked, this, &MainWindow::onTreeClicked);
    splitter->addWidget(m_treeView);

    // 中间 OpenGL 视口（内置 ImGui 编辑器）
    auto* viewport = new GLViewport;
    viewport->setViewerContext(&m_ctx);
    m_ctx.viewport = viewport;
    splitter->addWidget(viewport);

    // 右侧：插件统一挂载容器
    auto* rightContainer = new QWidget;
    auto* rightLayout = new QVBoxLayout(rightContainer);
    rightLayout->setSpacing(8);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->addStretch(1); // 面板自上而下堆叠
    m_ctx.rightPanelLayout = rightLayout;
    splitter->addWidget(rightContainer);

    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 6);
    splitter->setStretchFactor(2, 2);
    splitter->setSizes({480, 960, 320}); // 初始比例 3:6:2，防止空容器塌缩
}

void MainWindow::createMenus()
{
    QMenu* fileMenu = menuBar()->addMenu(QStringLiteral("File"));
    QAction* openModel = fileMenu->addAction(QStringLiteral("Open Model..."));
    connect(openModel, &QAction::triggered, this, &MainWindow::openModelDialog);
    QAction* openFolder = fileMenu->addAction(QStringLiteral("Open Folder"));
    connect(openFolder, &QAction::triggered, this, &MainWindow::openFolder);
    fileMenu->addSeparator();
    QAction* exitAction = fileMenu->addAction(QStringLiteral("Exit"));
    connect(exitAction, &QAction::triggered, this, &QWidget::close);
}

void MainWindow::registerPlugin(PluginInterface* plugin)
{
    plugin->initialize(&m_ctx);
    m_ctx.plugins.append(plugin);
    if (QWidget* panel = plugin->createUi()) {
        // 面板声明纵向 Expanding（如缩略图列表）时分到剩余高度，否则按自身高度紧凑堆叠
        const bool expand = panel->sizePolicy().verticalPolicy() & QSizePolicy::ExpandFlag;
        m_ctx.rightPanelLayout->insertWidget(m_ctx.rightPanelLayout->count() - 1, panel, expand ? 100 : 0);
    }
}

void MainWindow::openFolder()
{
    const QString folder = QFileDialog::getExistingDirectory(this, QStringLiteral("Open Folder"));
    if (folder.isEmpty())
        return;
    m_treeView->setRootIndex(m_fileModel->setRootPath(folder));
}

void MainWindow::openModelDialog()
{
    const QString baseDir = m_ctx.dataPath(QStringLiteral("gltf"));
    const QString file = QFileDialog::getOpenFileName(
        this, QStringLiteral("打开模型"), QDir(baseDir).exists() ? baseDir : QDir::homePath(),
        QStringLiteral("3D 模型 (*.gltf *.glb *.obj)"));
    if (!file.isEmpty())
        loadModel(file);
}

void MainWindow::onTreeClicked(const QModelIndex& index)
{
    const QString path = m_fileModel->filePath(index);
    if (QFileInfo(path).isFile() && isSupportedModel(path))
        loadModel(path);
}

bool MainWindow::isSupportedModel(const QString& path)
{
    return path.endsWith(QLatin1String(".obj"), Qt::CaseInsensitive)
           || path.endsWith(QLatin1String(".gltf"), Qt::CaseInsensitive)
           || path.endsWith(QLatin1String(".glb"), Qt::CaseInsensitive);
}

bool MainWindow::loadModel(const QString& path)
{
    if (path.endsWith(QLatin1String(".gltf"), Qt::CaseInsensitive)
        || path.endsWith(QLatin1String(".glb"), Qt::CaseInsensitive))
        return loadScene(path);
    return loadObj(path);
}

bool MainWindow::loadObj(const QString& path)
{
    auto mesh = std::make_unique<Mesh>();
    QString error;
    if (!mesh->loadFromObj(path, &error)) {
        m_ctx.appendInfo(QStringLiteral("模型加载失败: %1\n%2").arg(path, error));
        return false;
    }

    if (m_ctx.viewport)
        m_ctx.viewport->setScene(nullptr);
    m_scene.reset();
    m_mesh = std::move(mesh);
    m_ctx.currentMesh = m_mesh.get();
    m_ctx.currentScene = nullptr;
    m_ctx.currentModelPath = path;
    m_ctx.viewport->setMesh(m_ctx.currentMesh);

    m_ctx.infoDisplay->setPlainText(QStringLiteral("OBJ File: %1\nVertices: %2\nFaces: %3")
                                        .arg(path)
                                        .arg(m_mesh->vertexCount())
                                        .arg(m_mesh->triangleCount()));
    setWindowTitle(QStringLiteral("3D 渲染器 / 场景编辑器 — %1").arg(QFileInfo(path).fileName()));

    for (PluginInterface* plugin : m_ctx.plugins)
        plugin->onModelLoaded();
    return true;
}

bool MainWindow::loadScene(const QString& path)
{
    auto scene = std::make_unique<Scene>();
    QString error;
    QElapsedTimer timer;
    timer.start();
    if (!GltfLoader::load(path, scene.get(), &error)) {
        m_ctx.appendInfo(QStringLiteral("glTF 加载失败: %1\n%2").arg(path, error));
        return false;
    }
    const qint64 elapsedMs = timer.elapsed();

    if (m_ctx.viewport)
        m_ctx.viewport->setScene(nullptr);
    m_mesh.reset();
    m_scene = std::move(scene);
    m_ctx.currentMesh = nullptr;
    m_ctx.currentScene = m_scene.get();
    m_ctx.currentModelPath = path;
    m_ctx.viewport->setScene(m_ctx.currentScene);

    m_ctx.infoDisplay->setPlainText(
        QStringLiteral("glTF 场景: %1\n节点: %2   网格: %3   材质: %4   纹理: %5\n"
                       "三角面: %6   灯光: %7   加载耗时: %8 ms")
            .arg(path)
            .arg(m_scene->nodes.size())
            .arg(m_scene->meshes.size())
            .arg(m_scene->materials.size())
            .arg(m_scene->textures.size())
            .arg(m_scene->triangleCount())
            .arg(m_scene->lights.size())
            .arg(elapsedMs));
    setWindowTitle(QStringLiteral("3D 渲染器 / 场景编辑器 — %1").arg(QFileInfo(path).fileName()));

    for (PluginInterface* plugin : m_ctx.plugins)
        plugin->onModelLoaded();
    return true;
}

void MainWindow::closeModel()
{
    if (m_ctx.viewport) {
        m_ctx.viewport->setScene(nullptr);
        m_ctx.viewport->setMesh(nullptr);
    }
    m_scene.reset();
    m_mesh.reset();
    m_ctx.currentMesh = nullptr;
    m_ctx.currentScene = nullptr;
    m_ctx.currentModelPath.clear();
    if (m_ctx.infoDisplay)
        m_ctx.infoDisplay->clear();
    setWindowTitle(QStringLiteral("3D 渲染器 / 场景编辑器"));
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event)
{
    if (!event->mimeData()->hasUrls())
        return;
    for (const QUrl& url : event->mimeData()->urls()) {
        if (url.isLocalFile() && isSupportedModel(url.toLocalFile())) {
            event->acceptProposedAction();
            return;
        }
    }
}

void MainWindow::dropEvent(QDropEvent* event)
{
    for (const QUrl& url : event->mimeData()->urls()) {
        if (url.isLocalFile() && isSupportedModel(url.toLocalFile())) {
            loadModel(url.toLocalFile());
            event->acceptProposedAction();
            return;
        }
    }
}

void MainWindow::resizeEvent(QResizeEvent* event)
{
    QMainWindow::resizeEvent(event);
    for (PluginInterface* plugin : m_ctx.plugins)
        plugin->onWindowResize();
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    for (PluginInterface* plugin : m_ctx.plugins)
        plugin->onDestroy();
    event->accept();
}
