import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// One of the pages under the game's name, underlined while it is open.
AbstractButton {
    id: tab
    property bool current: false
    property int count: 0
    property color surface: theme.background

    // Whole pixels: a layout rounds down, and the text would lose its last letters.
    implicitWidth: Math.ceil(implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: 36
    leftPadding: 12
    rightPadding: leftPadding
    bottomPadding: 3
    Accessible.role: Accessible.PageTab
    Accessible.name: text
    Accessible.selected: current
    Keys.onReturnPressed: click()
    Keys.onEnterPressed: click()

    HoverHandler { cursorShape: Qt.PointingHandCursor }

    background: Item {
        Rectangle {
            anchors.fill: parent
            anchors.bottomMargin: 3
            radius: Math.min(6, theme.radius)
            color: tab.hovered && !tab.current ? Qt.alpha(theme.foreground, 0.07) : Qt.alpha(theme.foreground, 0)
            // Where the keyboard is
            border.color: theme.foreground
            border.width: tab.visualFocus ? 2 : 0
            Behavior on color { ColorAnimation { duration: 110 } }
        }
        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 2
            visible: tab.current
            color: theme.accent
        }
    }

    contentItem: RowLayout {
        spacing: 6
        Label {
            Layout.fillWidth: true
            text: tab.text
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
            font.pixelSize: 13
            font.bold: tab.current
            color: tab.current ? theme.foreground : theme.readable(theme.secondaryText, tab.surface)
        }
        Rectangle {
            id: bubble
            visible: tab.count > 0
            implicitWidth: Math.max(number.implicitWidth + 10, 18)
            implicitHeight: 18
            radius: 9
            color: tab.current ? theme.accent : Qt.tint(tab.surface, Qt.alpha(theme.foreground, 0.14))
            Label {
                id: number
                anchors.centerIn: parent
                text: String(tab.count)
                textFormat: Text.PlainText
                font.pixelSize: 10
                font.bold: true
                color: theme.textOn(bubble.color)
            }
        }
    }
}
