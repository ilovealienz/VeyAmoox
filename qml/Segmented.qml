import QtQuick
Row {
    id: root
    property var model: []
    property int current: 0
    signal picked(int index)
    spacing: 2
    opacity: enabled ? 1 : 0.4
    Repeater {
        model: root.model
        Rectangle {
            width: (root.width - (root.model.length - 1) * root.spacing) / root.model.length
            height: 24; radius: 4 * Theme.round
            color: index === root.current ? Theme.accent : ma.containsMouse && root.enabled ? Theme.surfaceHover : Theme.surface
            Text { font.family: Theme.font; anchors.centerIn: parent; width: parent.width - 6; horizontalAlignment: Text.AlignHCenter
                elide: Text.ElideRight; text: modelData; font.pixelSize: 12
                color: index === root.current ? Theme.accentInk : Theme.text }
            MouseArea { id: ma; anchors.fill: parent; hoverEnabled: true; enabled: root.enabled
                cursorShape: Qt.PointingHandCursor; onClicked: root.picked(index) }
        }
    }
}
