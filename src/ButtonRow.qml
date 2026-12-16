import QtQuick
import QtQuick.Layouts

// Buttons side by side, or below each other when they don't fit in the room there is.
GridLayout {
    id: row
    required property real room
    readonly property real wanted: {
        let total = -columnSpacing
        for (const button of children)
            if (button.visible)
                total += button.implicitWidth + columnSpacing
        return total
    }
    columns: wanted > room ? 1 : Math.max(1, children.length)
    columnSpacing: 10
    rowSpacing: 8
}
