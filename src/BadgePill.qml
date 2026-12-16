import QtQuick
import QtQuick.Controls

Rectangle {
    id: pill
    property string text: ""
    property color pillColor: theme.selection
    property color textColor: theme.textOn(pillColor)

    implicitWidth: Math.max(label.implicitWidth + 14, 28)
    implicitHeight: 22
    radius: Math.min(4, theme.radius)
    color: pillColor

    Label {
        id: label
        anchors.centerIn: parent
        width: Math.min(implicitWidth, pill.width - 14)
        text: pill.text
        textFormat: Text.PlainText
        color: pill.textColor
        font.pixelSize: 11
        font.bold: true
        elide: Text.ElideRight
    }
}
