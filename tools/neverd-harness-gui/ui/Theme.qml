pragma Singleton
import QtQuick

// The look of NeverD Harness. Its colors are the workbench's: every color here
// names a role of ChromeColors.def (Visual Studio Code Dark+ and Light+ and
// the high contrast themes). Its shapes are a conversation's, not a tool
// window's: soft corners, roomy rows, a type scale and one reading column, on
// a grid of 4 pixels.
QtObject {
    id: theme
    readonly property int mode: appearance.themeMode
    readonly property bool light: appearance.light
    readonly property bool highContrast: appearance.highContrast
    property Item backdrop: null
    readonly property font baseFont: appearance.interfaceFont
    readonly property real basePointSize: baseFont.pointSize
    function chrome(name) { return appearance.chromeColor(name, mode) }
    // Keep target sizes in step with the desktop font.
    readonly property FontMetrics baseMetrics: FontMetrics { font: theme.baseFont }
    readonly property int rowHeight: Math.max(34, Math.ceil(baseMetrics.height) + 12)
    readonly property int controlHeight: rowHeight + 2
    // A navigation list has its own rhythm. Keep form controls, caption
    // targets and the composer independent of the list's spacing.
    readonly property int navigationHeight: Math.max(30, Math.ceil(baseMetrics.height) + 8)
    // Controls, cards and the conversation use progressively softer corners.
    readonly property int controlRadius: 10
    readonly property int toolRadius: 9
    readonly property int checkRadius: 4
    readonly property real radius: 14
    readonly property int chatRadius: 16
    readonly property int largeRadius: 20
    readonly property int iconSize: 16
    readonly property int spaceTiny: 4
    readonly property int spaceSmall: 8
    readonly property int spaceMedium: 16
    readonly property int spaceLarge: 24
    // The hover and focus face is smaller than a desktop pointer target.
    readonly property int iconFaceSize: iconSize + 2 * spaceTiny
    readonly property int iconFaceRadius: 5
    // Keep the painted caption clear of the frame's 8 px resize band. Grow
    // the whole strip for larger fonts without moving just the glyphs.
    readonly property int captionFaceSize: iconSize + spaceTiny
    readonly property int captionButtonSize: captionFaceSize + 2 * spaceSmall
    readonly property int topBarHeight: Math.max(captionButtonSize, 2 * Math.ceil(rowHeight / 2))
    readonly property int sidebarWidth: 268
    readonly property int sidebarNarrowWidth: 232
    readonly property int sidebarMinimumWidth: 200
    readonly property int sidebarMaximumWidth: 520
    readonly property int conversationMinimumWidth: 360
    readonly property int readingWidth: 736
    function duration(ms) {
        if (ms < 1000) return "<1s"
        const seconds = Math.floor(ms / 1000)
        const hours = Math.floor(seconds / 3600)
        const minutes = Math.floor(seconds / 60) % 60
        return (hours ? hours + "h " : "") + (hours || minutes ? minutes + "m " : "") + seconds % 60 + "s"
    }
    readonly property int dialogPadding: 24
    // The side list and the panel take the window's fill and the
    // conversation the fill of views and lists, a step apart. Only the high
    // contrast themes, where the two fills are one, part them with a line.
    readonly property bool graphite: !light && !highContrast
    // A software Shape can bleed through an empty clip, but caching a
    // fully visible glyph in a layer can make it disappear at 2x. Track
    // layout changes as well as scrolling in the transcript and tabs.
    function clipsGlyph(item, viewport, across = false) {
        if (!viewport || !item.visible || item.GraphicsInfo.api !== GraphicsInfo.Software) return false
        let start = across ? -viewport.contentX : -viewport.contentY
        for (let node = item; node && node !== viewport.contentItem; node = node.parent)
            start += across ? node.x : node.y
        return start < 0 || start + (across ? item.width : item.height) > (across ? viewport.width : viewport.height)
    }
    function tint(c, opacity) { return Qt.rgba(c.r, c.g, c.b, opacity) }
    readonly property color background: graphite ? Qt.darker(chrome("Base"), 1.6) : chrome("Window")
    readonly property color surface: graphite ? Qt.darker(chrome("Base"), 1.45) : chrome("Window")
    readonly property color navigationSurface: graphite ? chrome("Base") : surface
    readonly property var reading: readingPalette(mode, light, highContrast)
    readonly property color content: reading.content
    readonly property color emphasis: chrome("TabActiveText")
    // Give state to the workbench's icon inks, not to full-width fills.
    readonly property color activityInk: chrome("IconNavigation")
    readonly property color draftInk: chrome("IconFile")
    readonly property color resultInk: chrome("IconList")

    // Use the same file vocabulary in the tree, picker, tabs and Git.
    function fileGlyph(language) {
        if (language === "markdown") return "outline"
        return !language || language === "plain" || language === "generic" ? "file" : "code"
    }
    function fileInk(glyph) {
        if (glyph === "folder" || glyph === "open") return draftInk
        if (glyph === "outline") return resultInk
        return glyph === "file" ? secondary : activityInk
    }
    // Mix paper and ink rather than stacking tinted workbench selection
    // colors. The same steps recede on white and come forward on graphite.
    function ink(amount) { return Qt.tint(content, tint(emphasis, amount)) }
    readonly property color raised: highContrast ? chrome("Input") : light ? content : ink(0.055)
    readonly property color composer: raised
    readonly property color userBubble: highContrast ? chrome("Window")
                                      : Qt.tint(ink(light ? 0.04 : 0.065), tint(activityInk, light ? 0.055 : 0.085))
    readonly property color assistantBubble: "transparent"
    readonly property color bubbleBorder: highContrast ? chrome("Border") : "transparent"
    readonly property color code: reading.code
    readonly property color prose: reading.prose
    readonly property color inlineCode: highContrast ? content : ink(light ? 0.07 : 0.105)
    readonly property color proseLink: chrome("Link")
    readonly property color replyHeader: highContrast ? code : ink(light ? 0.065 : 0.075)
    readonly property color tableRule: highContrast ? border : Qt.tint(content, tint(text, light ? 0.16 : 0.095))

    // The settings sample must use the same paper, type and syntax as
    // an actual reply without switching the window being edited.
    function readingPalette(column, bright, contrast) {
        const role = name => appearance.chromeColor(name, column)
        const dark = !bright && !contrast
        const paper = dark ? Qt.darker(role("Base"), 1.25) : role("Base")
        const foreground = dark ? Qt.lighter(role("Text"), 1.12) : role("Text")
        const emphasisColor = role("TabActiveText")
        const mix = amount => Qt.tint(paper, tint(emphasisColor, amount))
        const body = contrast ? foreground : mix(0.92)
        const token = name => Qt.tint(appearance.themeColor(name, column),
                                      tint(foreground, contrast ? 0.34 : bright ? 0.17 : 0.13))
        return {
            content: paper, text: foreground, prose: body,
            secondary: contrast ? role("SecondaryText") : mix(bright ? 0.80 : 0.75),
            code: contrast ? role("Window") : mix(0.04),
            syntax: {
                inlineCode: contrast ? token("CodeConstant") : Qt.tint(token("CodeConstant"), tint(body, 0.58)),
                keyword: bright && !contrast ? Qt.tint(token("CodeKeyword"), tint(role("FieldFocus"), 0.58))
                                             : token("CodeKeyword"),
                control: token("CodeControl"), type: token("CodeType"), "function": token("CodeFunction"),
                variable: token("CodeVariable"), constant: token("CodeConstant"),
                number: token("CodeNumber"), string: token("CodeString"), comment: token("CodeComment"),
                added: token("DiffAdded"), removed: token("DiffRemoved")
            }
        }
    }
    readonly property var replySyntax: reading.syntax
    readonly property color lineNumber: highContrast ? secondary
                                       : Qt.tint(content, tint(text, light ? 0.70 : 0.58))
    readonly property color softLine: highContrast ? border : tint(text, light ? 0.13 : 0.085)
    readonly property color inputLine: highContrast ? chrome("InputBorder") : tint(emphasis, light ? 0.20 : 0.14)
    readonly property color composerFocus: highContrast ? focusBorder : tint(emphasis, light ? 0.56 : 0.43)
    readonly property color draftFocus: highContrast ? focusBorder
                                      : Qt.tint(Qt.tint(composer, composerFocus), tint(activityInk, 0.54))
    readonly property color chip: highContrast ? surface : tint(emphasis, 0.055)
    readonly property color hover: highContrast ? chrome("Hover") : tint(emphasis, 0.085)
    readonly property color pressed: highContrast ? chrome("ButtonPressed") : tint(emphasis, 0.155)
    // A persistent selection is distinct from a momentary press.
    readonly property color rowSelected: highContrast ? chrome("ToolButtonChecked") : tint(text, 0.105)
    readonly property color commandSelection: highContrast ? rowSelected : selected
    readonly property color commandSelectionText: highContrast ? rowSelectedText : selectedText
    readonly property color rowSelectedText: highContrast ? chrome("ToolButtonCheckedText") : text
    readonly property color pickerTitle: highContrast ? rowSelectedText : emphasis
    readonly property color pickerEdge: highContrast ? focusBorder : Qt.tint(menu, inputLine)
    readonly property color paneLine: highContrast ? chrome("Separator") : "transparent"
    readonly property color selected: chrome("ListSelection")
    readonly property color selectedText: chrome("ListSelectionText")
    readonly property color selection: chrome("Highlight")
    readonly property color selectionText: chrome("HighlightedText")
    // Softer, opaque selection across bubbles, prose and code. In contrast
    // modes keep the platform's paired highlight colors, including the ink.
    readonly property color passageSelection: highContrast ? selection : Qt.tint(content, tint(focusBorder, light ? 0.30 : 0.52))
    readonly property color passageSelectionText: highContrast ? selectionText : emphasis
    // A search hit isn't a user selection. Reuse the workbench's warm
    // listing match without changing the user's selection or code palette.
    readonly property color findMark: highContrast ? selection : appearance.themeColor("ListingHighlight", mode)
    readonly property color findText: highContrast ? selectionText : appearance.themeColor("ListingHighlightText", mode)
    readonly property color border: chrome("Separator")
    readonly property color borderStrong: chrome("FloatingWindowBorder")
    readonly property color inputBorder: inputLine
    // A pointer over a field hints at its focus ring, without filling the
    // field like a selected row. Contrast modes keep their solid edges.
    readonly property color fieldHover: highContrast ? toolHoverBorder
                                         : Qt.tint(inputLine, tint(focusBorder, 0.38))
    function fieldEdge(focused, hovered) {
        return focused ? focusBorder : hovered ? fieldHover : inputBorder
    }
    // High contrast outlines what the other themes fill.
    readonly property color primaryBorder: highContrast ? chrome("ButtonPrimaryBorder") : primary
    readonly property color toolHoverBorder: chrome("ToolBarHoverBorder")
    readonly property color shadow: chrome("Shadow")
    readonly property color text: reading.text
    readonly property color secondary: reading.secondary
    readonly property color quiet: highContrast ? chrome("PlaceholderText") : ink(light ? 0.71 : 0.60)
    readonly property color disabledText: highContrast ? chrome("DisabledText") : ink(light ? 0.52 : 0.44)
    readonly property color focusBorder: highContrast ? chrome("Focus") : chrome("FieldFocus")
    readonly property color accent: chrome("Accent")
    readonly property color link: graphite ? Qt.lighter(chrome("Link"), 1.36) : chrome("Link")
    readonly property color focus: chrome("Focus")
    // Send, Save and other primary actions share one inverse face. Reserve
    // chromatic emphasis for links, focus, selection and meaningful status.
    // Keep Send and Save on the same scale, including hover and press.
    function primaryInk(amount) { return Qt.tint(ink(amount), tint(activityInk, 0.20)) }
    readonly property color primary: highContrast ? chrome("ButtonPrimary") : primaryInk(0.96)
    readonly property color primaryHover: highContrast ? chrome("ButtonPrimaryHover") : primaryInk(0.86)
    readonly property color primaryPressed: highContrast ? chrome("ButtonPrimaryPressed") : primaryInk(0.77)
    readonly property color primaryText: highContrast ? chrome("ButtonPrimaryText") : content
    readonly property color primaryDisabled: highContrast ? chrome("ButtonPrimaryDisabled") : tint(emphasis, 0.08)
    readonly property color primaryDisabledText: highContrast ? chrome("ButtonPrimaryDisabledText") : disabledText
    readonly property color button: highContrast ? chrome("Button") : tint(emphasis, 0.035)
    readonly property color buttonHover: highContrast ? chrome("ButtonHover") : hover
    readonly property color buttonEdge: highContrast ? chrome("ButtonBorder") : tint(emphasis, 0.16)
    readonly property color disabledEdge: highContrast ? chrome("ButtonPrimaryDisabledBorder") : "transparent"
    readonly property color buttonText: highContrast ? chrome("ButtonText") : text
    readonly property color controlDisabled: highContrast ? chrome("ControlDisabled") : tint(emphasis, 0.035)
    readonly property color toolHover: highContrast ? chrome("ToolBarHover") : hover
    readonly property color iconHover: toolHover
    readonly property color checkBox: highContrast ? chrome("CheckboxBackground") : button
    readonly property color checkBoxBorder: highContrast ? chrome("CheckboxBorder") : composerFocus
    readonly property color checkBoxChecked: highContrast ? chrome("CheckboxChecked") : primary
    readonly property color checkBoxCheckedBorder: highContrast ? chrome("CheckboxCheckedBorder") : primary
    readonly property color menu: chrome("Menu")
    readonly property color menuText: chrome("MenuText")
    readonly property color menuSelection: chrome("MenuSelection")
    readonly property color menuSelectionBorder: chrome("MenuSelectionBorder")
    readonly property color menuSelectionText: chrome("MenuSelectionText")
    readonly property color menuSeparator: chrome("MenuSeparator")
    readonly property color scrollbar: chrome("ScrollbarSlider")
    readonly property color scrollbarHover: chrome("ScrollbarSliderHover")
    readonly property color scrollbarActive: chrome("ScrollbarSliderActive")
    readonly property color titleText: chrome("TitleBarText")
    readonly property color titleInactiveText: chrome("TitleBarInactiveText")
    // Keep neutral caption controls as quiet as the adjacent project
    // tools. Preserve the distinct caption roles in both contrast themes.
    readonly property color controlHover: highContrast ? chrome("WindowControlHover") : iconHover
    readonly property color controlPressed: highContrast ? chrome("WindowControlPressed") : pressed
    readonly property color closeHover: tint(chrome("WindowCloseHover"), highContrast ? 1 : 0.72)
    readonly property color closePressed: chrome("WindowClosePressed")
    readonly property color closeText: chrome("WindowCloseText")
    readonly property color windowEdge: chrome("WindowEdge")
    readonly property color windowShadow: chrome("WindowShadow")
    // Diagnostics are read as prose here, not as listing markers. Keep
    // unfinished work distinct from an error requiring intervention.
    function statusInk(role) {
        const signalColor = chrome(role)
        return highContrast ? signalColor : Qt.tint(secondary, tint(signalColor, light ? 0.60 : 0.52))
    }
    readonly property color error: statusInk("IconError")
    readonly property color attention: statusInk("IconWarning")
    // Keep notes, sheet headings and the empty state relative to the
    // interface. Reading and code sizes can be changed independently.
    readonly property real smallPointSize: basePointSize * 0.91
    readonly property real bodyPointSize: appearance.conversationPoints
    readonly property real codePointSize: appearance.codePoints
    readonly property real titlePointSize: basePointSize * 1.14
    readonly property real heroPointSize: basePointSize * 1.57
    // Behind a modal dialog, as Qt's Basic style dims, a little lighter in
    // the light themes.
    readonly property color dim: Qt.rgba(0, 0, 0, light ? 0.3 : 0.5)
    readonly property real workspaceRadius: 0
}
