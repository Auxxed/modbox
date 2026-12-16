import QtQuick

// A row in a list. The picked one also gets an accent edge: in some themes the selection
// color is the panel's own.
Rectangle {
    id: row
    property bool selected: false
    property color restingColor: "transparent"
    // What text on this row has to read against
    readonly property color surface: selected ? theme.selection
                                              : restingColor.a > 0 ? restingColor : theme.panel

    radius: Math.min(4, theme.radius)
    color: selected ? theme.selection : restingColor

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
