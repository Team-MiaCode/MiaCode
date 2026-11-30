#include "app/ui/preview/NoteImageProvider.h"

#include "timeline/TimelineNoteAssets.h"

#include <QImage>
#include <utility>
#include <QQmlEngine>
#include <QQuickImageProvider>


namespace miacode::ui {
namespace {

QString spriteTypeForKind(const QString& kind)
{
    if (kind == QStringLiteral("break")) {
        return QStringLiteral("tap_break");
    }
    return kind;
}

QImage visibleNoteImage(const QImage& source)
{
    const QImage image = source.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    int left = image.width();
    int top = image.height();
    int right = -1;
    int bottom = -1;
    for (int y = 0; y < image.height(); ++y) {
        const auto* pixels = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            if (qAlpha(pixels[x]) == 0) continue;
            left = qMin(left, x);
            right = qMax(right, x);
            top = qMin(top, y);
            bottom = qMax(bottom, y);
        }
    }
    return right >= left ? image.copy(left, top, right - left + 1, bottom - top + 1) : QImage();
}

class NoteImageProvider final : public QQuickImageProvider
{
public:
    explicit NoteImageProvider(std::function<QString()> skinDirectory)
        : QQuickImageProvider(QQuickImageProvider::Image)
        , skinDirectory_(std::move(skinDirectory))
    {
    }

    QImage requestImage(const QString& id, QSize* size, const QSize& requestedSize) override
    {
        QString kind = id;
        const int queryPosition = kind.indexOf(QLatin1Char('?'));
        if (queryPosition >= 0) {
            kind.truncate(queryPosition);
        }

        const QString skinDirectory = skinDirectory_();
        if (skinDirectory != cachedSkinDirectory_ || assets_.noteIcons.isEmpty()) {
            cachedSkinDirectory_ = skinDirectory;
            assets_ = miacode::timeline::loadTimelineNoteAssets(skinDirectory);
            icons_.clear();
        }
        const QString type = spriteTypeForKind(kind);
        if (!icons_.contains(type))
            icons_.insert(type, visibleNoteImage(assets_.noteIcons.value(type).toImage()));
        QImage image = icons_.value(type);
        if (image.isNull()) {
            image = QImage(1, 1, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
        } else if (requestedSize.isValid()) {
            image = image.scaled(requestedSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        if (size != nullptr) {
            *size = image.size();
        }
        return image;
    }

private:
    std::function<QString()> skinDirectory_;
    miacode::timeline::TimelineNoteAssetSet assets_;
    QString cachedSkinDirectory_;
    QHash<QString, QImage> icons_;
};

} // namespace

void registerNoteImageProvider(QQmlEngine* engine, std::function<QString()> skinDirectory)
{
    engine->addImageProvider(QStringLiteral("noteicon"), new NoteImageProvider(std::move(skinDirectory)));
}

} // namespace miacode::ui
