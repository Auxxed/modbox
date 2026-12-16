import QtQuick
import QtQuick.Layouts

// A card with things below each other.
Rectangle {
    id: panel
    default property alias content: column.data
    property alias spacing: column.spacing

    Layout.fillWidth: true
    implicitHeight: column.implicitHeight + 28
    radius: Math.min(8, theme.radius)
    color: theme.panel
    border.color: theme.hairline

    ColumnLayout {
        id: column
        anchors.fill: parent
        anchors.margins: 14
        spacing: 10
    }
}
