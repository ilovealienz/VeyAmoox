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
        source: player.tintedIcon(root.source.toString(), root.tint)
        width: root.size * 0.5; height: width
        sourceSize: Qt.size(width * 3, height * 3)
        opacity: root.active ? 1 : 0.92
    }
    MouseArea { id: ma; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: root.clicked() }
}
