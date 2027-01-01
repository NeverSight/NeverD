pragma Singleton
import QtQuick
import "Seti.js" as Seti

// The look of NeverD Harness. The workbench palette supplies the controls,
// text and syntax colors. Its shapes are a conversation's, not a tool
// window's: soft corners, roomy rows, a type scale and one reading column, on
// a grid of 4 pixels.
QtObject {
    id: theme
    readonly property int mode: appearance.themeMode
    readonly property bool light: appearance.light
    readonly property bool highContrast: appearance.highContrast
    // State changes, wheel distances and keyboard navigation are the same
    // with motion off. Only the interpolation is optional.
    readonly property bool motionAllowed: !highContrast
        && Application.styleHints.accessibility.motionPreference !== Qt.MotionPreference.ReducedMotion
    property Item backdrop: null
    readonly property font baseFont: appearance.interfaceFont
    readonly property real basePointSize: baseFont.pointSize
    function chrome(name) { return appearance.chromeColor(name, mode) }
    // Keep target sizes in step with the desktop font.
    readonly property FontMetrics baseMetrics: FontMetrics { font: theme.baseFont }
    readonly property int rowHeight: Math.max(34, Math.ceil(baseMetrics.height) + 12)
    readonly property int controlHeight: rowHeight + 2
    readonly property int compactPushMinimum: 48
    readonly property int compactPushPadding: 9
    // Menus stay compact but accommodate translated labels at large UI sizes.
    readonly property int menuWidthLimit: Math.max(440, Math.ceil(baseMetrics.height * 19))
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
    readonly property int welcomeMarkHeight: 44
    readonly property int spaceTiny: 4
    readonly property int spaceSmall: 8
    readonly property int spaceMedium: 16
    readonly property int spaceLarge: 24
    // The hover and focus face is smaller than a desktop pointer target.
    readonly property int iconFaceSize: iconSize + 2 * spaceTiny
    readonly property int iconFaceRadius: 5
    // The inset face matches adjacent tools. Keep the 36 px target and
    // title center stable as the frame and its resize margin share the edge.
    readonly property int captionButtonSize: 36
    readonly property int topBarHeight: Math.max(captionButtonSize, 2 * Math.ceil(rowHeight / 2))
    readonly property int sidebarWidth: 268
    readonly property int sidebarNarrowWidth: 232
    readonly property int sidebarMinimumWidth: 200
    readonly property int sidebarMaximumWidth: 520
    readonly property int detailsMinimumWidth: 312
    readonly property int detailsCompactWidth: 350
    readonly property int detailsMaximumWidth: 760
    readonly property int conversationMinimumWidth: 360
    readonly property int readingWidth: 736
    function keyboardFocus(reason) {
        return reason === Qt.TabFocusReason || reason === Qt.BacktabFocusReason
               || reason === Qt.ShortcutFocusReason
    }
    function duration(ms) {
        if (ms < 1000) return "<1s"
        const seconds = Math.floor(ms / 1000)
        const hours = Math.floor(seconds / 3600)
        const minutes = Math.floor(seconds / 60) % 60
        return (hours ? hours + "h " : "") + (hours || minutes ? minutes + "m " : "") + seconds % 60 + "s"
    }
    readonly property int dialogPadding: 24
    // Keep the VS Code canvas and sidebars neutral. A tiny icon tint
    // across a whole window reads as a different theme.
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
    readonly property color background: chrome("Window")
    readonly property color surface: background
    // The rail is a single step above the reading page. Keep the active
    // face well above both, without turning the whole sidebar into a card.
    readonly property color navigationSurface: graphite ? ink(0.022) : background
    readonly property var reading: readingPalette(mode, light, highContrast)
    readonly property color content: reading.content
    // Only paint the two dark workspace backgrounds. Keep the original
    // palette inputs for text, selection, bubbles and the composer.
    readonly property color projectBackground: graphite ? "#151616" : navigationSurface
    readonly property color conversationBackground: graphite ? "#171818" : content
    readonly property color emphasis: chrome("TabActiveText")
    // Give state to the workbench's icon inks, not to full-width fills.
    readonly property color filterMatch: chrome("FilterMatch")
    readonly property color activityInk: chrome("IconNavigation")
    readonly property color draftInk: chrome("IconTransform")
    readonly property color resultInk: chrome("IconList")
    readonly property color workbenchInk: chrome("IconLibrary")
    // The project itself keeps its identity; commands that open it stay neutral.
    readonly property color folderInk: chrome("IconFolder")
    readonly property color folderRowInk: chrome("RowIconFolder")
    readonly property color navigationInk: chrome("RowIconNavigation")
    function isFolderGlyph(glyph) { return glyph === "folder" || glyph === "open" }
    // Marks for headings and meaningful states, not a palette for toolbars.
    // A folder in a file tree and an Open command use different ink.
    function workspaceInk(glyph) {
        switch (glyph) {
        case "plus":
        case "pin":
        case "chats":
        case "comment": return activityInk
        case "options":
        case "settings":
        case "outline": return chrome("IconSettings")
        case "file_load":
        case "file_produce": return chrome("IconFile")
        case "edit":
        case "review": return chrome("IconEdit")
        case "dashboard":
        case "link":
        case "float": return workbenchInk
        case "check":
        case "refresh":
        case "list_remove":
        case "sync": return resultInk
        case "archive":
        case "bookmark": return draftInk
        case "stop":
        case "trash": return error
        default: return isFolderGlyph(glyph) ? folderInk : secondary
        }
    }

    // Match only the basename, never headings, truncated labels or a parent
    // folder's extension. A full filename wins over the longest suffix.
    function fileGlyph(path, language) {
        const name = (path || "").split(/[\\/]/).pop().toLowerCase()
        const exact = Seti.names["." + name]
        if (exact) return exact
        if (/^(dockerfile|containerfile)\./.test(name)) return Seti.languages[".dockerfile"]
        if (/^compose(\..+)?\.ya?ml$|docker.*compose.*\.ya?ml$/.test(name))
            return Seti.languages[".dockercompose"]
        if (name.startsWith(".env.")) return Seti.languages[".dotenv"]
        for (let i = name.indexOf("."); i >= 0; i = name.indexOf(".", i + 1)) {
            const icon = Seti.suffixes[name.slice(i)]
            if (icon) return icon
        }
        return Seti.languages["." + (language || "")] || Seti.fallback
    }
    // A managed image and a native DLL share a suffix. Prefer the known
    // reader for an analysis object; ordinary project files still use names.
    function objectGlyph(path, reader) {
        switch (reader) {
        case "lua": case "python": case "java": case "wasm": return codeGlyph(reader)
        case "cil": return codeGlyph("asm")
        default: return fileGlyph(path)
        }
    }
    // Fence labels can be language IDs or short extensions, not filenames.
    function codeGlyph(language) {
        const key = "." + (language || "").toLowerCase()
        return Seti.languages[key] || Seti.suffixes[key] || "code"
    }
    // Keep color in the glyph. Derive ink from the current workbench, once
    // per theme, so a selected file doesn't lose its identity on a gray row.
    readonly property var filePalette: ({
        blue: navigationInk,
        cyan: chrome("RowIconLibrary"),
        jade: Qt.tint(chrome("RowIconList"), tint(resultInk, 0.55)),
        green: chrome("RowIconEdit"),
        violet: Qt.tint(chrome("LinkVisited"), tint(navigationInk, 0.4)),
        sand: Qt.tint(chrome("RowIconTransform"), tint(secondary, 0.22)),
        copper: chrome("RowIconSearch"),
        rose: Qt.tint(chrome("IconAnalysis"), tint(chrome("LinkVisited"), 0.4)),
        muted: secondary
    })
    function fileInk(glyph) {
        if (isFolderGlyph(glyph)) return folderRowInk
        if (highContrast) return text
        const icon = glyph.startsWith("_") ? Seti.icons[glyph] : null
        return icon ? filePalette[icon[1]] : activityInk
    }
    // Mix paper and ink rather than stacking tinted workbench selection
    // colors. The same steps recede on white and come forward on graphite.
    function ink(amount) { return Qt.tint(content, tint(emphasis, amount)) }
    readonly property color raised: chrome("ChatInput")
    // Keep the large draft on the same neutral scale as the conversation.
    // A small change of depth signals focus without recoloring the perimeter.
    readonly property color composer: highContrast ? raised : ink(light ? 0.088 : 0.056)
    readonly property color composerActive: graphite ? Qt.tint(raised, tint(content, 0.40)) : raised
    // Separate stacked fields from the rail by their fill, not a bright rim.
    readonly property color fieldPaper: highContrast ? raised : ink(light ? 0.105 : 0.076)
    readonly property color fieldActive: highContrast ? raised : light ? content : ink(0.117)
    // A list or a preview inside a sheet sits just above its surroundings.
    // The darker reading page belongs to the full workspace, not these insets.
    readonly property color toolPaper: graphite ? ink(0.09) : content
    readonly property color draftLine: highContrast ? inputLine : composer
    readonly property color userBubble: highContrast ? chrome("Window") : ink(light ? 0.063 : 0.093)
    readonly property color assistantBubble: "transparent"
    readonly property color bubbleBorder: highContrast ? chrome("Border") : "transparent"
    readonly property color code: reading.code
    readonly property color prose: reading.prose
    readonly property color inlineCode: highContrast ? content : ink(light ? 0.075 : 0.098)
    readonly property color proseLink: link
    readonly property color replyHeader: highContrast ? code : ink(light ? 0.053 : 0.065)
    // The light navigation panel and a reply header have almost the same
    // value. A detail card needs to stand apart on both reading surfaces.
    readonly property color detailPaper: highContrast ? surface : light ? fieldPaper : replyHeader
    readonly property color tableRule: highContrast ? border : ink(light ? 0.122 : 0.095)

    // The settings sample must use the same paper, type and syntax as
    // an actual reply without switching the window being edited.
    function readingPalette(column, bright, contrast) {
        const role = name => appearance.chromeColor(name, column)
        const dark = !bright && !contrast
        const paper = dark ? Qt.darker(role("Base"), 1.25) : role("Base")
        const foreground = dark ? Qt.tint(role("Text"), tint(role("TabActiveText"), 0.28)) : role("Text")
        const body = appearance.themeColor("CodeDefault", column)
        const mix = amount => Qt.tint(paper, tint(role("TabActiveText"), amount))
        const token = name => Qt.tint(appearance.themeColor(name, column),
                                      tint(foreground, contrast ? 0.34 : bright ? 0.17 : 0.13))
        return {
            content: paper, text: foreground,
            // Long answers are brighter than controls. Keep code and
            // inline tokens tied to their syntax palette.
            prose: dark ? Qt.tint(body, tint(role("TabActiveText"), 0.48)) : body,
            secondary: contrast ? role("SecondaryText") : mix(bright ? 0.76 : 0.64),
            code: contrast ? role("Window") : role("AlternateBase"),
            syntax: {
                inlineCode: contrast ? token("CodeConstant") : Qt.tint(token("CodeConstant"), tint(body, bright ? 0.45 : 0.36)),
                keyword: token("CodeKeyword"),
                control: token("CodeControl"), type: token("CodeType"), "function": token("CodeFunction"),
                variable: token("CodeVariable"), constant: token("CodeConstant"),
                number: token("CodeNumber"), string: token("CodeString"), comment: token("CodeComment"),
                added: token("DiffAdded"), removed: token("DiffRemoved")
            }
        }
    }
    readonly property var replySyntax: reading.syntax
    readonly property color lineNumber: highContrast ? secondary
                                       : Qt.tint(content, tint(text, light ? 0.74 : 0.66))
    readonly property color softLine: highContrast ? border : tint(text, light ? 0.13 : 0.085)
    // Composite long rail dividers against the reading page, not the
    // different window or sheet backgrounds behind each split.
    readonly property color navigationLine: highContrast ? border : ink(light ? 0.10 : 0.063)
    // An internal rule follows the surface it divides, even on a raised sheet.
    readonly property color sectionLine: highContrast ? border : tint(text, 0.055)
    readonly property color inputLine: highContrast ? chrome("InputBorder") : tint(emphasis, light ? 0.20 : 0.14)
    readonly property color quietFocus: highContrast ? focusBorder : tint(emphasis, light ? 0.56 : 0.43)
    readonly property color buttonFocus: highContrast ? focusBorder : Qt.tint(content, quietFocus)
    // Keep the resting paper at the perimeter even when the center lifts.
    readonly property color fieldLine: highContrast ? inputLine : fieldPaper
    readonly property color chip: highContrast ? surface : tint(emphasis, 0.055)
    readonly property color hover: highContrast ? chrome("Hover") : tint(emphasis, 0.055)
    readonly property color pressed: highContrast ? chrome("ButtonPressed") : tint(emphasis, 0.155)
    // Project rows and moving keyboard selections share a neutral face.
    // In a picker the title and return glyph identify the current row.
    function selectionOn(paper) {
        if (highContrast) return chrome("ToolButtonChecked")
        return Qt.tint(paper, graphite ? tint(emphasis, 0.112) : tint(text, 0.126))
    }
    readonly property color rowSelected: selectionOn(content)
    // Selection must remain stronger than hover on the lighter file list.
    readonly property color toolRowSelected: selectionOn(toolPaper)
    readonly property color rowSelectedText: highContrast ? chrome("ToolButtonCheckedText") : emphasis
    readonly property color navigationText: highContrast ? text : Qt.tint(text, tint(navigationSurface, light ? 0.08 : 0.044))
    readonly property color pickerTitle: highContrast ? rowSelectedText : emphasis
    // Lift an open list off the rail with opaque paper, not a bright frame.
    // Hover, keyboard selection and the saved choice are separate states.
    readonly property color pickerPaper: highContrast || light ? menu : ink(0.074)
    readonly property color pickerEdge: highContrast ? focusBorder
        : Qt.tint(pickerPaper, tint(windowEdge, light ? 0.115 : 0.38))
    readonly property color pickerRow: highContrast ? rowSelected
        : Qt.tint(pickerPaper, tint(emphasis, light ? 0.073 : 0.076))
    readonly property color paneLine: highContrast ? chrome("Separator") : "transparent"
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
    function diffPaper(ink, picked) {
        return tint(ink, picked ? 0.16 : light ? 0.075 : 0.085)
    }
    readonly property color inputBorder: inputLine
    // High contrast outlines what the other themes fill.
    readonly property color primaryBorder: highContrast ? chrome("ButtonPrimaryBorder") : primary
    readonly property color toolHoverBorder: chrome("ToolBarHoverBorder")
    readonly property color shadow: chrome("Shadow")
    readonly property color text: reading.text
    readonly property color secondary: reading.secondary
    readonly property color quiet: highContrast ? chrome("PlaceholderText") : ink(light ? 0.70 : 0.63)
    readonly property color disabledText: highContrast ? chrome("DisabledText") : ink(light ? 0.52 : 0.44)
    readonly property color focusBorder: chrome("Focus")
    readonly property color accent: chrome("Accent")
    // A link must also read on a bubble or a selected navigation row.
    readonly property color link: graphite ? Qt.lighter(chrome("Link"), 1.12) : chrome("Link")
    readonly property color focus: chrome("Focus")
    // Send, Save and other primary actions share one inverse face. Reserve
    // chromatic emphasis for links, focus, selection and meaningful status.
    // Keep Send and Save on the same scale, including hover and press.
    readonly property color primary: highContrast ? chrome("ButtonPrimary") : ink(0.96)
    readonly property color primaryHover: highContrast ? chrome("ButtonPrimaryHover") : ink(0.86)
    readonly property color primaryPressed: highContrast ? chrome("ButtonPrimaryPressed") : ink(0.77)
    readonly property color primaryText: highContrast ? chrome("ButtonPrimaryText") : content
    readonly property color primaryDisabled: highContrast ? chrome("ButtonPrimaryDisabled") : tint(emphasis, 0.08)
    readonly property color primaryDisabledText: highContrast ? chrome("ButtonPrimaryDisabledText") : disabledText
    // Secondary actions step from a soft face to hover, then pressed.
    readonly property color button: highContrast ? chrome("Button") : hover
    readonly property color buttonHover: highContrast ? chrome("ButtonHover") : tint(emphasis, 0.10)
    readonly property color buttonEdge: highContrast ? chrome("ButtonBorder") : "transparent"
    readonly property color disabledEdge: highContrast ? chrome("ButtonPrimaryDisabledBorder") : "transparent"
    readonly property color buttonText: highContrast ? chrome("ButtonText") : text
    readonly property color controlDisabled: highContrast ? chrome("ControlDisabled") : tint(emphasis, 0.035)
    readonly property color toolHover: highContrast ? chrome("ToolBarHover") : hover
    readonly property color iconHover: toolHover
    readonly property color checkBox: highContrast ? chrome("CheckboxBackground") : button
    readonly property color checkBoxBorder: highContrast ? chrome("CheckboxBorder") : quietFocus
    readonly property color checkBoxChecked: highContrast ? chrome("CheckboxChecked") : primary
    readonly property color checkBoxCheckedBorder: highContrast ? chrome("CheckboxCheckedBorder") : primary
    readonly property color menu: chrome("Menu")
    readonly property color menuText: chrome("MenuText")
    readonly property color menuSelection: highContrast ? chrome("MenuSelection") : pickerRow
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
    readonly property color error: chrome("IconError")
    readonly property color attention: highContrast ? chrome("IconWarning")
        : Qt.tint(secondary, tint(chrome("IconWarning"), light ? 0.60 : 0.52))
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
