pragma Singleton

import QtQuick
import "ThemePalettes.js" as PaletteData

QtObject {
    property bool miaMiaCode: false
    readonly property string brandName: miaMiaCode ? "MiaMiaCode" : "MiaCode"
    readonly property string brandDisplayText: {
        if (!miaMiaCode)
            return brandName
        const colors = darkTheme
            ? ["#FF7187", "#FF9A63", "#FFD166", "#C8EC75", "#76DEA3", "#68D8E8", "#79B8FF", "#9E9BFF", "#C99BFA", "#F28FD0"]
            : ["#BD2643", "#A84C13", "#8C6A00", "#5F7900", "#087749", "#007782", "#1766AE", "#4A58B8", "#824BAA", "#A72F79"]
        let result = ""
        for (let i = 0; i < brandName.length; ++i)
            result += "<font color='" + colors[i] + "'>" + brandName[i] + "</font>"
        return result
    }
    property var preferences: null
    property var appBackground: null
    property var windowChrome: null
    readonly property bool blurMaterialsEnabled: preferences ? preferences.blurMaterialsEnabled : true
    readonly property bool animationsEnabled: preferences?.animationsEnabled ?? true
    readonly property bool darkTheme: preferences ? preferences.darkTheme : true
    readonly property bool backgroundActive: appBackground
        && appBackground.enabled && appBackground.imageReadable
    readonly property bool nativeMaterialActive: windowChrome
        && blurMaterialsEnabled && windowChrome.nativeMaterialAvailable && !backgroundActive

    function animDuration(ms) { return animationsEnabled ? ms : 0 }

    readonly property var themeCatalog: PaletteData.catalog.themes
    readonly property string activeThemeToken: preferences ? preferences.activeThemeToken : "dark"
    readonly property var activeTheme: themeCatalog[activeThemeToken] || themeCatalog.dark
    readonly property real controlOverlayFloor: darkTheme ? 0.42 : 0.56

    function shiftLightness(baseColor, delta, alphaOverride = -1) {
        const c = Qt.color(baseColor)
        const l = Math.max(0.04, Math.min(0.97, c.hslLightness + delta))
        return Qt.hsla(c.hslHue >= 0 ? c.hslHue : 0, c.hslHue >= 0 ? c.hslSaturation : 0, l,
                       alphaOverride >= 0 ? alphaOverride : c.a)
    }

    function colorDistance(a, b) {
        const ca = Qt.color(a), cb = Qt.color(b)
        return Math.abs(ca.r - cb.r) + Math.abs(ca.g - cb.g) + Math.abs(ca.b - cb.b)
    }

    // Guarantees distinct resting -> hover -> selected -> pressed steps across all 16 palettes.
    function normalizeStateSet(rawState, baseHint = null, distinctSelectedHover = false) {
        const dir = darkTheme ? 1 : -1
        let hover = Qt.color(rawState.hover)
        let selected = Qt.color(rawState.selected)
        let pressed = Qt.color(rawState.pressed)
        if (baseHint !== null && colorDistance(hover, baseHint) < 0.095)
            hover = shiftLightness(baseHint, dir * 0.065)
        if (colorDistance(selected, hover) < 0.055)
            selected = shiftLightness(hover, dir * 0.055)
        const lightLift = !darkTheme && selected.hslLightness > hover.hslLightness + 0.03
        const selectedHover = !distinctSelectedHover ? selected
            : rawState.selectedHover ? Qt.color(rawState.selectedHover)
            : shiftLightness(selected, lightLift ? -0.048 : dir * 0.050)
        if (colorDistance(pressed, selected) < 0.090 || colorDistance(pressed, hover) < 0.090)
            pressed = shiftLightness(selected, lightLift ? -0.095 : dir * 0.085)
        return Object.assign({}, rawState, {
            hover: hover, selected: selected, selectedHover: selectedHover, pressed: pressed
        })
    }

    function materialStateColors(roleColors, distinctSelectedHover = false) {
        const ink = Qt.color(activeTheme.colors.text.active)
        const tint = Qt.color(roleColors ? roleColors.selected : activeTheme.colors.state.selected)
        const r = Math.min(1, Math.max(0, ink.r * 0.76 + tint.r * 0.24))
        const g = Math.min(1, Math.max(0, ink.g * 0.76 + tint.g * 0.24))
        const b = Math.min(1, Math.max(0, ink.b * 0.76 + tint.b * 0.24))
        const a = darkTheme ? [0.105, 0.17, 0.22, 0.28] : [0.075, 0.135, 0.175, 0.23]
        return {
            hover: Qt.rgba(r, g, b, a[0]),
            selected: Qt.rgba(r, g, b, a[1]),
            selectedHover: Qt.rgba(r, g, b, distinctSelectedHover ? a[2] : a[1]),
            pressed: Qt.rgba(r, g, b, a[3])
        }
    }

    readonly property var colors: {
        const palette = activeTheme.colors
        const result = Object.assign({}, palette)
        const bg = palette.background
        const roles = [
            ["state", bg.surface, false],
            ["listState", bg.panel, false],
            ["activityState", bg.activityBar, false],
            ["popupState", bg.elevated, false],
            ["buttonState", bg.elevated, true],
            ["accentState", palette.accent.primary, true],
            ["dangerState", palette.danger.primary, true]
        ]
        for (const [role, hint, distinct] of roles) {
            const normalized = normalizeStateSet(palette[role], hint, distinct)
            result[role] = backgroundActive && role !== "accentState" && role !== "dangerState"
                ? compensatedStateColorsFor(normalized, distinct)
                : normalized
        }
        if (backgroundActive) {
            result.state.menuSelection = compensatedHighlightColor(palette.state.menuSelection, 0.16)
            result.state.focusLine = compensatedHighlightColor(palette.state.focusLine, 0.08)
            result.state.lineHighlight = compensatedHighlightColor(palette.state.lineHighlight, 0.08)
            result.state.selectionHighlight = compensatedHighlightColor(palette.state.selectionHighlight, 0.16)
            result.state.textSelection = compensatedHighlightColor(palette.state.textSelection, 0.22)
        }
        return result
    }

    readonly property string uiFont: preferences ? preferences.uiFontFamily : ""
    readonly property font codeFont: preferences ? preferences.codeFont : Qt.font({pixelSize: uiFontSize})
    // 行距, in the pixels of bottom margin each text block carries.
    readonly property int codeBlockSpacing: preferences ? preferences.editorBlockSpacing : 0
    readonly property int uiFontSize: preferences ? preferences.fontSize : 13
    readonly property real uiScale: (preferences?.uiScalePercent ?? 100) / 100.0

    function iconSourceSize(width, height) {
        // IconImage does not upscale a smaller source within its display box.
        // Retain baseline resolution below 100%; the scene performs the shrink.
        const resolutionScale = Math.max(1, uiScale)
        return Qt.size(Math.ceil(width * resolutionScale), Math.ceil(height * resolutionScale))
    }
    function iconUrl(name) {
        return Qt.resolvedUrl("icons/" + name)
    }
    readonly property int headingFontSize: uiFontSize + 2
    // Section captions inside a settings page: body size, set apart from body
    // text by DemiBold and text.section; the page heading stays two steps up.
    readonly property int sectionTitleFontSize: uiFontSize
    readonly property int sectionTitleFontWeight: Font.DemiBold
    readonly property int secondaryFontSize: uiFontSize - 1
    readonly property int captionFontSize: uiFontSize - 3

    readonly property int toastTopMargin: 21
    readonly property int toastHorizontalPadding: 14
    readonly property int toastVerticalPadding: 10
    readonly property int toastContentSpacing: 8
    readonly property int toastIconSize: 16
    readonly property int toastRadius: 8
    readonly property int toastFontSize: Math.max(1, uiFontSize - 1)
    readonly property int toastHoldDuration: 900
    readonly property int toastFadeDuration: 300
    readonly property real toastSurfaceOpacity: 1.0
    readonly property int progressToastWidth: 340
    readonly property int progressToastHeight: 86
    readonly property int progressToastTopMargin: 84
    readonly property int progressToastActionHeight: 32
    readonly property int progressToastActionMinWidth: 52
    readonly property int progressToastBarHeight: 4
    readonly property int progressToastHoldDuration: 1400

    readonly property real surfaceOpacity: backgroundActive
        ? appBackground.panelAlpha / 255.0
        : 1.0

    readonly property real nativeMaterialTintOpacity: Qt.platform.os === "windows"
        ? (darkTheme ? 0.83 : 0.72)
        : (darkTheme ? 0.65 : 0.50)
    readonly property color separatorColor: Qt.tint(colors.background.panel, darkTheme
        ? Qt.rgba(1, 1, 1, 0.08) : Qt.rgba(0, 0, 0, 0.16))
    readonly property color chromeHighlightBaseColor: {
        const c = Qt.color(activeTheme.colors.background.activityBar)
        return darkTheme
            ? Qt.rgba(Math.min(1, c.r + 14 / 255),
                      Math.min(1, c.g + 15 / 255),
                      Math.min(1, c.b + 16 / 255), c.a)
            : c
    }
    readonly property var chromeStateColors: chromeStateColorsFor(nativeMaterialActive)

    function compensatedHighlightColor(baseColor, amount) {
        const source = Qt.color(baseColor)
        const target = chromeHighlightColor(amount)
        const lightness = darkTheme
            ? Math.max(source.hslLightness, target.hslLightness)
            : Math.min(source.hslLightness, target.hslLightness)
        const alpha = backgroundActive
            ? Math.max(darkTheme ? 0.20 + amount * 0.9 : 0.18 + amount * 0.9, Math.min(source.a, surfaceOpacity))
            : source.a
        return Qt.hsla(Math.max(0, source.hslHue), source.hslSaturation, lightness, Math.min(1, alpha))
    }

    function compensatedStateColorsFor(stateColors, distinctSelectedHover = false) {
        const selected = compensatedHighlightColor(stateColors.selected, 0.16)
        return Object.assign({}, stateColors, {
            hover: compensatedHighlightColor(stateColors.hover, 0.11),
            selected: selected,
            selectedHover: distinctSelectedHover
                ? compensatedHighlightColor(stateColors.selectedHover ?? stateColors.selected, 0.20)
                : selected,
            pressed: compensatedHighlightColor(stateColors.pressed, 0.24)
        })
    }

    function chromeStateColorsFor(materialActive = nativeMaterialActive) {
        return materialActive ? materialStateColors(activeTheme.colors.activityState, false) : colors.activityState
    }

    function sidebarRowStateColors(compact, materialActive = false) {
        return materialActive ? materialStateColors(activeTheme.colors.listState, false)
            : compact ? colors.popupState : colors.listState
    }

    readonly property real popupOpacity: 0.96
    readonly property int hoverTransitionDuration: animDuration(90)
    readonly property int stateTransitionDuration: animDuration(130)
    readonly property int panelSlideDuration: animDuration(170)
    readonly property int tabSlideDuration: animDuration(150)
    readonly property int iconTransitionDuration: animDuration(130)
    readonly property int iconPressDuration: animDuration(50)
    readonly property int popupEnterDuration: animDuration(95)
    readonly property int popupExitDuration: animDuration(75)
    readonly property color floatingBorderColor: darkTheme
        ? Qt.rgba(1, 1, 1, 0.10) : Qt.rgba(0, 0, 0, 0.11)
    // Frosted menu and dialog materials are independent of wallpaper visibility.
    readonly property real popupTintOpacity: darkTheme ? 0.80 : 0.82
    readonly property int popupBlurRadius: 160
    readonly property real popupBlurScale: 0.35
    readonly property real popupBlurMultiplier: 0.45
    readonly property real popupBlurSaturation: 0.08
    readonly property real dialogTintOpacity: darkTheme ? 0.93 : 0.94
    readonly property int dialogBlurRadius: 240
    readonly property real dialogBlurScale: 0.25
    readonly property real dialogBlurMultiplier: 0.60
    readonly property real dialogBlurSaturation: -0.15
    readonly property color modalScrimColor: darkTheme
        ? Qt.rgba(0, 0, 0, 0.48) : Qt.rgba(0, 0, 0, 0.30)
    readonly property real popupShadowOpacity: darkTheme ? 0.42 : 0.18
    readonly property real popupContactShadowOpacity: darkTheme ? 0.32 : 0.10
    readonly property real dialogShadowOpacity: darkTheme ? 0.50 : 0.22
    readonly property real dialogContactShadowOpacity: darkTheme ? 0.36 : 0.12
    readonly property real followHighlightOpacity: activeThemeToken === "noah" ? 0.26 : darkTheme ? 0.5 : 0.65
    readonly property color popupTintColor: {
        const c = Qt.color(colors.background.elevated)
        return Qt.rgba(c.r, c.g, c.b, popupTintOpacity)
    }
    readonly property color dialogTintColor: {
        const c = Qt.color(colors.background.panel)
        return Qt.rgba(c.r, c.g, c.b, dialogTintOpacity)
    }

    function overlayColor(baseColor, opacity) {
        if (!backgroundActive)
            return baseColor
        const c = Qt.color(baseColor)
        if (c.a <= 0)
            return c
        if (opacity !== undefined)
            return Qt.rgba(c.r, c.g, c.b, Math.min(c.a, opacity))
        if (c.a < 0.999)
            return c
        return Qt.rgba(c.r, c.g, c.b, Math.max(controlOverlayFloor, surfaceOpacity))
    }

    function emphasisOverlayColor(baseColor) {
        if (!backgroundActive)
            return baseColor
        const c = Qt.color(baseColor)
        return c.a <= 0 ? c : Qt.rgba(c.r, c.g, c.b, Math.max(0.92, surfaceOpacity))
    }

    // Content decoration may tint a surface, while surface ownership stays
    // with the surrounding panel. The cap makes that contract hold even when
    // a future palette accidentally supplies an opaque lane/stripe color.
    function contentOverlayColor(baseColor, maxOpacity = 0.12) {
        const c = Qt.color(baseColor)
        return Qt.rgba(c.r, c.g, c.b, Math.min(c.a, maxOpacity))
    }

    function surfaceColor(baseColor) {
        if (!backgroundActive)
            return baseColor
        const c = Qt.color(baseColor)
        if (!darkTheme || surfaceOpacity === 0)
            return Qt.rgba(c.r, c.g, c.b, c.a * surfaceOpacity)
        const panel = Qt.color(activeTheme.colors.background.panel)
        const shade = Math.min(1, (c.r + c.g + c.b) / (panel.r + panel.g + panel.b))
        // Darker surfaces also shade the wallpaper beneath them, retaining
        // their depth relative to the panel. Fade this shading with the fill
        // below 50%, keeping the fully transparent setting clear.
        const alpha = surfaceOpacity + (1 - surfaceOpacity) * (1 - shade)
            * Math.min(1, 2 * surfaceOpacity)
        const scale = surfaceOpacity / alpha
        return Qt.rgba(c.r * scale, c.g * scale, c.b * scale, c.a * alpha)
    }

    function nativeMaterialColor(baseColor) {
        const c = Qt.color(activeThemeToken === "dark" ? "#0C0D0E" : baseColor)
        return Qt.rgba(c.r, c.g, c.b, c.a * nativeMaterialTintOpacity)
    }

    function chromeSurfaceColor(baseColor, materialActive = nativeMaterialActive) {
        if (materialActive)
            return nativeMaterialColor(baseColor)
        return surfaceColor(baseColor)
    }

    function chromeHighlightColor(amount) {
        const c = Qt.color(activeTheme.colors.text.active)
        return Qt.tint(chromeHighlightBaseColor, Qt.rgba(c.r, c.g, c.b, amount))
    }

    // Shared UI geometry.
    readonly property int controlRadius: 6
    readonly property int compactControlRadius: 5
    readonly property int smallControlRadius: 3
    readonly property int popupRadius: 10
    readonly property int editorTabRadius: 8
    readonly property int workspaceRadius: 10
    readonly property int itemRadius: controlRadius
    readonly property int controlMinHeight: 30
    readonly property int controlHighlightHeight: 26
    readonly property int compactControlHeight: 24
    readonly property int compactFontSize: uiFontSize - 2
    readonly property int settingsRowSpacing: 10
    readonly property int settingsLabelSpacing: 4
    readonly property int panelPadding: 8
    readonly property int compactTabContentPadding: 8
    readonly property int dialogPadding: 16
    readonly property int dialogMargin: 24
    readonly property int dialogHeight: 560
    readonly property int dialogCompactHeight: 280
    readonly property int controlBorderWidth: 1
    readonly property int menuPadding: 7
    readonly property int menuRowHeight: 28
    readonly property int menuParameterRowHeight: 64
    // Default inset so adjacent HoverChrome pills do not touch.
    readonly property int chromeInsetX: 3
    readonly property int chromeInsetY: 2
    readonly property int chromePadding: 4
    readonly property int chromeHighlightOutset: 1
    readonly property int chromeMinSize: 24
    // Content inset for a chromed row. HoverChrome insets itself from the
    // control but never the content, so ChromeRow spends this on padding to
    // keep text off the highlight edge.
    readonly property int rowPaddingX: 10
    readonly property int titleBarBrandIconSize: 17
    readonly property int windowChromeRowHeight: 30
    readonly property int toolbarButtonIconSize: 16
    readonly property int toolbarButtonWidth: 30
    readonly property int toolbarButtonHeight: 28
    readonly property int toolbarButtonSpacing: 2
    function toolbarLabeledButtonWidth(metrics) {
        const textWidth = Math.ceil(Math.max(metrics.advanceWidth, metrics.boundingRect.width))
        return Math.max(toolbarButtonWidth,
            toolbarButtonIconSize + 5 + textWidth + 2 * (chromePadding + chromeInsetX))
    }
    readonly property int workspaceHeaderHeight: 34
    // Visual baseline shared by the editor tabs and workspace side headings.
    readonly property int workspaceHeaderContentOffsetY: 2
    readonly property real workspaceHeaderContentCenterY:
        workspaceHeaderHeight / 2 + workspaceHeaderContentOffsetY
    readonly property real workspaceSectionTopMargin:
        2 * workspaceHeaderContentOffsetY + (activityButtonSize - controlMinHeight) / 2
    // SplitView handle: 1px layout (same as non-interactive dividers),
    // wider invisible hit, thicker stroke only while hovered/pressed.
    readonly property int splitDividerThickness: 1
    readonly property int splitHandleActiveThickness: 3
    readonly property int splitHandleSnapThickness: 5
    readonly property int splitHandleHitExtent: 9
    readonly property int activityButtonSize: 48
    readonly property int activityIconSize: 22
    readonly property int activityIconTop: Math.round((activityButtonSize - activityIconSize) * 0.5)

    // Per-difficulty swatch, matching v1 difficultyColor() in MainWindowShared.
    readonly property var difficultyColors: [
        "#69A6FF", "#78C85A", "#DCC548", "#E35C50", "#7A4FD1", "#D548B6", "#E29A46"
    ]
    readonly property color difficultyColorFallback: "#8A8F98"
    readonly property int difficultySwatchSize: 12
    readonly property int difficultySwatchRadius: 2
    function difficultyColor(difficultyId) {
        return difficultyId >= 1 && difficultyId <= difficultyColors.length
            ? difficultyColors[difficultyId - 1]
            : difficultyColorFallback
    }
}
