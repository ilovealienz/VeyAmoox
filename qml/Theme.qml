pragma Singleton
import QtQuick

// Colours, shapes and fonts for the whole UI: one flat theme, the Copper palette of ilovealienz/nixos-config.
QtObject {
    id: theme

    readonly property color bg: "#2b201a"
    readonly property color panel: "#f22b201a"           // menu background (slightly see-through)
    readonly property color surface: "#35241c"           // buttons, segments, fields
    readonly property color surfaceHover: "#473c31"
    readonly property color surfaceDeep: "#1d1916"       // inset boxes
    readonly property color border: "#473c31"
    readonly property color line: "#35241c"              // separators

    readonly property color accent: "#c86f42"
    readonly property color accentHover: "#d6834f"
    readonly property color accent2: "#c86f42"
    readonly property color accent3: "#99b05f"
    readonly property color accentSoft: "#33c86f42"
    readonly property color accentLine: "#99c86f42"
    readonly property color accentInk: "#24221c"         // text on accent fills

    readonly property color heading: "#ede0c8"
    readonly property color text: "#d4a97b"
    readonly property color label: "#d4a97b"             // field labels
    readonly property color muted: "#8d744a"             // hints
    readonly property color dim: "#8d744a"

    readonly property color warn: "#e18245"
    readonly property color ok: "#99b05f"
    readonly property color okLine: "#5599b05f"
    readonly property color toast: "#e61d1916"
    readonly property color live: "#e56b55"
    readonly property color overlay: "#c71d1916"

    // the bottom bar while something plays, and the icons' colour
    readonly property color icon: "#ede0c8"
    readonly property color barTop: "#d91d1916"
    readonly property color barMid: "#d91d1916"
    readonly property color barBottom: "#d91d1916"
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
