#include "app/ui/preferences/LocaleService.h"

#include "app/services/PreferenceDocument.h"
#include "app/ui/preferences/ApplicationMenuTranslation.h"

#include <QCoreApplication>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QQmlEngine>
#include <QTranslator>

namespace miacode {

namespace {

QString qmResourcePathForToken(const QString& token)
{
    if (token.startsWith(QStringLiteral("zh"))) {
        return QStringLiteral(":/i18n/zh_CN.qm");
    }
    if (token.startsWith(QStringLiteral("ja"))) {
        return QStringLiteral(":/i18n/ja_JP.qm");
    }
    return QStringLiteral(":/i18n/en_US.qm");
}

}  // namespace

LocaleService& LocaleService::instance()
{
    static LocaleService service;
    return service;
}

LocaleService::LocaleService(QObject* parent)
    : QObject(parent)
    , defaultUiFont_(QGuiApplication::font())
{
}

LocaleService::~LocaleService()
{
    clearTranslator();
}

void LocaleService::clearTranslator()
{
    if (translator_ != nullptr) {
        QCoreApplication::removeTranslator(translator_);
        delete translator_;
        translator_ = nullptr;
    }
}

void LocaleService::setQmlEngine(QQmlEngine* engine)
{
    connect(this, &LocaleService::languageChanged,
            engine, &QQmlEngine::retranslate, Qt::UniqueConnection);
}

void LocaleService::prioritizeTranslator()
{
    if (translator_ == nullptr) {
        return;
    }
    QCoreApplication::removeTranslator(translator_);
    if (!QCoreApplication::installTranslator(translator_)) {
        return;
    }
    // Other translators installed later would keep shadowing ours; publish the
    // language again so every dependent binding picks the catalog back up.
    emit languageChanged(activeToken_);
    retranslateNativeApplicationMenu();
}

void LocaleService::applyResolvedLanguage()
{
    loadTranslatorForToken(PreferenceDocument::resolvedLanguageToken());
}

void LocaleService::setLanguageToken(const QString& token)
{
    const QString normalized = token.trimmed().toLower();
    if (normalized.isEmpty()) {
        return;
    }
    PreferenceDocument::setPreferredLanguageToken(normalized);
    const QString resolved = PreferenceDocument::resolvedLanguageToken();
    if (!loadTranslatorForToken(resolved)) {
        return;
    }
    emit languageChanged(resolved);
    retranslateNativeApplicationMenu();
}

bool LocaleService::loadTranslatorForToken(const QString& token)
{
    const QString path = qmResourcePathForToken(token);
    auto* next = new QTranslator(this);
    if (!next->load(path)) {
        delete next;
        return false;
    }

    clearTranslator();

    if (!QCoreApplication::installTranslator(next)) {
        delete next;
        return false;
    }

    translator_ = next;
    activeToken_ = token.startsWith(QStringLiteral("zh"))
        ? QStringLiteral("zh")
        : (token.startsWith(QStringLiteral("ja")) ? QStringLiteral("ja")
                                                  : QStringLiteral("en"));
    applyUiFontForToken(activeToken_);
    return true;
}

void LocaleService::applyUiFontForToken(const QString& token)
{
    QStringList candidates;
    if (token == QStringLiteral("zh")) {
        candidates = {"Microsoft YaHei UI", "Microsoft YaHei", "PingFang SC", "Noto Sans CJK SC"};
    } else if (token == QStringLiteral("ja")) {
        candidates = {"Yu Gothic UI", "Meiryo UI", "Meiryo", "Noto Sans CJK JP"};
    }

    // Start from the platform font so switching to English restores its family and metrics.
    QFont font = defaultUiFont_;
    if (!candidates.isEmpty()) {
        const QStringList availableFamilies = QFontDatabase::families();
        for (const QString& family : candidates) {
            if (availableFamilies.contains(family, Qt::CaseInsensitive)) {
                font.setFamily(family);
                font.setStyleStrategy(QFont::PreferAntialias);
                font.setHintingPreference(QFont::PreferNoHinting);
                break;
            }
        }
    }
    QGuiApplication::setFont(font);
}

}  // namespace miacode
