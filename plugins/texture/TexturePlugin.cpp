#include "TexturePlugin.h"

#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QGridLayout>
#include <QImageReader>
#include <QIcon>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

#include "GLViewport.h"
#include "ViewerContext.h"

namespace {
constexpr int kColumnCount = 4;
}

TexturePlugin::TexturePlugin()
{
    // 单次触发防抖定时器：缩略图区域尺寸变化时延迟重排
    m_reloadTimer = new QTimer(this);
    m_reloadTimer->setSingleShot(true);
    m_reloadTimer->setInterval(120);
    connect(m_reloadTimer, &QTimer::timeout, this, &TexturePlugin::loadTextureImages);
}

TexturePlugin::~TexturePlugin() = default;

QWidget* TexturePlugin::createUi()
{
    auto* panel = new QWidget;
    panel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding); // 占满右侧剩余高度
    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(0, 0, 0, 0);

    m_scroll = new QScrollArea;
    m_scroll->setWidgetResizable(true);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* container = new QWidget;
    m_grid = new QGridLayout(container);
    m_grid->setSpacing(6);
    m_grid->setContentsMargins(15, 15, 15, 15);
    for (int c = 0; c < kColumnCount; ++c)
        m_grid->setColumnStretch(c, 1);
    m_scroll->setWidget(container);
    layout->addWidget(m_scroll);

    m_textureDir = QCoreApplication::applicationDirPath() + QStringLiteral("/data/texture");

    // 用 viewport 的 Resize 事件驱动首次加载与缩放重排：
    // 比 QTimer::singleShot(200) 这种"猜布局已经完成"的写法可靠。
    m_scroll->viewport()->installEventFilter(this);
    return panel;
}

bool TexturePlugin::eventFilter(QObject* watched, QEvent* event)
{
    if (m_scroll && watched == m_scroll->viewport() && event->type() == QEvent::Resize)
        m_reloadTimer->start();
    return QObject::eventFilter(watched, event);
}

void TexturePlugin::loadTextureImages()
{
    if (!m_grid || !m_scroll)
        return;

    int viewWidth = m_scroll->viewport()->width();
    if (viewWidth <= 20)
        viewWidth = 300;
    const QMargins margins = m_grid->contentsMargins();
    const int avail = viewWidth - margins.left() - margins.right()
                      - (kColumnCount - 1) * m_grid->spacing();
    const int thumbSize = std::max(64, avail / kColumnCount);
    if (thumbSize == m_thumbSize)
        return; // 尺寸没变：不必重排，更不必重新解码图片

    m_thumbSize = thumbSize;
    m_thumbCache.clear(); // 缓存与尺寸绑定，尺寸变了必须重建

    // 清空旧控件
    m_selectedBtn = nullptr;
    while (QLayoutItem* item = m_grid->takeAt(0)) {
        if (QWidget* w = item->widget())
            w->deleteLater();
        delete item;
    }

    const QDir dir(m_textureDir);
    const QStringList images = dir.entryList(
        {QStringLiteral("*.png"), QStringLiteral("*.jpg"), QStringLiteral("*.jpeg"), QStringLiteral("*.bmp")},
        QDir::Files, QDir::Name);

    for (int slot = 0; slot < images.size(); ++slot) {
        const QString path = dir.absoluteFilePath(images[slot]);

        QPixmap pix;
        auto cached = m_thumbCache.constFind(path);
        if (cached != m_thumbCache.constEnd()) {
            pix = cached.value();
        } else {
            // 直接按缩略图尺寸解码：JPEG 只需反熵编码到目标大小，
            // 比"先解全尺寸图再缩小"快几倍，内存也省一个数量级。
            QImageReader reader(path);
            reader.setAutoTransform(true);
            const QSize original = reader.size();
            QSize target(thumbSize, thumbSize);
            if (original.isValid())
                target = original.scaled(thumbSize, thumbSize, Qt::KeepAspectRatio);
            reader.setScaledSize(target);
            const QImage img = reader.read();
            if (!img.isNull())
                pix = QPixmap::fromImage(img);
            m_thumbCache.insert(path, pix);
        }

        auto* btn = new QPushButton;
        btn->setFixedSize(thumbSize, thumbSize);
        btn->setIcon(QIcon(pix));
        btn->setIconSize(QSize(thumbSize - 8, thumbSize - 8));
        connect(btn, &QPushButton::clicked, this, [this, btn, path] { onTextureClicked(btn, path); });
        m_grid->addWidget(btn, slot / kColumnCount, slot % kColumnCount);

        // 重建控件后恢复选中高亮
        if (path == m_selectedPath) {
            btn->setStyleSheet(QStringLiteral("border:3px solid #ff4400;"));
            m_selectedBtn = btn;
        }
    }
}

void TexturePlugin::onTextureClicked(QPushButton* btn, const QString& path)
{
    if (m_selectedBtn)
        m_selectedBtn->setStyleSheet(QString());
    btn->setStyleSheet(QStringLiteral("border:3px solid #ff4400;"));
    m_selectedBtn = btn;
    m_selectedPath = path;

    m_ctx->appendInfo(QStringLiteral("选中纹理：%1").arg(path));
    if (m_ctx->currentMesh) {
        // 后台解码 + GPU 上传，避免 4K 贴图把 UI 线程卡住
        m_ctx->viewport->setTextureFromPath(path);
        m_ctx->appendInfo(QStringLiteral("纹理已绑定模型：%1")
                              .arg(QFileInfo(m_ctx->currentModelPath).fileName()));
    }
}
