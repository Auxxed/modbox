import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

Button {
    id: btn
    Material.roundedScale: theme.radius

    background: Rectangle {
        implicitWidth: 72
        implicitHeight: 34
        radius: Math.min(4, theme.radius)
        color: btn.highlighted
               ? theme.accent
               : (btn.flat
                  ? (btn.hovered ? (theme.colors.selection || "#2a2a2a") : "transparent")
                  : (btn.hovered ? (theme.colors.selection || "#343434") : (theme.colors.lighter_background || "#242424")))
        border.color: btn.highlighted || btn.flat ? "transparent" : (theme.colors.selection || "#3a3a3a")
        opacity: btn.enabled ? (btn.down ? 0.85 : 1.0) : 0.45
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
