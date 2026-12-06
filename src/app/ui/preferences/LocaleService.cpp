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

QString normalizeLanguageToken(const QString& token)
{
    if (token.startsWith(QStringLiteral("zh"))) {
        return QStringLiteral("zh");
    }
    if (token.startsWith(QStringLiteral("ja"))) {
        return QStringLiteral("ja");
    }
    return QStringLiteral("en");
}

QString qmResourcePathForToken(const QString& normalizedToken)
{
    if (normalizedToken == QStringLiteral("zh")) {
        return QStringLiteral(":/i18n/zh_CN.qm");
    }
    if (normalizedToken == QStringLiteral("ja")) {
        return QStringLiteral(":/i18n/ja_JP.qm");
    }
    return QStringLiteral(":/i18n/en_US.qm");
}

QString firstAvailableFamily(const QStringList& available, const QStringList& candidates)
{
    for (const QString& candidate : candidates) {
        for (const QString& family : available) {
            if (family.compare(candidate, Qt::CaseInsensitive) == 0) {
                return family;
            }
        }
    }
    return {};
}

QStringList cjkFontCandidatesForToken(const QString& normalizedToken)
{
#ifdef Q_OS_LINUX
    if (normalizedToken == QStringLiteral("zh")) {
        return {
            QStringLiteral("Noto Sans CJK SC"),
            QStringLiteral("Source Han Sans SC"),
            QStringLiteral("Source Han Sans CN"),
            QStringLiteral("WenQuanYi Micro Hei"),
        };
    }
    if (normalizedToken == QStringLiteral("ja")) {
        return {
            QStringLiteral("Noto Sans CJK JP"),
            QStringLiteral("Source Han Sans JP"),
            QStringLiteral("Noto Sans JP"),
        };
    }
#else
    if (normalizedToken == QStringLiteral("zh")) {
        return {
            QStringLiteral("Microsoft YaHei UI"),
            QStringLiteral("Microsoft YaHei"),
            QStringLiteral("PingFang SC"),
            QStringLiteral("Noto Sans CJK SC"),
        };
    }
    if (normalizedToken == QStringLiteral("ja")) {
        return {
            QStringLiteral("Yu Gothic UI"),
            QStringLiteral("Meiryo UI"),
            QStringLiteral("Meiryo"),
            QStringLiteral("Noto Sans CJK JP"),
        };
    }
#endif
    return {};
}

QFont resolveUiFont(const QFont& defaultFont, const QString& normalizedToken)
{
    QFont font = defaultFont;
    const QStringList available = QFontDatabase::families();
    const QString cjkFamily = firstAvailableFamily(available, cjkFontCandidatesForToken(normalizedToken));

#ifdef Q_OS_LINUX
    const QStringList latinCandidates = {
        QStringLiteral("Inter"),
        QStringLiteral("Adwaita Sans"),
        QStringLiteral("Cantarell"),
        QStringLiteral("Ubuntu Sans"),
        QStringLiteral("Ubuntu"),
        QStringLiteral("Noto Sans"),
    };
    const QString primaryFamily = firstAvailableFamily(available, latinCandidates);

    QStringList families;
    if (!primaryFamily.isEmpty()) {
        families.append(primaryFamily);
    } else if (!font.family().isEmpty()) {
        families.append(font.family());
    }
    if (!cjkFamily.isEmpty() && !families.contains(cjkFamily, Qt::CaseInsensitive)) {
        families.append(cjkFamily);
    }

    if (!families.isEmpty()) {
        // Keep a clean Latin UI family first and register CJK fallback for single-family QML lookups.
        font.setFamilies(families);
        QFont::removeSubstitutions(families.first());
        if (families.size() > 1) {
            QFont::insertSubstitutions(families.first(), families.mid(1));
        }
        font.setStyleStrategy(QFont::PreferAntialias);
    }
#else
    if (!cjkFamily.isEmpty()) {
        font.setFamily(cjkFamily);
        font.setStyleStrategy(QFont::PreferAntialias);
        font.setHintingPreference(QFont::PreferNoHinting);
    }
#endif

    return font;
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
    const QString normalized = normalizeLanguageToken(token);
    auto* next = new QTranslator(this);
    if (!next->load(qmResourcePathForToken(normalized))) {
        delete next;
        return false;
    }

    clearTranslator();

    if (!QCoreApplication::installTranslator(next)) {
        delete next;
        return false;
    }

    translator_ = next;
    activeToken_ = normalized;
    applyUiFontForToken(activeToken_);
    return true;
}

void LocaleService::applyUiFontForToken(const QString& token)
{
    QGuiApplication::setFont(resolveUiFont(defaultUiFont_, token));
}

}  // namespace miacode
