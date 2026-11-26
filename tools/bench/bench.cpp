// viewer_bench：重构前后性能对比 + GPU 烘焙正确性校验（控制台程序）。
//
// 测四件事（都在程序真正走的代码路径上）：
//   1. OBJ 解析：基线解析器（legacy_obj.cpp，重构前原样代码） vs 新的 Mesh::loadFromObj
//   2. 全景图 -> 立方体贴图：CPU 逐像素重采样 vs GPU FBO 烘焙（CubeMapBaker）
//      同时把 GPU 结果读回来和 CPU 结果逐像素比较，验证方向映射没写反
//   3. mipmap 链：CPU 逐层缩放 vs glGenerateMipmap
//   4. 纹理缩略图：整图解码再缩放 vs QImageReader 按目标尺寸解码
//
// 用法：viewer_bench [输出目录]（默认 <exe 所在目录>/bench_out）
// 需要 Qt 的 windows 平台插件（和 viewer3d.exe 一样由 windeployqt 部署）。

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QOpenGLContext>
#include <QOpenGLFunctions_3_3_Core>
#include <QOffscreenSurface>
#include <QSurfaceFormat>
#include <QTextStream>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>

#include "CubeMapBaker.h"
#include "GlTexture.h"
#include "Mesh.h"
#include "legacy_obj.h"

#ifdef Q_OS_WIN
#define NOMINMAX // windows.h 的 min/max 宏会打断 std::min / std::max
#include <windows.h>
#endif

namespace {

struct Stats {
    double minMs = 1e30;
    double avgMs = 0.0;
    int count = 0;
};

Stats measure(int iterations, const std::function<void()>& fn, int warmup = 1)
{
    for (int i = 0; i < warmup; ++i)
        fn();
    Stats s;
    QElapsedTimer timer;
    for (int i = 0; i < iterations; ++i) {
        timer.start();
        fn();
        const double ms = double(timer.nsecsElapsed()) / 1e6;
        s.minMs = std::min(s.minMs, ms);
        s.avgMs += ms;
        ++s.count;
    }
    s.avgMs /= s.count;
    return s;
}

QString ms(const Stats& s)
{
    return QStringLiteral("%1 / %2").arg(s.minMs, 0, 'f', 2).arg(s.avgMs, 0, 'f', 2);
}

double checksum(const std::vector<float>& v)
{
    double sum = 0.0;
    for (float f : v)
        sum += f;
    return sum;
}

// 两幅同尺寸 8 位图逐像素比较：平均绝对误差 / 最大误差 / 误差<=8 的像素占比
struct DiffResult {
    double meanAbs = 0.0;
    int maxAbs = 0;
    double within8 = 0.0;
};

DiffResult diffImages(const QImage& a, const QImage& b)
{
    DiffResult r;
    if (a.size() != b.size())
        return r;
    const QImage ia = a.convertToFormat(QImage::Format_RGBA8888);
    const QImage ib = b.convertToFormat(QImage::Format_RGBA8888);
    const int w = ia.width();
    const int h = ia.height();
    double sum = 0.0;
    long long within = 0;
    for (int y = 0; y < h; ++y) {
        const uchar* pa = ia.constScanLine(y);
        const uchar* pb = ib.constScanLine(y);
        for (int x = 0; x < w; ++x, pa += 4, pb += 4) {
            const int d0 = std::abs(int(pa[0]) - int(pb[0]));
            const int d1 = std::abs(int(pa[1]) - int(pb[1]));
            const int d2 = std::abs(int(pa[2]) - int(pb[2]));
            const int d = std::max(d0, std::max(d1, d2));
            sum += d;
            r.maxAbs = std::max(r.maxAbs, d);
            if (d <= 8)
                ++within;
        }
    }
    const long long n = long long(w) * h;
    r.meanAbs = n ? sum / n : 0.0;
    r.within8 = n ? double(within) / double(n) * 100.0 : 0.0;
    return r;
}

struct Row {
    QString item;
    QString before;
    QString after;
    QString speedup;
    QString note;
};

QString speedup(double beforeMs, double afterMs)
{
    if (afterMs <= 0.0)
        return QStringLiteral("-");
    return QStringLiteral("%1x").arg(beforeMs / afterMs, 0, 'f', 1);
}

} // namespace

int main(int argc, char** argv)
{
#ifdef Q_OS_WIN
    SetConsoleOutputCP(CP_UTF8); // 控制台按 UTF-8 输出中文
#endif

    // 离屏 OpenGL 3.3 Core 上下文（不创建任何窗口）
    QSurfaceFormat format;
    format.setVersion(3, 3);
    format.setProfile(QSurfaceFormat::CoreProfile);
    QSurfaceFormat::setDefaultFormat(format);

    QGuiApplication app(argc, argv);

    QTextStream out(stdout);
    QList<Row> rows;

    const QString dataDir = TextureUtils::dataDir();
    const QString outDir = argc > 1 ? QString::fromLocal8Bit(argv[1])
                                    : QDir(QCoreApplication::applicationDirPath()).filePath("bench_out");
    QDir().mkpath(outDir);
    out << "data: " << dataDir << "\n输出: " << outDir << "\n\n";

    // ------------------------------------------------------------ 1. OBJ 解析
    out << "== 1. OBJ 解析（每文件 20 次取 最小/平均，毫秒）==\n";
    const QStringList objFiles = { dataDir + "/obj/demo/smooth_sphere.obj",
                                   dataDir + "/obj/demo/ground_plane.obj" };
    for (const QString& file : objFiles) {
        LegacyMesh legacy;
        Mesh modern;
        QString err;
        if (!legacy.loadFromObj(file, &err) || !modern.loadFromObj(file, &err)) {
            out << "解析失败: " << file << " " << err << "\n";
            continue;
        }
        const Stats sOld = measure(20, [&] { LegacyMesh m; m.loadFromObj(file); });
        const Stats sNew = measure(20, [&] { Mesh m; m.loadFromObj(file); });

        const bool sameCount = legacy.vertexCount() == modern.vertexCount()
                               && legacy.triangleCount() == modern.triangleCount();
        const bool sameGeometry = sameCount
                                  && std::abs(checksum(legacy.positions()) - checksum(modern.positions())) < 1e-3
                                  && legacy.indices() == modern.indices();
        const QString name = QFileInfo(file).fileName();
        rows.append({ QStringLiteral("OBJ 解析 %1（%2 顶点/%3 三角形）").arg(name).arg(modern.vertexCount()).arg(modern.triangleCount()),
                      ms(sOld), ms(sNew), speedup(sOld.minMs, sNew.minMs),
                      sameGeometry ? QStringLiteral("几何完全一致") : QStringLiteral("结果不同！") });
        out << name << "  旧 " << ms(sOld) << "  新 " << ms(sNew) << "  "
            << (sameGeometry ? "几何一致" : "几何不一致!!") << "\n";
    }

    // ------------------------------------------------- 离屏上下文，后面都要用
    QOffscreenSurface surface;
    surface.setFormat(format);
    surface.create();
    QOpenGLContext context;
    context.setFormat(format);
    if (!context.create() || !context.makeCurrent(&surface)) {
        out << "\n无法创建离屏 OpenGL 上下文，跳过 GPU 相关测试\n";
        for (const Row& r : rows)
            out << r.item << " | " << r.before << " | " << r.after << " | " << r.speedup << " | " << r.note << "\n";
        return 1;
    }
    struct Functions final : QOpenGLFunctions_3_3_Core
    {
    };
    Functions functions;
    if (!functions.initializeOpenGLFunctions()) {
        out << "\n拿不到 OpenGL 3.3 Core 函数表，跳过 GPU 相关测试\n";
        return 1;
    }
    auto* gl = &functions;
    const QString renderer = QString::fromLatin1(reinterpret_cast<const char*>(::glGetString(GL_RENDERER)));
    out << "\nGL: " << renderer << "\n";

    // ------------------------------------------- 2. 全景图 -> 立方体贴图 1024^2
    out << "\n== 2. 全景图 -> cubemap 1024x1024x6（毫秒）==\n";
    constexpr int kFace = 1024;
    const QStringList panos = { dataDir + "/env/kloofendal_48d_partly_cloudy_puresky.jpg",
                                dataDir + "/env/rooitou_park.jpg" };
    for (const QString& panoPath : panos) {
        QImage pano(panoPath);
        if (pano.isNull())
            continue;
        // CPU 路径只跑 1 次（太慢），GPU 先预热 1 次再跑 10 次
        QElapsedTimer timer;
        timer.start();
        const std::array<QImage, 6> cpuFaces = TextureUtils::equirectToCubeFaces(pano, kFace);
        const double cpuMs = double(timer.nsecsElapsed()) / 1e6;

        unsigned int cube = 0;
        // GPU 路径分两种口径：只提交不等 GPU（GUI 线程实际被占用的时间）、
        // 提交后 glFinish 等 GPU 画完（总耗时）。每次 bake 都会编译着色器，这部分也计入。
        const Stats sGpuIssue = measure(10, [&] {
            cube = CubeMapBaker::bake(gl, pano, kFace);
            if (cube)
                gl->glDeleteTextures(1, &cube);
        });
        gl->glFinish();
        const Stats sGpuTotal = measure(10, [&] {
            cube = CubeMapBaker::bake(gl, pano, kFace);
            gl->glFinish();
            if (cube)
                gl->glDeleteTextures(1, &cube);
        });

        // 正确性：把 GPU 烘焙结果读回来，和 CPU 版逐像素比。
        // glGetTexImage 读的是"当前绑定到该 target 的纹理"，所以先绑上去。
        cube = CubeMapBaker::bake(gl, pano, kFace);
        gl->glFinish();
        DiffResult total;
        double sumMean = 0.0;
        if (cube)
            gl->glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
        for (int face = 0; face < 6 && cube; ++face) {
            std::vector<uchar> bits(kFace * kFace * 4);
            gl->glGetTexImage(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA, GL_UNSIGNED_BYTE, bits.data());
            const QImage gpuFace = QImage(bits.data(), kFace, kFace, kFace * 4, QImage::Format_RGBA8888).copy();
            const DiffResult d = diffImages(cpuFaces[face], gpuFace);
            sumMean += d.meanAbs;
            total.maxAbs = std::max(total.maxAbs, d.maxAbs);
            total.within8 += d.within8 / 6.0;
        }
        if (cube) {
            gl->glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
            gl->glDeleteTextures(1, &cube);
        }

        const QString name = QFileInfo(panoPath).fileName();
        const QString cmp = cube ? QStringLiteral("与 CPU 结果逐像素比对：平均误差 %1/255，最大 %2，%3% 像素误差<=8")
                                   .arg(sumMean / 6.0, 0, 'f', 2).arg(total.maxAbs).arg(total.within8, 0, 'f', 1)
                                 : QStringLiteral("GPU 烘焙失败（走了 CPU 兜底）");
        rows.append({ QStringLiteral("cubemap 烘焙 %1").arg(name),
                      QStringLiteral("%1").arg(cpuMs, 0, 'f', 1),
                      QStringLiteral("%1（只提交）/ %2（含 glFinish）").arg(ms(sGpuIssue)).arg(ms(sGpuTotal)),
                      speedup(cpuMs, sGpuTotal.minMs), cmp });
        out << name << "  CPU " << QString::number(cpuMs, 'f', 1) << "  GPU 提交 " << ms(sGpuIssue)
            << "  GPU 含同步 " << ms(sGpuTotal) << "\n  " << cmp << "\n";
    }

    // ------------------------------------------------------ 3. mipmap 链
    out << "\n== 3. mipmap 链生成（毫秒）==\n";
    const QImage texImage(dataDir + "/texture/red_brick_03.jpg");
    if (!texImage.isNull()) {
        const Stats sCpu = measure(3, [&] { TextureUtils::buildMipChain(texImage, false); });
        unsigned int tex = 0;
        const Stats sGpuIssue = measure(10, [&] {
            tex = TextureUtils::createTexture2D(gl, texImage, false);
            if (tex)
                gl->glDeleteTextures(1, &tex);
        });
        gl->glFinish();
        const Stats sGpuTotal = measure(10, [&] {
            tex = TextureUtils::createTexture2D(gl, texImage, false);
            gl->glFinish();
            if (tex)
                gl->glDeleteTextures(1, &tex);
        });
        rows.append({ QStringLiteral("mipmap 链 + 上传（%1x%2，CPU 3 次 / GPU 10 次）").arg(texImage.width()).arg(texImage.height()),
                      ms(sCpu),
                      QStringLiteral("%1（只提交）/ %2（含 glFinish）").arg(ms(sGpuIssue)).arg(ms(sGpuTotal)),
                      speedup(sCpu.minMs, sGpuIssue.minMs),
                      QStringLiteral("CPU 版只在“按层级着色”调试模式用；GPU 路径不等 GPU 时 GUI 线程不阻塞") });
        out << texImage.width() << "x" << texImage.height() << "  CPU " << ms(sCpu) << "  GPU 提交 " << ms(sGpuIssue)
            << "  GPU 含同步 " << ms(sGpuTotal) << "\n";
    }

    // ------------------------------------------------------ 4. 缩略图解码
    out << "\n== 4. 纹理缩略图（data/texture 全部图片，140px，毫秒）==\n";
    const QStringList textures = TextureUtils::listImages(dataDir + "/texture");
    constexpr int kThumb = 140;
    const Stats sFull = measure(2, [&] {
        for (const QString& path : textures) {
            QImage img(path);
            if (!img.isNull())
                img = img.scaled(kThumb, kThumb, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
    }, 1);
    const Stats sScaled = measure(2, [&] {
        for (const QString& path : textures) {
            QImageReader reader(path);
            reader.setAutoTransform(true);
            const QSize original = reader.size();
            if (!original.isValid())
                continue;
            reader.setScaledSize(original.scaled(kThumb, kThumb, Qt::KeepAspectRatio));
            reader.read();
        }
    }, 1);
    rows.append({ QStringLiteral("缩略图解码（%1 张合计）").arg(textures.size()),
                  ms(sFull), ms(sScaled), speedup(sFull.minMs, sScaled.minMs),
                  QStringLiteral("QImageReader::setScaledSize 由解码器直接缩放") });
    out << textures.size() << " 张  整图解码 " << ms(sFull) << "  按尺寸解码 " << ms(sScaled) << "\n";

    // ------------------------------------------------------ 保存对比图 + 报告
    {
        // CPU（上排）vs GPU（下排）六个面，肉眼看方向是否一致
        QImage pano(panos.first());
        const std::array<QImage, 6> cpuFaces = TextureUtils::equirectToCubeFaces(pano, 256);
        unsigned int cube = CubeMapBaker::bake(gl, pano, 256);
        gl->glFinish();
        if (cube) {
            gl->glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
            QImage compare(6 * 128, 2 * 128, QImage::Format_RGBA8888);
            compare.fill(Qt::black);
            for (int face = 0; face < 6; ++face) {
                std::vector<uchar> bits(256 * 256 * 4);
                gl->glGetTexImage(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA, GL_UNSIGNED_BYTE, bits.data());
                const QImage gpuFace = QImage(bits.data(), 256, 256, 256 * 4, QImage::Format_RGBA8888).copy();
                const QImage cpuSmall = cpuFaces[face].scaled(128, 128, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                                            .convertToFormat(QImage::Format_RGBA8888);
                const QImage gpuSmall = gpuFace.scaled(128, 128, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                for (int y = 0; y < 128; ++y) {
                    memcpy(compare.scanLine(y) + face * 128 * 4, cpuSmall.constScanLine(y), 128 * 4);
                    memcpy(compare.scanLine(128 + y) + face * 128 * 4, gpuSmall.constScanLine(y), 128 * 4);
                }
            }
            gl->glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
            gl->glDeleteTextures(1, &cube);
            const QString png = QDir(outDir).filePath("cubemap_cpu_vs_gpu.png");
            compare.save(png);
            out << "\n对比图（上排 CPU，下排 GPU，面顺序 +X -X +Y -Y +Z -Z）: " << png << "\n";
        }
    }

    QString md;
    md += QStringLiteral("# 重构前后性能对比\n\n");
    md += QStringLiteral("GPU: %1\n\n").arg(renderer);
    md += QStringLiteral("| 项目 | 重构前 (ms, 最小/平均) | 重构后 (ms, 最小/平均) | 提速 | 说明 |\n|---|---|---|---|---|\n");
    for (const Row& r : rows)
        md += QStringLiteral("| %1 | %2 | %3 | %4 | %5 |\n").arg(r.item, r.before, r.after, r.speedup, r.note);
    QFile report(QDir(outDir).filePath("bench_results.md"));
    if (report.open(QIODevice::WriteOnly | QIODevice::Text)) {
        report.write(md.toUtf8());
        out << "报告: " << report.fileName() << "\n";
    }

    context.doneCurrent();
    surface.destroy();
    return 0;
}
