import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A pack made from a Nexus collection, while files of it are missing.
Rectangle {
    id: card
    readonly property var from: backend.collection
    readonly property bool wide: width >= 620
    readonly property int done: (from.size || 0) - (from.left || 0)

    objectName: "collectionCard"
    visible: Boolean(from.name)
    implicitHeight: column.implicitHeight + 24
    radius: Math.min(4, theme.radius)
    color: theme.panel
    border.color: theme.accent

    ColumnLayout {
        id: column
        anchors.fill: parent
        anchors.margins: 12
        spacing: 8

        GridLayout {
            Layout.fillWidth: true
            columns: card.wide ? 2 : 1
            columnSpacing: 12
            rowSpacing: 8

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 3
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: qsTr("%1: %2 of %3 mods are here").arg(card.from.name || "").arg(card.done).arg(card.from.size || 0)
                    textFormat: Text.PlainText
                    font.pixelSize: 14
                    font.bold: true
                    wrapMode: Text.Wrap
                }
                Label {
                    objectName: "collectionNext"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: (card.from.elsewhere ? qsTr("Next, not on Nexus Mods: %1") : qsTr("Next: %1")).arg(card.from.next || "")
                    textFormat: Text.PlainText
                    font.pixelSize: 12
                    color: theme.secondaryText
                    elide: Text.ElideRight
                }
            }
            Flow {
                Layout.fillWidth: !card.wide
                spacing: 8
                AccentButton {
                    objectName: "collectionForget"
                    visible: !card.from.running
                    flat: true
                    text: qsTr("Leave the rest out")
                    onClicked: backend.forgetCollection()
                }
                AccentButton {
                    objectName: "collectionSkip"
                    enabled: !backend.busy
                    text: qsTr("Skip this one")
                    onClicked: backend.skipCollectionFile()
                }
                AccentButton {
                    objectName: "collectionContinue"
                    highlighted: !card.from.running
                    enabled: card.from.running || !backend.busy
                    text: card.from.running ? qsTr("Pause") : qsTr("Continue")
                    onClicked: card.from.running ? backend.pauseCollection() : backend.continueCollection()
                }
            }
        }

        ProgressBar {
            Layout.fillWidth: true
            to: card.from.size || 1
            value: card.done
        }
    }
}
