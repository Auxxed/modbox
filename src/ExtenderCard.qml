import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A Bethesda game's script extender: what most of its mods need, and what Play then starts.
Rectangle {
    id: card
    readonly property var extender: backend.scriptExtender
    readonly property string game: backend.currentGame.title || ""

    objectName: "extenderCard"
    visible: Boolean(extender.name) && !extender.present
    implicitHeight: row.implicitHeight + 24
    radius: Math.min(4, theme.radius)
    color: theme.panel
    border.color: theme.hairline

    GridLayout {
        id: row
        anchors.fill: parent
        anchors.margins: 12
        // The button goes below the text when there is little room beside it.
        columns: card.width >= 520 ? 2 : 1
        columnSpacing: 12
        rowSpacing: 8

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 3
            Label {
                Layout.fillWidth: true
                text: qsTr("Most mods for %1 need %2").arg(card.game).arg(card.extender.name || "")
                textFormat: Text.PlainText
                font.pixelSize: 14
                font.bold: true
                elide: Text.ElideRight
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.pixelSize: 12
                color: theme.secondaryText
                textFormat: Text.PlainText
                text: card.extender.startsFromSteam
                      ? qsTr("Once it is in your mods, Play in Steam starts the game through it, and Play Original without it.")
                      : qsTr("Start the game through it to play with those mods.")
            }
        }

        AccentButton {
            objectName: "extenderButton"
            text: card.extender.automatic ? qsTr("Add %1").arg(card.extender.name || "") : qsTr("Get %1").arg(card.extender.name || "")
            highlighted: true
            enabled: !backend.busy
            onClicked: backend.addScriptExtender()
        }
    }
}
