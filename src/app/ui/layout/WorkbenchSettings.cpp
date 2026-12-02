#include "app/ui/layout/WorkbenchSettings.h"
#include "app/services/EditorCompletionPreferences.h"

#include "app/runtime/Shared.h"
#include "AppVersion.h"
#include "app/services/PreferenceDocument.h"
#include "app/ui/preferences/LocaleService.h"
#include "app/ui/theme/ThemeVariantResolver.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QFontDatabase>
#include <QJsonObject>
#include <QJsonValue>
#include <QDate>
#include <QStringList>
#include <QSettings>
#include <QSysInfo>
#include <QtGlobal>


namespace miacode::ui {
namespace {
constexpr auto kUiSection = "ui";
constexpr auto kBlurMaterialsEnabled = "blur_materials_enabled";
constexpr auto kAnimationsEnabled = "animations_enabled";
constexpr auto kEfficientSidebarEnabled = "efficient_sidebar_enabled";
constexpr auto kSidebarVisible = "sidebar_visible";
constexpr auto kSidebarWidth = "sidebar_width";
constexpr auto kBottomPanelVisible = "bottom_panel_visible";
constexpr auto kBottomPanelHeightRatio = "bottom_panel_height_ratio";
constexpr auto kValidationShowErrors = "validation_show_errors";
constexpr auto kValidationShowWarnings = "validation_show_warnings";
constexpr auto kMuriShowErrors = "muri_show_errors";
constexpr auto kMuriShowWarnings = "muri_show_warnings";
constexpr auto kPreviewWidthRatio = "preview_width_ratio";
constexpr auto kPreviewDetached = "preview_detached";
constexpr auto kPreviewCanvasFreeAspect = "preview_canvas_free_aspect";
constexpr auto kPreviewHidePv = "preview_hide_pv";
constexpr auto kFontSize = "ui_font_size";
constexpr auto kEditorFontFamily = "editor_text_font_family";
constexpr auto kUiScalePercent = "ui_scale_percent";
constexpr auto kEditorAutoWrap = "editor_auto_wrap";
constexpr auto kEditorScrollPastEnd = "editor_scroll_past_end";
constexpr auto kEditorSelectionBeatDisplay = "editor_selection_beat_display";
constexpr auto kEditorOverviewRulerEnabled = "editor_overview_ruler_enabled";

constexpr auto kLegacySidebarVisible = "ui/sidebarVisible";
constexpr auto kLegacySidebarWidth = "ui/sidebarWidth";
constexpr auto kLegacyBottomPanelVisible = "ui/bottomPanelVisible";
constexpr auto kLegacyBottomPanelHeightRatio = "ui/bottomPanelHeightRatio";
constexpr auto kLegacyPreviewWidthRatio = "ui/previewWidthRatio";
constexpr auto kLegacyPreviewCanvasFreeAspect = "ui/previewCanvasFreeAspect";
constexpr auto kLegacyFontSize = "appearance/fontSize";

QString releasePlatformDisplay()
{
    QString architecture = QSysInfo::buildCpuArchitecture();
    if (architecture == QLatin1String("x86_64")) {
        architecture = QStringLiteral("x64");
    }
#if defined(Q_OS_WIN)
    if (architecture == QLatin1String("arm64")) {
        architecture = QStringLiteral("ARM64");
    }
    const QString platform = QStringLiteral("Windows");
#elif defined(Q_OS_MACOS)
    if (architecture == QLatin1String("arm64")) {
        architecture = QStringLiteral("Apple Silicon");
    }
    const QString platform = QStringLiteral("macOS");
#elif defined(Q_OS_LINUX)
    if (architecture == QLatin1String("arm64")) {
        architecture = QStringLiteral("aarch64");
    }
    const QString distribution = QSysInfo::productType();
    const QString platform = distribution == QLatin1String("unknown")
        ? QStringLiteral("Linux")
        : QStringLiteral("Linux (%1)").arg(distribution);
#else
    const QString platform = QSysInfo::prettyProductName();
#endif
    return QStringLiteral("%1 / %2").arg(platform, architecture);
}

QJsonObject loadUiObject()
{
    return PreferenceDocument::loadPreferencesObject().value(QLatin1String(kUiSection)).toObject();
}

void storeUiValue(const char* key, const QJsonValue& value)
{
    QJsonObject root = PreferenceDocument::loadPreferencesObject();
    QJsonObject ui = root.value(QLatin1String(kUiSection)).toObject();
    ui.insert(QLatin1String(key), value);
    root.insert(QLatin1String(kUiSection), ui);
    PreferenceDocument::savePreferencesObject(root);
}

bool jsonBool(const QJsonObject& ui, const char* key, QSettings& legacy, const char* legacyKey, bool fallback)
{
    if (ui.contains(QLatin1String(key))) {
        return ui.value(QLatin1String(key)).toBool(fallback);
    }
    return legacy.value(QLatin1String(legacyKey), fallback).toBool();
}

int jsonInt(const QJsonObject& ui, const char* key, QSettings& legacy, const char* legacyKey, int fallback)
{
    if (ui.contains(QLatin1String(key))) {
        return ui.value(QLatin1String(key)).toInt(fallback);
    }
    return legacy.value(QLatin1String(legacyKey), fallback).toInt();
}

double jsonDouble(const QJsonObject& ui, const char* key, QSettings& legacy, const char* legacyKey, double fallback)
{
    if (ui.contains(QLatin1String(key))) {
        return ui.value(QLatin1String(key)).toDouble(fallback);
    }
    return legacy.value(QLatin1String(legacyKey), fallback).toDouble();
}
}

WorkbenchSettings::WorkbenchSettings(QObject* parent)
    : QObject(parent)
{
    connect(&miacode::LocaleService::instance(), &miacode::LocaleService::languageChanged,
            this, &WorkbenchSettings::uiFontFamilyChanged);

    // 启动时读取并约束到界面可接受范围。无 json 键时回退到旧 QSettings，供 macOS 上已有记录迁入。
    const QJsonObject ui = loadUiObject();
    efficientSidebarEnabled_ = ui.value(QLatin1String(kEfficientSidebarEnabled)).toBool(false);
    previewDetached_ = ui.value(QLatin1String(kPreviewDetached)).toBool(false);
    blurMaterialsEnabled_ = ui.value(QLatin1String(kBlurMaterialsEnabled)).toBool(true);
    animationsEnabled_ = ui.value(QLatin1String(kAnimationsEnabled)).toBool(true);
    uiScalePercent_ = qBound(kUiScaleMinimumPercent,
                            ui.value(QLatin1String(kUiScalePercent)).toInt(kUiScaleDefaultPercent),
                            kUiScaleMaximumPercent);
    QSettings legacySettings;
    sidebarVisible_ = jsonBool(ui, kSidebarVisible, legacySettings, kLegacySidebarVisible, true);
    sidebarWidth_ = qBound(kSidebarMinimumContentWidth,
                           jsonInt(ui, kSidebarWidth, legacySettings, kLegacySidebarWidth, kSidebarDefaultWidth),
                           kSidebarMaximumContentWidth);
    bottomPanelVisible_ = jsonBool(ui, kBottomPanelVisible, legacySettings, kLegacyBottomPanelVisible, true);
    bottomPanelHeightRatio_ = qBound(kBottomPanelMinimumHeightRatio,
                                     jsonDouble(ui, kBottomPanelHeightRatio, legacySettings,
                                                kLegacyBottomPanelHeightRatio, kBottomPanelDefaultHeightRatio),
                                     kBottomPanelMaximumHeightRatio);
    validationShowErrors_ = ui.value(QLatin1String(kValidationShowErrors)).toBool(true);
    validationShowWarnings_ = ui.value(QLatin1String(kValidationShowWarnings)).toBool(true);
    muriShowErrors_ = ui.value(QLatin1String(kMuriShowErrors)).toBool(true);
    muriShowWarnings_ = ui.value(QLatin1String(kMuriShowWarnings)).toBool(true);
    previewWidthRatio_ = qBound(kPreviewMinimumWidthRatio,
                                jsonDouble(ui, kPreviewWidthRatio, legacySettings,
                                           kLegacyPreviewWidthRatio, kPreviewDefaultWidthRatio),
                                kPreviewMaximumWidthRatio);
    previewCanvasFreeAspect_ = jsonBool(ui, kPreviewCanvasFreeAspect, legacySettings,
                                        kLegacyPreviewCanvasFreeAspect, false);
    previewHidePv_ = jsonBool(ui, kPreviewHidePv, legacySettings, kPreviewHidePv, false);
    fontSize_ = qBound(12, jsonInt(ui, kFontSize, legacySettings, kLegacyFontSize, 13), 14);
    if (!ui.contains(QLatin1String(kSidebarVisible))
        || !ui.contains(QLatin1String(kSidebarWidth))
        || !ui.contains(QLatin1String(kBottomPanelVisible))
        || !ui.contains(QLatin1String(kBottomPanelHeightRatio))
        || !ui.contains(QLatin1String(kPreviewWidthRatio))
        || !ui.contains(QLatin1String(kFontSize))) {
        QJsonObject root = PreferenceDocument::loadPreferencesObject();
        QJsonObject nextUi = root.value(QLatin1String(kUiSection)).toObject();
        nextUi.insert(QLatin1String(kSidebarVisible), sidebarVisible_);
        nextUi.insert(QLatin1String(kSidebarWidth), sidebarWidth_);
        nextUi.insert(QLatin1String(kBottomPanelVisible), bottomPanelVisible_);
        nextUi.insert(QLatin1String(kBottomPanelHeightRatio), bottomPanelHeightRatio_);
        nextUi.insert(QLatin1String(kPreviewWidthRatio), previewWidthRatio_);
        nextUi.insert(QLatin1String(kFontSize), fontSize_);
        root.insert(QLatin1String(kUiSection), nextUi);
        PreferenceDocument::savePreferencesObject(root);
    }
    reloadTheme();
    if (QGuiApplication::styleHints() != nullptr) {
        connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged,
                this, &WorkbenchSettings::reloadTheme);
    }
    reloadEditorSettings();
}

bool WorkbenchSettings::setupCompleted() const
{
    return loadUiObject().value(QStringLiteral("setup_completed")).toBool(false);
}

QString WorkbenchSettings::preferenceMigrationStatus() const
{
    return PreferenceDocument::migrationStatus();
}

bool WorkbenchSettings::completeSetup()
{
    const QJsonObject previous = PreferenceDocument::loadPreferencesObject();
    QJsonObject root = previous;
    QJsonObject ui = root.value(QLatin1String(kUiSection)).toObject();
    ui.insert(QStringLiteral("setup_completed"), true);
    root.insert(QLatin1String(kUiSection), ui);
    if (!PreferenceDocument::savePreferencesObject(root)) {
        PreferenceDocument::savePreferencesObject(previous);
        return false;
    }
    emit setupCompletedChanged();
    return true;
}

void WorkbenchSettings::setBlurMaterialsEnabled(bool enabled)
{
    if (blurMaterialsEnabled_ == enabled) {
        return;
    }
    blurMaterialsEnabled_ = enabled;
    storeUiValue(kBlurMaterialsEnabled, enabled);
    emit blurMaterialsEnabledChanged();
}

void WorkbenchSettings::setAnimationsEnabled(bool enabled)
{
    if (animationsEnabled_ == enabled) {
        return;
    }
    animationsEnabled_ = enabled;
    storeUiValue(kAnimationsEnabled, enabled);
    emit animationsEnabledChanged();
}

QVariantMap WorkbenchSettings::aboutInfo() const
{
    QString version = QString::fromLatin1(MIACODE_VERSION_STRING).trimmed();
    const QStringList compilerDate = QStringLiteral(__DATE__).simplified().split(QLatin1Char(' '));
    const QStringList monthNames = {
        QStringLiteral("Jan"), QStringLiteral("Feb"), QStringLiteral("Mar"),
        QStringLiteral("Apr"), QStringLiteral("May"), QStringLiteral("Jun"),
        QStringLiteral("Jul"), QStringLiteral("Aug"), QStringLiteral("Sep"),
        QStringLiteral("Oct"), QStringLiteral("Nov"), QStringLiteral("Dec")
    };
    if (compilerDate.size() == 3) {
        const int month = monthNames.indexOf(compilerDate.at(0)) + 1;
        const QDate buildDate(compilerDate.at(2).toInt(), month, compilerDate.at(1).toInt());
        if (buildDate.isValid()) {
            version += QStringLiteral(" (") + buildDate.toString(QStringLiteral("yyyyMMdd"))
                + QStringLiteral(")");
        }
    }
    if (version.isEmpty()) {
        version = QCoreApplication::applicationVersion().trimmed();
    }
    if (version.isEmpty()) {
        version = QStringLiteral("0.0.0");
    }
    const bool chineseLocale = PreferenceDocument::resolvedLanguageToken() == QStringLiteral("zh");
    const QVariantList links{
        QVariantMap{
            {QStringLiteral("id"), QStringLiteral("website")},
            {QStringLiteral("label"), qtTrId("about.link.website")},
            {QStringLiteral("displayUrl"), chineseLocale
                ? QStringLiteral("miacode.net")
                : QStringLiteral("miacode.net/en")},
            {QStringLiteral("url"), chineseLocale
                ? QStringLiteral("https://miacode.net/")
                : QStringLiteral("https://miacode.net/en/")},
        },
        QVariantMap{
            {QStringLiteral("id"), QStringLiteral("docs")},
            {QStringLiteral("label"), qtTrId("about.link.docs")},
            {QStringLiteral("displayUrl"), chineseLocale
                ? QStringLiteral("miacode.net/miacode/quick-start")
                : QStringLiteral("miacode.net/en/miacode/quick-start")},
            {QStringLiteral("url"), chineseLocale
                ? QStringLiteral("https://miacode.net/miacode/quick-start")
                : QStringLiteral("https://miacode.net/en/miacode/quick-start")},
        },
        QVariantMap{
            {QStringLiteral("id"), QStringLiteral("github")},
            {QStringLiteral("label"), qtTrId("about.link.github")},
            {QStringLiteral("displayUrl"), QStringLiteral("github.com/Team-MiaCode/MiaCode")},
            {QStringLiteral("url"), QStringLiteral("https://github.com/Team-MiaCode/MiaCode")},
        },
    };
    return QVariantMap{
        {QStringLiteral("version"), version},
        {QStringLiteral("platform"), releasePlatformDisplay()},
        {QStringLiteral("buildType"), QStringLiteral(MIACODE_RELEASE_CHANNEL_DISPLAY)},
        {QStringLiteral("platformLabel"), qtTrId("about.platform")},
        {QStringLiteral("buildTypeLabel"), qtTrId("about.build_type")},
        {QStringLiteral("title"), qtTrId("action.about")},
        {QStringLiteral("links"), links},
    };
}

bool WorkbenchSettings::efficientSidebarEnabled() const { return efficientSidebarEnabled_; }
bool WorkbenchSettings::sidebarVisible() const { return sidebarVisible_; }
int WorkbenchSettings::sidebarWidth() const { return sidebarWidth_; }
int WorkbenchSettings::sidebarDefaultWidth() const { return kSidebarDefaultWidth; }
int WorkbenchSettings::sidebarMinimumContentWidth() const { return kSidebarMinimumContentWidth; }
int WorkbenchSettings::sidebarMaximumContentWidth() const { return kSidebarMaximumContentWidth; }
bool WorkbenchSettings::bottomPanelVisible() const { return bottomPanelVisible_; }
double WorkbenchSettings::bottomPanelHeightRatio() const { return bottomPanelHeightRatio_; }
double WorkbenchSettings::bottomPanelDefaultHeightRatio() const { return kBottomPanelDefaultHeightRatio; }
double WorkbenchSettings::bottomPanelMinimumHeightRatio() const { return kBottomPanelMinimumHeightRatio; }
double WorkbenchSettings::bottomPanelMaximumHeightRatio() const { return kBottomPanelMaximumHeightRatio; }
double WorkbenchSettings::previewWidthRatio() const { return previewWidthRatio_; }
double WorkbenchSettings::previewDefaultWidthRatio() const { return kPreviewDefaultWidthRatio; }
bool WorkbenchSettings::previewDetached() const { return previewDetached_; }
double WorkbenchSettings::previewMinimumWidthRatio() const { return kPreviewMinimumWidthRatio; }
double WorkbenchSettings::previewMaximumWidthRatio() const { return kPreviewMaximumWidthRatio; }
bool WorkbenchSettings::previewCanvasFreeAspect() const { return previewCanvasFreeAspect_; }
bool WorkbenchSettings::previewHidePv() const { return previewHidePv_; }
QString WorkbenchSettings::uiFontFamily() const
{
#ifdef Q_OS_MACOS
    static const bool hasHelveticaNeue = QFontDatabase::families().contains(QStringLiteral("Helvetica Neue"));
    if (hasHelveticaNeue && miacode::LocaleService::instance().activeLanguageToken() == QStringLiteral("en")) {
        return QStringLiteral("Helvetica Neue");
    }
#endif
    return QGuiApplication::font().family();
}

QString WorkbenchSettings::uiHeadingFontFamily() const { return QGuiApplication::font().family(); }
int WorkbenchSettings::uiScalePercent() const { return uiScalePercent_; }

void WorkbenchSettings::setUiScalePercent(int percent)
{
    percent = qBound(kUiScaleMinimumPercent, percent, kUiScaleMaximumPercent);
    if (uiScalePercent_ == percent) {
        return;
    }
    uiScalePercent_ = percent;
    storeUiValue(kUiScalePercent, percent);
    emit uiScalePercentChanged();
}

QString WorkbenchSettings::themeModeToken() const
{
    return PreferenceDocument::themePreferenceToken(PreferenceDocument::preferredTheme());
}
QString WorkbenchSettings::lightThemeToken() const
{
    return PreferenceDocument::themePaletteToken(PreferenceDocument::preferredLightTheme());
}
QString WorkbenchSettings::darkThemeToken() const
{
    return PreferenceDocument::themePaletteToken(PreferenceDocument::preferredDarkTheme());
}
QString WorkbenchSettings::activeThemeToken() const
{
    if (PreferenceDocument::preferredTheme() == PreferenceDocument::ThemePreference::Legacy) {
        return QStringLiteral("legacy");
    }
    const bool darkAppearance = miacode::ui::ThemeVariantResolver::resolve(
        PreferenceDocument::preferredTheme()) == miacode::ui::ThemeVariant::Dark;
    return darkAppearance ? darkThemeToken() : lightThemeToken();
}
bool WorkbenchSettings::darkTheme() const { return darkTheme_; }
QFont WorkbenchSettings::codeFont() const { return codeFont_; }
QString WorkbenchSettings::editorFontFamily() const
{
    const QString family = loadUiObject().value(QLatin1String(kEditorFontFamily)).toString();
    return QFontDatabase::families().contains(family, Qt::CaseInsensitive) ? family : QString();
}

void WorkbenchSettings::setEditorFontFamily(const QString& family)
{
    const QString normalized = family.trimmed();
    if (!normalized.isEmpty() && !QFontDatabase::families().contains(normalized, Qt::CaseInsensitive)) return;
    if (normalized == editorFontFamily()) return;
    const QFont previousFont = codeFont_;
    storeUiValue(kEditorFontFamily, normalized);
    reloadEditorSettings();
    // An explicit choice can resolve to the same face as the default option.
    if (codeFont_ == previousFont) emit editorSettingsChanged();
}

int WorkbenchSettings::editorBlockSpacing() const { return editorBlockSpacing_; }
int WorkbenchSettings::fontSize() const { return fontSize_; }
bool WorkbenchSettings::editorHalfWidthInputEnabled() const { return editorHalfWidthInputEnabled_; }
bool WorkbenchSettings::editorOverwriteModeEnabled() const { return editorOverwriteModeEnabled_; }
bool WorkbenchSettings::editorAutoCompletionEnabled() const { return editorAutoCompletionEnabled_; }
const miacode::editor::SimaiCompletionConfig& WorkbenchSettings::editorCompletionConfig() const
{
    return editorCompletionConfig_;
}
bool WorkbenchSettings::editorImeInputDisabled() const { return editorImeInputDisabled_; }
bool WorkbenchSettings::editorAutoWrap() const { return editorAutoWrap_; }
bool WorkbenchSettings::editorScrollPastEnd() const { return editorScrollPastEnd_; }
bool WorkbenchSettings::editorSelectionBeatDisplay() const { return editorSelectionBeatDisplay_; }
bool WorkbenchSettings::editorOverviewRulerEnabled() const { return editorOverviewRulerEnabled_; }

void WorkbenchSettings::reloadEditorSettings()
{
    const QJsonObject editorUi = PreferenceDocument::loadPreferencesObject().value(QStringLiteral("ui")).toObject();
    const int fontPointSize = qBound(
        miacode::runtime::shared::kEditorTextFontSizeMin,
        editorUi.value(QStringLiteral("editor_text_font_size")).toInt(
            miacode::runtime::shared::editorFont().pointSize()),
        miacode::runtime::shared::kEditorTextFontSizeMax);
    const double lineSpacingFactor = miacode::runtime::shared::normalizeEditorLineSpacingFactor(
        editorUi.value(QStringLiteral("editor_line_spacing_factor")).toDouble(
            miacode::runtime::shared::kEditorLineSpacingFactorDefault));
    const QFont codeFont = miacode::runtime::shared::editorFont(fontPointSize);
    const int blockSpacing = miacode::runtime::shared::blockSpacingPixelsForPointSize(
        fontPointSize, lineSpacingFactor);
    const bool halfWidth = editorUi.value(QStringLiteral("editor_half_width_input")).toBool(true);
    const bool overwrite = editorUi.value(QStringLiteral("editor_overwrite_mode")).toBool(false);
    const bool autoCompletion = editorUi.value(QStringLiteral("editor_auto_completion")).toBool(true);
    const auto completionConfig = miacode::readEditorCompletionCandidates(editorUi);
    const bool imeDisabled = editorUi.value(QStringLiteral("editor_ime_input_disabled")).toBool(true);
    const bool autoWrap = editorUi.value(QLatin1String(kEditorAutoWrap)).toBool(true);
    const bool scrollPastEnd = editorUi.value(QLatin1String(kEditorScrollPastEnd)).toBool(true);
    const bool selectionBeatDisplay =
        editorUi.value(QLatin1String(kEditorSelectionBeatDisplay)).toBool(true);
    const bool overviewRulerEnabled =
        editorUi.value(QLatin1String(kEditorOverviewRulerEnabled)).toBool(false);
    if (codeFont_ == codeFont
        && editorBlockSpacing_ == blockSpacing
        && editorHalfWidthInputEnabled_ == halfWidth
        && editorOverwriteModeEnabled_ == overwrite
        && editorAutoCompletionEnabled_ == autoCompletion
        && editorCompletionConfig_ == completionConfig
        && editorImeInputDisabled_ == imeDisabled
        && editorAutoWrap_ == autoWrap
        && editorScrollPastEnd_ == scrollPastEnd
        && editorSelectionBeatDisplay_ == selectionBeatDisplay
        && editorOverviewRulerEnabled_ == overviewRulerEnabled) {
        return;
    }
    codeFont_ = codeFont;
    editorBlockSpacing_ = blockSpacing;
    editorHalfWidthInputEnabled_ = halfWidth;
    editorOverwriteModeEnabled_ = overwrite;
    editorAutoCompletionEnabled_ = autoCompletion;
    editorCompletionConfig_ = completionConfig;
    editorImeInputDisabled_ = imeDisabled;
    editorAutoWrap_ = autoWrap;
    editorScrollPastEnd_ = scrollPastEnd;
    editorSelectionBeatDisplay_ = selectionBeatDisplay;
    editorOverviewRulerEnabled_ = overviewRulerEnabled;
    emit editorSettingsChanged();
}

void WorkbenchSettings::reloadTheme()
{
    const bool darkAppearance = miacode::ui::ThemeVariantResolver::resolve(
        PreferenceDocument::preferredTheme()) == miacode::ui::ThemeVariant::Dark;
    const PreferenceDocument::ThemePalette activePalette =
        PreferenceDocument::preferredTheme() == PreferenceDocument::ThemePreference::Legacy
        ? PreferenceDocument::ThemePalette::Legacy
        : (darkAppearance
               ? PreferenceDocument::preferredDarkTheme()
               : PreferenceDocument::preferredLightTheme());
    const bool next = PreferenceDocument::themePaletteIsDark(activePalette);
    const QString nextModeToken = themeModeToken();
    const QString nextLightThemeToken = lightThemeToken();
    const QString nextDarkThemeToken = darkThemeToken();
    if (darkTheme_ == next
        && publishedThemeModeToken_ == nextModeToken
        && publishedLightThemeToken_ == nextLightThemeToken
        && publishedDarkThemeToken_ == nextDarkThemeToken) {
        return;
    }
    darkTheme_ = next;
    publishedThemeModeToken_ = nextModeToken;
    publishedLightThemeToken_ = nextLightThemeToken;
    publishedDarkThemeToken_ = nextDarkThemeToken;
    emit themeChanged();
}

void WorkbenchSettings::setThemeModeToken(const QString& token)
{
    const PreferenceDocument::ThemePreference next = PreferenceDocument::themePreferenceFromToken(token);
    if (next == PreferenceDocument::preferredTheme()) {
        return;
    }
    PreferenceDocument::setPreferredTheme(next);
    // PreferenceDocument only stores and persists — it notifies nobody. Without this the
    // stored preference changes and the timeline follows it (a QSG item reading
    // UiTheme::colors() on its next repaint), while every QML surface stays on
    // the old palette until the next launch. The OS colour-scheme change
    // already ends here; the user's own choice has to as well.
    reloadTheme();
}

void WorkbenchSettings::setLightThemeToken(const QString& token)
{
    const PreferenceDocument::ThemePalette next = PreferenceDocument::themePaletteFromToken(token);
    if (PreferenceDocument::themePaletteIsDark(next)) return;
    if (next == PreferenceDocument::preferredLightTheme()) {
        return;
    }
    PreferenceDocument::setPreferredLightTheme(next);
    reloadTheme();
}

void WorkbenchSettings::setDarkThemeToken(const QString& token)
{
    const PreferenceDocument::ThemePalette next = PreferenceDocument::themePaletteFromToken(token);
    if (!PreferenceDocument::themePaletteIsDark(next)) return;
    if (next == PreferenceDocument::preferredDarkTheme()) {
        return;
    }
    PreferenceDocument::setPreferredDarkTheme(next);
    reloadTheme();
}

void WorkbenchSettings::setEfficientSidebarEnabled(bool value)
{
    if (efficientSidebarEnabled_ == value) return;
    efficientSidebarEnabled_ = value;
    storeUiValue(kEfficientSidebarEnabled, value);
    emit efficientSidebarEnabledChanged();
}

void WorkbenchSettings::setSidebarVisible(bool value)
{
    if (sidebarVisible_ == value) return;
    sidebarVisible_ = value;
    storeUiValue(kSidebarVisible, value);
    emit sidebarVisibleChanged();
}

void WorkbenchSettings::setSidebarWidth(int value)
{
    value = qBound(kSidebarMinimumContentWidth, value, kSidebarMaximumContentWidth);
    if (sidebarWidth_ == value) return;
    sidebarWidth_ = value;
    storeUiValue(kSidebarWidth, value);
    emit sidebarWidthChanged();
}

void WorkbenchSettings::setBottomPanelVisible(bool value)
{
    if (bottomPanelVisible_ == value) return;
    bottomPanelVisible_ = value;
    storeUiValue(kBottomPanelVisible, value);
    emit bottomPanelVisibleChanged();
}

void WorkbenchSettings::setBottomPanelHeightRatio(double value)
{
    value = qBound(kBottomPanelMinimumHeightRatio, value, kBottomPanelMaximumHeightRatio);
    if (qFuzzyCompare(bottomPanelHeightRatio_, value)) return;
    bottomPanelHeightRatio_ = value;
    storeUiValue(kBottomPanelHeightRatio, value);
    emit bottomPanelHeightRatioChanged();
}

void WorkbenchSettings::setValidationShowErrors(bool value)
{
    if (validationShowErrors_ == value) return;
    validationShowErrors_ = value;
    storeUiValue(kValidationShowErrors, value);
    emit validationFilterChanged();
}

void WorkbenchSettings::setValidationShowWarnings(bool value)
{
    if (validationShowWarnings_ == value) return;
    validationShowWarnings_ = value;
    storeUiValue(kValidationShowWarnings, value);
    emit validationFilterChanged();
}

void WorkbenchSettings::setMuriShowErrors(bool value)
{
    if (muriShowErrors_ == value) return;
    muriShowErrors_ = value;
    storeUiValue(kMuriShowErrors, value);
    emit muriFilterChanged();
}

void WorkbenchSettings::setMuriShowWarnings(bool value)
{
    if (muriShowWarnings_ == value) return;
    muriShowWarnings_ = value;
    storeUiValue(kMuriShowWarnings, value);
    emit muriFilterChanged();
}

void WorkbenchSettings::setPreviewWidthRatio(double value)
{
    value = qBound(kPreviewMinimumWidthRatio, value, kPreviewMaximumWidthRatio);
    if (qFuzzyCompare(previewWidthRatio_, value)) return;
    previewWidthRatio_ = value;
    storeUiValue(kPreviewWidthRatio, value);
    emit previewWidthRatioChanged();
}

void WorkbenchSettings::setPreviewDetached(bool value)
{
    if (previewDetached_ == value) return;
    previewDetached_ = value;
    storeUiValue(kPreviewDetached, value);
    emit previewDetachedChanged();
}

void WorkbenchSettings::setPreviewCanvasFreeAspect(bool value)
{
    if (previewCanvasFreeAspect_ == value) return;
    previewCanvasFreeAspect_ = value;
    storeUiValue(kPreviewCanvasFreeAspect, value);
    emit previewCanvasFreeAspectChanged();
}

void WorkbenchSettings::setPreviewHidePv(bool value)
{
    if (previewHidePv_ == value) return;
    previewHidePv_ = value;
    storeUiValue(kPreviewHidePv, value);
    emit previewHidePvChanged();
}

void WorkbenchSettings::setEditorAppearance(int pointSize, double lineSpacingFactor)
{
    const QFont font = miacode::runtime::shared::editorFont(pointSize);
    const int blockSpacing =
        miacode::runtime::shared::blockSpacingPixelsForPointSize(pointSize, lineSpacingFactor);
    if (codeFont_ == font && editorBlockSpacing_ == blockSpacing) {
        return;
    }
    codeFont_ = font;
    editorBlockSpacing_ = blockSpacing;
    emit editorSettingsChanged();
}

void WorkbenchSettings::setEditorOverwriteModeEnabled(bool enabled)
{
    if (editorOverwriteModeEnabled_ == enabled) return;
    editorOverwriteModeEnabled_ = enabled;
    storeUiValue("editor_overwrite_mode", enabled);
    emit editorSettingsChanged();
}

void WorkbenchSettings::setEditorAutoWrap(bool enabled)
{
    if (editorAutoWrap_ == enabled) return;
    editorAutoWrap_ = enabled;
    storeUiValue(kEditorAutoWrap, enabled);
    emit editorSettingsChanged();
}

void WorkbenchSettings::setEditorScrollPastEnd(bool enabled)
{
    if (editorScrollPastEnd_ == enabled) {
        return;
    }
    editorScrollPastEnd_ = enabled;
    storeUiValue(kEditorScrollPastEnd, enabled);
    emit editorSettingsChanged();
}

void WorkbenchSettings::setEditorSelectionBeatDisplay(bool enabled)
{
    if (editorSelectionBeatDisplay_ == enabled) {
        return;
    }
    editorSelectionBeatDisplay_ = enabled;
    storeUiValue(kEditorSelectionBeatDisplay, enabled);
    emit editorSettingsChanged();
}

void WorkbenchSettings::setEditorOverviewRulerEnabled(bool enabled)
{
    if (editorOverviewRulerEnabled_ == enabled) {
        return;
    }
    editorOverviewRulerEnabled_ = enabled;
    storeUiValue(kEditorOverviewRulerEnabled, enabled);
    emit editorSettingsChanged();
}

void WorkbenchSettings::setFontSize(int value)
{
    value = qBound(12, value, 14);
    if (fontSize_ == value) return;
    fontSize_ = value;
    storeUiValue(kFontSize, value);
    emit fontSizeChanged();
}

} // namespace miacode::ui
