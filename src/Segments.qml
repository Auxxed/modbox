import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Two or three choices next to each other, one of them picked.
Rectangle {
    id: segments
    required property var options // [{key, label}]
    property string current
    signal picked(string key)

    implicitWidth: row.implicitWidth + 6
    implicitHeight: 36
    radius: Math.min(6, theme.radius)
    color: theme.panel
    border.color: theme.hairline

    RowLayout {
        id: row
        anchors.fill: parent
        anchors.margins: 3
        spacing: 2

        Repeater {
            model: segments.options
            delegate: AbstractButton {
                id: option
                objectName: modelData.key + "Segment"
                required property var modelData
                readonly property bool active: segments.current === modelData.key
                Layout.fillWidth: true
                Layout.fillHeight: true
                implicitWidth: Math.ceil(implicitContentWidth + leftPadding + rightPadding)
                leftPadding: 10
                rightPadding: 10
                text: modelData.label
                Accessible.role: Accessible.RadioButton
                Accessible.name: text
                Accessible.checked: active
                Keys.onReturnPressed: click()
                Keys.onEnterPressed: click()
                onClicked: if (!active) segments.picked(modelData.key)

                HoverHandler { cursorShape: Qt.PointingHandCursor }

                background: Rectangle {
                    radius: Math.min(4, theme.radius)
                    color: option.active ? theme.accent
                           : option.hovered ? Qt.alpha(theme.foreground, 0.07) : Qt.alpha(theme.foreground, 0)
                    border.color: theme.foreground
                    border.width: option.visualFocus ? 2 : 0
                }
                contentItem: Label {
                    text: option.text
                    textFormat: Text.PlainText
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    elide: Text.ElideRight
                    font.pixelSize: 12
                    font.bold: option.active
                    color: option.active ? theme.accentForeground : theme.secondaryText
                }
            }
        }
    }
}
