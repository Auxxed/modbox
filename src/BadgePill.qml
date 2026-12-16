import QtQuick
import QtQuick.Controls

Rectangle {
    id: pill
    property string text: ""
    property string hint: "" // What it means, for the mouse and for a screen reader
    property color surface: theme.background // What it lies on
    property color pillColor: Qt.tint(surface, Qt.alpha(theme.foreground, 0.09))
    property color textColor: theme.readable(theme.secondaryText, pillColor)

    implicitWidth: Math.max(Math.ceil(label.implicitWidth) + 16, 28)
    implicitHeight: 22
    radius: Math.min(11, theme.radius)
    color: pillColor
    Accessible.role: Accessible.StaticText
    Accessible.name: hint || text

    HoverHandler { id: hover }
    ToolTip.visible: hint !== "" && hover.hovered
    ToolTip.text: hint

    Label {
        id: label
        anchors.centerIn: parent
        width: Math.min(Math.ceil(implicitWidth), pill.width - 16)
        text: pill.text
        textFormat: Text.PlainText
        color: pill.textColor
        font.pixelSize: 11
        font.bold: true
        elide: Text.ElideRight
    }
}
