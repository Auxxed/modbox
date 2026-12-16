import QtQuick

// A row in a list. The picked one is tinted with the accent and has an accent edge.
Rectangle {
    id: row
    property bool selected: false
    property bool hovered: false
    property color restingColor: "transparent"
    readonly property color ground: restingColor.a > 0 ? restingColor : theme.panel
    // What text on this row has to read against
    readonly property color surface: selected ? Qt.tint(ground, Qt.alpha(theme.accent, 0.2))
                                              : hovered ? Qt.tint(ground, Qt.alpha(theme.foreground, 0.06)) : ground

    radius: Math.min(6, theme.radius)
    color: surface
    Behavior on color { ColorAnimation { duration: 110 } }

    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 3
        radius: parent.radius > 0 ? 1 : 0
        visible: row.selected
        color: theme.accent
    }
}
