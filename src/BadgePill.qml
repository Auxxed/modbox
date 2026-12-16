import QtQuick
import QtQuick.Controls

Rectangle {
    id: pill
    property string text: ""
    property color pillColor: Qt.alpha(theme.foreground, theme.light ? 0.08 : 0.10)
    property color textColor: theme.foreground

    implicitWidth: Math.max(label.implicitWidth + 16, 28)
    implicitHeight: 22
    radius: theme.radius > 0 ? Math.min(11, height / 2) : 0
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
