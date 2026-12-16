import QtQuick
import QtQuick.Controls

Rectangle {
    id: pill
    property string text: ""
    property color pillColor: theme.colors.selection || "#2a2a2a"
    property color textColor: theme.foreground

    implicitWidth: Math.max(label.implicitWidth + 14, 28)
    implicitHeight: 22
    radius: Math.min(4, theme.radius)
    color: pillColor

    Label {
        id: label
        anchors.centerIn: parent
        text: pill.text
        color: pill.textColor
        font.pixelSize: 11
        font.bold: true
    }
}
