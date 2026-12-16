import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A page that fills the window, and scrolls when the window is too low for what is on it.
Flickable {
    id: flick
    default property alias fields: column.data
    property alias spacing: column.spacing

    contentWidth: width
    contentHeight: Math.max(height, column.implicitHeight + 40)
    interactive: contentHeight > height
    boundsBehavior: Flickable.StopAtBounds
    clip: true
    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

    ColumnLayout {
        id: column
        x: 20
        y: 20
        width: flick.width - 40
        height: flick.contentHeight - 40
    }
}
