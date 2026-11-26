#include "MainWindow.h"

#include <QApplication>
#include <QCloseEvent>
#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileSystemModel>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSplitter>
#include <QStatusBar>
#include <QThreadPool>
#include <QTreeView>
#include <QVBoxLayout>

#include "Async.h"
#include "GLViewport.h"
#include "GltfScene.h"
#include "ImGuiLayer.h"
#include "Mesh.h"
#include "PluginInterface.h"
#include "SceneEditor.h"
#include "TextureUtils.h"

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent)
{
    setWindowTitle(QStringLiteral("3D Model Viewer Framework"));
    resize(1600, 800);

    m_ctx.mainWindow = this;
    buildLayout();
    createMenus();
    setupEditor();

    m_ctx.appendInfo(QStringLiteral("3D Model Viewer Framework 就绪"));
    m_ctx.appendInfo(QStringLiteral("  - 左键拖拽：旋转视角   右键/中键拖拽：平移   滚轮：缩放"));
    m_ctx.appendInfo(QStringLiteral("  - 左侧文件树点击 .obj / .gltf / .glb，或把模型拖进视口"));
    m_ctx.appendInfo(QStringLiteral("  - F2：显示/隐藏编辑器界面（glTF 场景支持层级、材质、光照、阴影、帧耗时分析）"));
}

MainWindow::~MainWindow()
{
    shutdownPlugins();
    // 后台还有模型/图片在解码时，等它们跑完再销毁 QApplication：
    // 否则工作线程可能在 Qt 的图片插件加载器已析构后还在解码（退出时偶发崩溃）。
    QThreadPool::globalInstance()->waitForDone(2000);
}

void MainWindow::buildLayout()
{
    auto* central = new QWidget(this);
    setCentralWidget(central);
    auto* mainLayout = new QHBoxLayout(central);
    mainLayout->setContentsMargins(4, 4, 4, 4);
    mainLayout->setSpacing(4);

    // ---------- 左：文件树 ----------
    m_fileModel = new QFileSystemModel(this);
    m_fileModel->setRootPath(QDir::currentPath());
    const QString dataDir = TextureUtils::dataDir();
    const QString rootPath = QDir(dataDir).exists() ? dataDir : QDir::currentPath();

    m_treeView = new QTreeView(central);
    m_treeView->setModel(m_fileModel);
    m_treeView->setRootIndex(m_fileModel->index(rootPath));
    for (int i = 1; i < m_fileModel->columnCount(); ++i)
        m_treeView->hideColumn(i);
    m_treeView->setHeaderHidden(true);
    m_treeView->setMinimumWidth(180);
    m_treeView->setMaximumWidth(280);
    connect(m_treeView, &QTreeView::clicked, this, &MainWindow::onTreeClicked);

    // ---------- 中：OpenGL 视口 + 底部信息栏 ----------
    m_ctx.viewport = new GLViewport(central);
    auto* infoDisplay = new QPlainTextEdit(central);
    infoDisplay->setReadOnly(true);
    infoDisplay->setMaximumHeight(110);
    infoDisplay->setPlaceholderText(QStringLiteral("操作提示与加载信息"));
    m_ctx.infoDisplay = infoDisplay;

    auto* centerLayout = new QVBoxLayout;
    centerLayout->setContentsMargins(0, 0, 0, 0);
    centerLayout->setSpacing(2);
    centerLayout->addWidget(m_ctx.viewport, 1);
    centerLayout->addWidget(infoDisplay, 0);

    // ---------- 右：插件扩展区 ----------
    auto* rightScroll = new QScrollArea(central);
    rightScroll->setWidgetResizable(true);
    rightScroll->setMinimumWidth(240);
    rightScroll->setMaximumWidth(420);
    auto* rightHost = new QWidget(rightScroll);
    auto* rightLayout = new QVBoxLayout(rightHost);
    rightLayout->setContentsMargins(4, 4, 4, 4);
    rightLayout->setSpacing(4);
    rightLayout->addStretch(1); // 末尾弹簧：面板从顶部紧凑堆叠
    rightScroll->setWidget(rightHost);
    m_ctx.setPanelHost(rightLayout);

    auto* splitter = new QSplitter(Qt::Horizontal, central);
    splitter->addWidget(m_treeView);
    auto* centerHost = new QWidget(splitter);
    centerHost->setLayout(centerLayout);
    splitter->addWidget(centerHost);
    splitter->addWidget(rightScroll);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setStretchFactor(2, 0);
    splitter->setSizes({220, 1000, 300});

    mainLayout->addWidget(splitter);

    auto* statusBar = new QStatusBar(this);
    statusBar->showMessage(QStringLiteral("就绪"));
    setStatusBar(statusBar);
}

void MainWindow::createMenus()
{
    auto addShortcutAction = [this](QMenu* menu, const QString& text, const QKeySequence& shortcut,
                                    std::function<void()> slot) {
        QAction* action = menu->addAction(text);
        action->setShortcut(shortcut);
        connect(action, &QAction::triggered, this, [slot = std::move(slot)] { slot(); });
        return action;
    };

    QMenu* fileMenu = menuBar()->addMenu(QStringLiteral("文件(&F)"));
    addShortcutAction(fileMenu, QStringLiteral("打开 glTF 场景(&G)..."), QKeySequence("Ctrl+O"),
                      [this] { openGltfDialog(); });
    addShortcutAction(fileMenu, QStringLiteral("保存场景编辑(&S)"), QKeySequence("Ctrl+S"),
                      [this] {
                          if (m_editor)
                              m_editor->save();
                      });
    fileMenu->addSeparator();
    fileMenu->addAction(QStringLiteral("打开文件夹(&O)..."), this, &MainWindow::openFolder);
    fileMenu->addSeparator();
    fileMenu->addAction(QStringLiteral("退出(&X)"), qApp, &QApplication::quit);

    QMenu* viewMenu = menuBar()->addMenu(QStringLiteral("视图(&V)"));
    m_editorAction = viewMenu->addAction(QStringLiteral("编辑器界面(&E)"));
    m_editorAction->setCheckable(true);
    m_editorAction->setChecked(true);
    m_editorAction->setShortcut(QKeySequence("F2"));
    connect(m_editorAction, &QAction::toggled, this, &MainWindow::toggleEditor);
    addShortcutAction(viewMenu, QStringLiteral("聚焦选中物体(&F)"), QKeySequence("F"),
                      [this] {
                          if (m_editor)
                              m_editor->frameSelected();
                      });
    addShortcutAction(viewMenu, QStringLiteral("相机对准当前内容(&C)"), QKeySequence("Home"),
                      [this] { m_ctx.viewport->frameCurrentContent(); });

    QMenu* helpMenu = menuBar()->addMenu(QStringLiteral("帮助(&H)"));
    helpMenu->addAction(QStringLiteral("关于(&A)..."), this, [this] {
        QMessageBox::about(this, QStringLiteral("关于"),
                           QStringLiteral("3D Model Viewer Framework\n\n"
                                          "插件化 3D 查看器内核 + 小型场景渲染器：\n"
                                          "- core/abi      插件 ABI 契约\n"
                                          "- core/model    OBJ 网格 / glTF 场景加载\n"
                                          "- core/render   OpenGL 渲染层（Phong 实验路径、PBR + 阴影贴图场景路径）\n"
                                          "- core/editor   ImGui 编辑器（层级 / 材质 / 光照 / 渲染设置 / 帧耗时）\n"
                                          "- core/shell    主窗口与插件宿主\n"
                                          "- plugins/      各实验插件"));
    });
}

void MainWindow::setupEditor()
{
    m_imgui = std::make_unique<ImGuiLayer>(m_ctx.viewport);
    m_editor = std::make_unique<SceneEditor>(m_ctx.viewport);
    m_editor->setLoadSceneHandler([this](const QString& path) { return loadModel(path); });
    m_editor->setLogHandler([this](const QString& text) { m_ctx.appendInfo(text); });
    m_imgui->setDrawCallback([this] { m_editor->draw(); });
    // 文件对话框会进入嵌套事件循环，不能在 ImGui 的 Begin/End 之间打开：放到 Render 之后
    m_imgui->setPostDrawCallback([this] { m_editor->runPostDrawActions(); });
    connect(m_ctx.viewport, &GLViewport::fileDropped, this, [this](const QString& path) { loadModel(path); });
}

void MainWindow::toggleEditor()
{
    if (!m_imgui || !m_editorAction)
        return;
    m_imgui->setEnabled(m_editorAction->isChecked());
}

void MainWindow::openGltfDialog()
{
    const QString start = QDir::currentPath();
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("打开 glTF 场景"), start, QStringLiteral("glTF 场景 (*.gltf *.glb)"));
    if (!path.isEmpty())
        loadModel(path);
}

void MainWindow::openFolder()
{
    const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("选择要浏览的文件夹"),
                                                          QDir::currentPath());
    if (dir.isEmpty())
        return;
    m_fileModel->setRootPath(dir);
    m_treeView->setRootIndex(m_fileModel->index(dir));
}

void MainWindow::onTreeClicked(const QModelIndex& index)
{
    const QString path = m_fileModel->filePath(index);
    const QFileInfo info(path);
    if (!info.isFile())
        return;
    const QString suffix = info.suffix().toLower();
    if (suffix == QLatin1String("obj") || suffix == QLatin1String("gltf") || suffix == QLatin1String("glb"))
        loadModel(path);
}

void MainWindow::registerPlugin(PluginInterface* plugin)
{
    if (!plugin)
        return;
    plugin->initialize(&m_ctx);
    m_plugins.push_back(plugin);
    if (QWidget* panel = plugin->createUi())
        m_ctx.addPanel(panel);
}

void MainWindow::loadPlugins()
{
    const int count = m_pluginManager.loadPlugins(this);
    m_ctx.appendInfo(QStringLiteral("已加载 %1 个插件").arg(count));
}

bool MainWindow::loadModel(const QString& path, std::function<void(bool ok)> onDone)
{
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile()) {
        m_ctx.appendInfo(QStringLiteral("文件不存在: %1").arg(path));
        if (onDone)
            onDone(false);
        return false;
    }

    const QString suffix = info.suffix().toLower();
    if (suffix == QLatin1String("gltf") || suffix == QLatin1String("glb"))
        return loadGltfScene(path, std::move(onDone));

    const quint64 serial = ++m_loadSerial;
    struct Result {
        std::unique_ptr<Mesh> mesh;
        QString error;
    };
    auto result = std::make_shared<Result>();

    async_util::run(this,
        [path, result] {
            auto mesh = std::make_unique<Mesh>();
            QString error;
            if (mesh->loadFromObj(path, &error))
                result->mesh = std::move(mesh);
            else
                result->error = error;
        },
        [this, result, path, serial, onDone] {
            if (serial != m_loadSerial)
                return; // 已被更新的加载请求取代
            if (!result->mesh) {
                m_ctx.appendInfo(QStringLiteral("加载失败: %1").arg(result->error));
                if (onDone)
                    onDone(false);
                return;
            }
            applyModel(std::move(result->mesh), path);
            if (onDone)
                onDone(true);
        });
    return true;
}

bool MainWindow::loadGltfScene(const QString& path, std::function<void(bool ok)> onDone)
{
    const quint64 serial = ++m_loadSerial;
    struct Result {
        std::shared_ptr<gltf::GltfScene> scene;
        QString error;
        QStringList warnings;
        double milliseconds = 0.0;
    };
    auto result = std::make_shared<Result>();

    // 解析 JSON / 解码 PNG / 计算 CPU 侧切线都不在 GUI 线程做
    async_util::run(this,
        [path, result] {
            QElapsedTimer timer;
            timer.start();
            result->scene = gltf::GltfScene::load(path, &result->error, &result->warnings);
            result->milliseconds = double(timer.nsecsElapsed()) / 1.0e6;
        },
        [this, result, path, serial, onDone] {
            if (serial != m_loadSerial)
                return;
            if (!result->scene) {
                m_ctx.appendInfo(QStringLiteral("glTF 加载失败: %1").arg(result->error));
                // 失败时解析器给出的线索（哪个 buffer / accessor 出问题）也要能看到
                for (const QString& warning : result->warnings)
                    m_ctx.appendInfo(QStringLiteral("  ") + warning);
                if (onDone)
                    onDone(false);
                return;
            }
            applyScene(result->scene, path, result->warnings, result->milliseconds);
            if (onDone)
                onDone(true);
        });
    return true;
}

void MainWindow::applyModel(std::unique_ptr<Mesh> mesh, const QString& path)
{
    // OBJ 与 glTF 场景互斥：先清掉另一条路径，避免两套内容叠在一起画
    m_scene.reset();
    m_ctx.currentScene = nullptr;
    m_ctx.viewport->setScene(nullptr);
    if (m_editor)
        m_editor->setScene(nullptr, QString());

    m_mesh = std::move(mesh);
    m_ctx.currentMesh = m_mesh.get();
    m_ctx.currentModelPath = path;
    m_ctx.viewport->setMesh(m_ctx.currentMesh);

    m_ctx.infoDisplay->setPlainText(QString());
    m_ctx.appendInfo(QStringLiteral("已加载: %1").arg(QFileInfo(path).fileName()));
    m_ctx.appendInfo(QStringLiteral("  顶点: %1    三角形: %2    包围球半径: %3")
                         .arg(m_mesh->vertexCount())
                         .arg(m_mesh->triangleCount())
                         .arg(m_mesh->boundingRadius(), 0, 'f', 3));

    for (PluginInterface* plugin : m_plugins)
        plugin->onModelLoaded();
}

void MainWindow::applyScene(std::shared_ptr<gltf::GltfScene> scene, const QString& path,
                            const QStringList& warnings, double loadMilliseconds)
{
    m_mesh.reset();
    m_ctx.currentMesh = nullptr;
    m_ctx.viewport->setMesh(nullptr);

    m_scene = std::move(scene);
    m_ctx.currentScene = m_scene.get();
    m_ctx.currentModelPath = path;
    m_ctx.viewport->setScene(m_scene);
    if (m_editor)
        m_editor->setScene(m_scene, path, warnings, loadMilliseconds);

    m_ctx.infoDisplay->setPlainText(QString());
    m_ctx.appendInfo(QStringLiteral("已加载 glTF 场景: %1").arg(QFileInfo(path).fileName()));
    m_ctx.appendInfo(QStringLiteral("  节点: %1    网格: %2    材质: %3    贴图: %4")
                         .arg(int(m_scene->nodes().size()))
                         .arg(int(m_scene->meshes().size()))
                         .arg(int(m_scene->materials().size()))
                         .arg(int(m_scene->images().size())));
    m_ctx.appendInfo(QStringLiteral("  顶点: %1    三角形: %2    加载耗时: %3 ms")
                         .arg(m_scene->totalVertices())
                         .arg(m_scene->totalTriangles())
                         .arg(loadMilliseconds, 0, 'f', 1));
    for (const QString& warning : warnings)
        m_ctx.appendInfo(QStringLiteral("  [警告] ") + warning);
    m_ctx.appendInfo(QStringLiteral("  编辑器：F2 显示/隐藏；F 聚焦选中节点；Ctrl+S 保存编辑（写入 .scene.json，不改原模型）"));

    for (PluginInterface* plugin : m_plugins)
        plugin->onModelLoaded();
}

void MainWindow::shutdownPlugins()
{
    if (m_pluginsShutdown)
        return;
    m_pluginsShutdown = true;
    for (PluginInterface* plugin : m_plugins)
        plugin->onDestroy();
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    shutdownPlugins();
    QMainWindow::closeEvent(event);
}

void MainWindow::resizeEvent(QResizeEvent* event)
{
    QMainWindow::resizeEvent(event);
    for (PluginInterface* plugin : m_plugins)
        plugin->onWindowResize();
}
