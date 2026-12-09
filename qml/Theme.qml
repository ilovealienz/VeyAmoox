pragma Singleton
import QtQuick

// Colours, shapes and fonts for the whole UI. Most palettes are from ilovealienz/nixos-config's Prism theme and
// Catppuccin is Catppuccin Mocha; `name` is set from the saved choice (Main.qml).
QtObject {
    id: theme

    property string name: "Copper"
    property bool opaque: false   // no see-through menus, toasts and bar (Main.qml)
    property var custom: ({})   // from ~/.config/VeyAmoox/themes/*.json (Main.qml)
    readonly property var builtinNames: ["Copper", "Crimson", "Moss", "Ocean", "Catppuccin", "Blush Night", "Grey", "Copper Light", "Blush"]
    readonly property var builtin: ({
        "Copper":       { deep: "#1d1916", bg: "#2b201a", alt: "#35241c", surface: "#473c31", fg: "#d4a97b", bright: "#ede0c8", muted: "#8d744a", accent: "#c86f42", onAccent: "#24221c", red: "#e56b55", orange: "#e18245", green: "#99b05f" },
        "Copper Light": { light: true, deep: "#e8dfcb", bg: "#f4eee0", alt: "#fbf8f0", surface: "#ddd0b5", fg: "#4a3b28", bright: "#2a2017", muted: "#76634a", accent: "#9c5a08", onAccent: "#fbf8f0", red: "#ac3a26", orange: "#a34f14", green: "#4f6e1c" },
        "Moss":         { deep: "#181b15", bg: "#1f231b", alt: "#272d21", surface: "#3a4231", fg: "#c2c79a", bright: "#e6e8d2", muted: "#7f8a5c", accent: "#9bb35a", onAccent: "#1f231b", red: "#e56b55", orange: "#e18245", green: "#99b05f" },
        "Ocean":        { deep: "#161b21", bg: "#1c232b", alt: "#222c36", surface: "#34404d", fg: "#a9bcd0", bright: "#dde6ef", muted: "#6f8296", accent: "#5fa8d3", onAccent: "#16202a", red: "#e56b55", orange: "#e18245", green: "#99b05f" },
        "Blush Night":  { deep: "#1c1519", bg: "#251c22", alt: "#2e232a", surface: "#45343e", fg: "#e9c4d4", bright: "#fbe8f0", muted: "#a68796", accent: "#f2a7c6", onAccent: "#3a1f2c", red: "#ec7186", orange: "#eba26c", green: "#a9c48b" },
        "Crimson":      { deep: "#1b1414", bg: "#241a1a", alt: "#2e1f1f", surface: "#463131", fg: "#dcb0aa", bright: "#f2e1de", muted: "#93706b", accent: "#d9534f", onAccent: "#241a1a", red: "#ff6b5e", orange: "#e18245", green: "#99b05f" },
        "Catppuccin":   { deep: "#181825", bg: "#1e1e2e", alt: "#313244", surface: "#45475a", fg: "#bac2de", bright: "#cdd6f4", muted: "#7f849c", accent: "#cba6f7", onAccent: "#1e1e2e", red: "#f38ba8", orange: "#fab387", green: "#a6e3a1" },
        "Grey":         { deep: "#181818", bg: "#202020", alt: "#292929", surface: "#383838", fg: "#b8b8b8", bright: "#dcdcdc", muted: "#7a7a7a", accent: "#a0a0a0", onAccent: "#202020", red: "#b87070", orange: "#b89870", green: "#8aa88a" },
        "Blush":        { light: true, icon: "#e0789f", deep: "#fde4ee", bg: "#fff2f7", alt: "#fffafc", surface: "#fad4e3", fg: "#6e4a5a", bright: "#4d2f3d", muted: "#a5808f", accent: "#f09ebf", onAccent: "#5a2c40", red: "#d9536b", orange: "#d98a4e", green: "#6f9a52" },
    })
    readonly property var names: builtinNames.concat(Object.keys(custom).filter(k => !builtin[k]).sort())
    // the colours a custom theme leaves out, from its bg, fg and accent
    function filled(c) {
        const base = builtin[c.light ? "Copper Light" : "Copper"];
        const bg = c.bg || base.bg, fg = c.fg || base.fg, accent = c.accent || base.accent;
        return Object.assign({}, base, {
            deep: c.light ? Qt.darker(bg, 1.05) : Qt.darker(bg, 1.3),
            alt: c.light ? Qt.lighter(bg, 1.03) : Qt.lighter(bg, 1.25),
            surface: c.light ? Qt.darker(bg, 1.1) : Qt.lighter(bg, 1.7),
            bright: c.light ? Qt.darker(fg, 1.5) : Qt.lighter(fg, 1.2),
            muted: Qt.tint(fg, Qt.alpha(bg, 0.45)),
            accent: accent, onAccent: bg, fg: fg, bg: bg
        }, c);
    }
    readonly property var palettes: {
        const all = Object.assign({}, builtin);
        for (const k in custom) all[k] = filled(custom[k]);
        return all;
    }
    readonly property var p: palettes[name] || palettes["Copper"]
    readonly property bool light: p.light === true

    readonly property color bg: p.bg
    readonly property color panel: Qt.alpha(p.bg, opaque ? 1 : 0.95)   // menu background (slightly see-through)
    readonly property color surface: p.alt                        // buttons, segments, fields
    readonly property color surfaceHover: p.surface
    readonly property color surfaceDeep: p.deep                   // inset boxes
    readonly property color border: p.surface
    readonly property color line: p.alt                           // separators

    readonly property color accent: p.accent
    readonly property color accentHover: Qt.lighter(p.accent, 1.1)
    readonly property color accent2: p.accent
    readonly property color accent3: p.green
    readonly property color accentSoft: Qt.alpha(p.accent, 0.2)
    readonly property color accentLine: Qt.alpha(p.accent, 0.6)
    readonly property color accentInk: p.onAccent                 // text on accent fills

    readonly property color heading: p.bright
    readonly property color text: p.fg
    readonly property color label: p.fg                           // field labels
    readonly property color muted: p.muted                        // hints
    readonly property color dim: p.muted

    readonly property color warn: p.orange
    readonly property color ok: p.green
    readonly property color okLine: Qt.alpha(p.green, 0.33)
    readonly property color toast: Qt.alpha(p.deep, opaque ? 1 : 0.9)
    readonly property color live: p.red
    readonly property color overlay: Qt.alpha(p.deep, opaque ? 1 : 0.78)

    // the bottom bar while something plays, and the icons' colour
    readonly property color icon: p.icon || (light ? p.accent : p.bright)
    readonly property color barTop: Qt.alpha(p.deep, opaque ? 1 : 0.85)
    readonly property color barMid: barTop
    readonly property color barBottom: barTop
    readonly property bool barSolid: false
    readonly property real round: 0.25                   // corner radius factor
    readonly property int edge: 0                        // hard button edge in px, 0 = none
    readonly property string font: "Inter"
    readonly property string headFont: font
    readonly property real headScale: 1.0
    readonly property bool headCaps: false

    // selected / primary elements: plain accent, no gradient
    readonly property Gradient sunset: Gradient {
        GradientStop { position: 0.0; color: theme.accent }
        GradientStop { position: 1.0; color: theme.accent }
    }
    readonly property Gradient sunsetHover: Gradient {
        GradientStop { position: 0.0; color: theme.accentHover }
        GradientStop { position: 1.0; color: theme.accentHover }
    }

    readonly property string logo: "icons/logo.svg"
}
