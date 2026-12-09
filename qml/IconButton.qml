import QtQuick
Item {
    id: root
    property url source
    property int size: 40
    property bool active: false
    property color activeColor: Theme.accentSoft
    property color tint: Theme.icon
    signal clicked()
    width: size; height: size
    Rectangle {
        anchors.fill: parent; radius: width / 2 * Theme.round
        color: root.active ? root.activeColor : (ma.containsMouse ? Theme.border : "transparent")
        Behavior on color { ColorAnimation { duration: 120 } }
    }
    Image {
        anchors.centerIn: parent
        source: root.source
        width: root.size * 0.5; height: width
        sourceSize: Qt.size(width * 3, height * 3)
        opacity: root.active ? 1 : 0.92
        // in the theme's icon colour (the icons are white lines; not with Qt's software renderer)
        layer.enabled: !Qt.colorEqual(root.tint, "white") && GraphicsInfo.api !== GraphicsInfo.Software
        layer.textureSize: Qt.size(width * 3, height * 3)   // stays sharp when a parent is scaled
        layer.smooth: true
        layer.effect: ShaderEffect { property color tint: root.tint; fragmentShader: "qrc:/shaders/tint.frag.qsb" }
    }
    MouseArea { id: ma; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: root.clicked() }
}
