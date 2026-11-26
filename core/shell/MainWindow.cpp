#include "MainWindow.h"

#include <QApplication>
#include <QCloseEvent>
#include <QDir>
#include <QFileDialog>
#include <QFileSystemModel>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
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

#include "GLViewport.h"
#include "Mesh.h"
#include "PluginInterface.h"
#include "TextureUtils.h"
#include "Async.h"

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent)
{
    setWindowTitle(QStringLiteral("3D Model Viewer Framework"));
    resize(1600, 800);

    m_ctx.mainWindow = this;
    buildLayout();
    createMenus();

    m_ctx.appendInfo(QStringLiteral("3D Model Viewer Framework 就绪"));
    m_ctx.appendInfo(QStringLiteral("  - 左键拖拽：旋转视角"));
    m_ctx.appendInfo(QStringLiteral("  - 右键/中键拖拽：平移"));
    m_ctx.appendInfo(QStringLiteral("  - 滚轮：缩放"));
    m_ctx.appendInfo(QStringLiteral("  - 左侧文件树点击 .obj 文件加载模型"));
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
    QMenu* fileMenu = menuBar()->addMenu(QStringLiteral("文件(&F)"));
    fileMenu->addAction(QStringLiteral("打开文件夹(&O)..."), this, &MainWindow::openFolder);
    fileMenu->addSeparator();
    fileMenu->addAction(QStringLiteral("退出(&X)"), qApp, &QApplication::quit);

    QMenu* helpMenu = menuBar()->addMenu(QStringLiteral("帮助(&H)"));
    helpMenu->addAction(QStringLiteral("关于(&A)..."), this, [this] {
        QMessageBox::about(this, QStringLiteral("关于"),
                           QStringLiteral("3D Model Viewer Framework\n\n"
                                          "插件化 3D 查看器内核：\n"
                                          "- core/abi      插件 ABI 契约\n"
                                          "- core/model    OBJ 网格加载\n"
                                          "- core/render   OpenGL 渲染层\n"
                                          "- core/shell    主窗口与插件宿主\n"
                                          "- plugins/      各实验插件"));
    });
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
    if (info.isFile() && info.suffix().compare(QStringLiteral("obj"), Qt::CaseInsensitive) == 0)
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

void MainWindow::applyModel(std::unique_ptr<Mesh> mesh, const QString& path)
{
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
