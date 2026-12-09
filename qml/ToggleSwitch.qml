import QtQuick
Item {
    id: root
    property bool checked: false
    signal toggled(bool value)
    width: 32; height: 18
    Rectangle { anchors.fill: parent; radius: height / 2 - 0.5; color: root.checked ? Theme.accent : Theme.surfaceHover   // (exactly half: a seam when scaled)
        Behavior on color { ColorAnimation { duration: 100 } }
        Rectangle { y: 3; x: root.checked ? parent.width - width - 3 : 3; width: 12; height: 12; radius: 6; color: Theme.light ? Theme.surface : Theme.heading
            Behavior on x { NumberAnimation { duration: 100; easing.type: Easing.OutCubic } } }
    }
    MouseArea { anchors.fill: parent; anchors.margins: -4; cursorShape: Qt.PointingHandCursor; onClicked: root.toggled(!root.checked) }
}
