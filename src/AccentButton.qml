import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

Button {
    id: btn
    Material.roundedScale: theme.radius
    leftPadding: 14
    rightPadding: 14

    HoverHandler {
        cursorShape: btn.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
    }

    background: Rectangle {
        implicitWidth: 72
        implicitHeight: 34
        radius: Math.min(6, theme.radius)
        color: btn.highlighted
               ? (btn.hovered && btn.enabled ? Qt.lighter(theme.accent, 1.08) : theme.accent)
               : (btn.flat
                  ? (btn.hovered ? Qt.alpha(theme.foreground, theme.light ? 0.08 : 0.10) : "transparent")
                  : (btn.hovered ? Qt.alpha(theme.foreground, theme.light ? 0.10 : 0.14) : Qt.alpha(theme.foreground, theme.light ? 0.05 : 0.07)))
        border.color: btn.highlighted || btn.flat ? "transparent" : Qt.alpha(theme.foreground, theme.light ? 0.14 : 0.12)
        border.width: 1
        opacity: btn.enabled ? (btn.down ? 0.85 : 1.0) : 0.45

        Behavior on color { ColorAnimation { duration: 110 } }
    }

    contentItem: Label {
        text: btn.text
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        color: btn.highlighted ? theme.accentForeground : theme.foreground
        font.bold: btn.highlighted
        elide: Text.ElideRight
    }
}
