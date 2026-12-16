import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// Every button in the window: filled with the accent for the main action, flat for a quiet one.
Button {
    id: btn
    property color textColor: highlighted ? theme.accentForeground : theme.foreground
    property int textAlignment: Text.AlignHCenter

    // Whole pixels: a layout rounds down, and the text would lose its last letters.
    implicitWidth: Math.ceil(Math.max(implicitBackgroundWidth, implicitContentWidth + leftPadding + rightPadding))
    Material.roundedScale: theme.radius
    topInset: 0
    bottomInset: 0
    leftPadding: flat ? 12 : 20
    rightPadding: leftPadding
    verticalPadding: 8
    Keys.onReturnPressed: click()
    Keys.onEnterPressed: click()

    HoverHandler { cursorShape: Qt.PointingHandCursor }

    background: Rectangle {
        implicitWidth: 36
        implicitHeight: 36
        radius: Math.min(6, theme.radius)
        color: btn.highlighted ? (btn.hovered ? Qt.lighter(theme.accent, 1.08) : theme.accent)
                               : Qt.alpha(theme.foreground, (btn.flat ? 0 : 0.07) + (btn.hovered ? 0.07 : 0))
        Behavior on color { ColorAnimation { duration: 110 } }
        border.color: btn.highlighted || btn.flat ? "transparent" : theme.outline
        opacity: btn.enabled ? (btn.down ? 0.85 : 1.0) : 0.45

        // Where the keyboard is
        Rectangle {
            anchors.fill: parent
            anchors.margins: -3
            visible: btn.visualFocus
            radius: parent.radius > 0 ? parent.radius + 3 : 0
            color: "transparent"
            border.color: theme.foreground
            border.width: 2
        }
    }

    contentItem: Label {
        text: btn.text
        textFormat: Text.PlainText
        horizontalAlignment: btn.textAlignment
        verticalAlignment: Text.AlignVCenter
        color: btn.textColor
        opacity: btn.enabled ? 1.0 : 0.6
        font.bold: btn.highlighted || btn.font.bold
        elide: Text.ElideRight
    }
}
