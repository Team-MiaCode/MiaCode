#include "app/ui/preview/NoteImageProvider.h"

#include "timeline/scene/NoteAssets.h"
#include "core/video/AssetPaths.h"
#include "core/video/PreviewSkinConfig.h"

#include <QDir>
#include <QImage>
#include <QRegularExpression>
#include <cstring>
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

QImage visibleNoteImage(const QImage& source, bool holdStrip)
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
    if (right < left) return {};
    const QRect bounds(left, top, right - left + 1, bottom - top + 1);
    if (!holdStrip || bounds.height() < 3) return image.copy(bounds);

    // Use the gameplay skin's cap cuts, excluding the transparent margins. Equal-size
    // caps around one straight source row let BorderImage recover both cuts from its sourceSize.
    const int rawCap = qRound(image.height() * double(preview_skin::kHoldCapSliceRatioNumerator)
                              / preview_skin::kHoldCapSliceRatioDenominator);
    const int padding = qMin(top, image.height() - 1 - bottom);
    const int cap = qBound(1, rawCap - padding, (bounds.height() - 1) / 2);
    QImage strip = image.copy(left, top, bounds.width(), 2 * cap + 1);
    for (int y = cap; y < strip.height(); ++y) {
        const int srcY = y == cap ? bounds.center().y() : bottom - (2 * cap - y);
        std::memcpy(strip.scanLine(y), image.constScanLine(srcY) + left * 4, strip.bytesPerLine());
    }
    return strip;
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
        if (!icons_.contains(type) && type.startsWith("disc/")) {
            // The playback coordinates include the skin's transparent margins.
            // Trimming or rotating these images would move the arrows off the path.
            const QString name = type.mid(5);
            static const QRegularExpression fan(QStringLiteral("^wifi(?:_each|_break|_mine)?_(10|[0-9])$"));
            const auto match = fan.match(name);
            QImage image;
            if (match.hasMatch()) {
                const QDir dir(skinDirectory.trimmed().isEmpty()
                                   ? miacode::assets::assetPath(QStringLiteral("skin/skinSD")) : skinDirectory);
                image.load(dir.filePath(name + ".png"));
                if (image.isNull())
                    image.load(dir.filePath(QStringLiteral("wifi_%1.png").arg(match.captured(1))));
            } else if (name.startsWith("slide_track")) {
                image = assets_.noteIcons.value(name).toImage();
            }
            icons_.insert(type, image);
        } else if (!icons_.contains(type)) {
            const bool strip = type.startsWith("strip/");
            const bool upright = type.startsWith("track/");
            const QString icon = strip || upright ? type.mid(6) : type;
            auto sprite = visibleNoteImage(assets_.noteIcons.value(icon).toImage(), strip);
            // Gameplay's native arrow points left. On the vertical editor time runs upward.
            if (upright) sprite = sprite.transformed(QTransform().rotate(90));
            icons_.insert(type, sprite);
        }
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
    miacode::timeline::NoteAssets assets_;
    QString cachedSkinDirectory_;
    QHash<QString, QImage> icons_;
};

} // namespace

void registerNoteImageProvider(QQmlEngine* engine, std::function<QString()> skinDirectory)
{
    engine->addImageProvider(QStringLiteral("noteicon"), new NoteImageProvider(std::move(skinDirectory)));
}

} // namespace miacode::ui
