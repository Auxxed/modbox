import QtQuick

// A game's cover or a mod's picture, cropped to a square. Until it is there, and for everything
// that has none, the same quiet box shows.
Rectangle {
    id: frame
    property string path // A file on this computer
    property string url  // From a mod site, so a stranger picked it: https or nothing
    property bool wanted: true // Long lists only load what is near the view
    property int side: 36

    implicitWidth: side
    implicitHeight: side
    color: Qt.alpha(theme.foreground, 0.07)
    clip: true

    Item {
        id: box
        readonly property color ink: Qt.tint(theme.panel, Qt.alpha(theme.foreground, 0.35))
        readonly property int line: Math.max(1, Math.round(frame.side / 28))
        anchors.centerIn: parent
        width: 2 * Math.round(frame.side / 4)
        height: 2 * Math.round(frame.side / 5)
        visible: image.status !== Image.Ready

        Rectangle {
            id: lid
            width: parent.width
            height: Math.round(parent.height * 0.34)
            color: "transparent"
            border.color: box.ink
            border.width: box.line
        }
        Rectangle {
            x: box.line
            width: parent.width - 2 * x
            y: lid.height - box.line
            height: parent.height - y
            color: "transparent"
            border.color: box.ink
            border.width: box.line
        }
        Rectangle {
            anchors.horizontalCenter: parent.horizontalCenter
            y: lid.height + 2 * box.line
            width: 2 * Math.round(parent.width / 6)
            height: box.line
            color: box.ink
        }
    }

    Image {
        id: image
        objectName: "picture"
        anchors.fill: parent
        asynchronous: true
        fillMode: Image.PreserveAspectCrop
        sourceSize: Qt.size(frame.side * 2, frame.side * 2) // Sharp on a 2x screen, small in memory
        visible: status === Image.Ready
        source: {
            if (!frame.wanted)
                return ""
            if (frame.path.startsWith("/"))
                return "file://" + frame.path.split("/").map(encodeURIComponent).join("/")
            return /^https:\/\//i.test(frame.url) ? frame.url : ""
        }
    }
}
