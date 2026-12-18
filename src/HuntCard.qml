import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// While Modbox looks for the mod that breaks the game: which test this is, and the answers.
Rectangle {
    id: card
    readonly property var hunt: backend.hunt
    readonly property var exit: backend.gameExit
    readonly property bool found: Boolean(hunt.found)
    readonly property bool wide: width >= 620

    objectName: "huntCard"
    visible: Boolean(hunt.running)
    implicitHeight: column.implicitHeight + 24
    radius: Math.min(4, theme.radius)
    color: theme.panel
    border.color: theme.accent

    ColumnLayout {
        id: column
        anchors.fill: parent
        anchors.margins: 12
        spacing: 8

        Label {
            objectName: "huntTitle"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            font.pixelSize: 14
            font.bold: true
            text: card.found
                  ? qsTr("Found it: %1").arg(card.hunt.found)
                  : qsTr("Finding the broken mod: test %1 of at most %2").arg(card.hunt.test || 1)
                        .arg((card.hunt.test || 1) + Math.max(0, (card.hunt.testsLeft || 1) - 1))
        }

        Label {
            objectName: "huntBody"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            font.pixelSize: 13
            color: theme.secondaryText
            text: {
                if (card.found) {
                    const needing = card.hunt.neededBy || []
                    return needing.length > 0
                           ? qsTr("With it off, %1 should work again. These need it, so they go off too: %2.")
                                 .arg(backend.currentGame.title || "").arg(needing.join(", "))
                           : qsTr("With it off, %1 should work again. A newer version of it may fix it, or its page may say what it doesn't work with.")
                                 .arg(backend.currentGame.title || "")
                }
                let text = qsTr("%1 of your mods are on for this test, %2 are off for now. Play, then say how it went.")
                               .arg(card.hunt.onCount || 0).arg(card.hunt.offCount || 0)
                if (backend.gameRunning)
                    text = qsTr("%1 is running. When you know, quit it and say how it went.").arg(backend.currentGame.title || "")
                else if (card.exit.seconds !== undefined)
                    text = card.exit.quick
                           ? qsTr("The game closed %1 seconds after it started. That looks like it's still broken.").arg(card.exit.seconds)
                           : qsTr("The game ran for %Ln minutes. Was it still broken?", "", Math.max(1, Math.round(card.exit.seconds / 60)))
                return text
            }
        }

        Label {
            Layout.fillWidth: true
            visible: !card.found && (card.hunt.testing || []).length > 0
            horizontalAlignment: Text.AlignLeft
            elide: Text.ElideRight
            maximumLineCount: 2
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            font.pixelSize: 12
            color: theme.secondaryText
            text: qsTr("Tried in this test: %1").arg((card.hunt.testing || []).join(", "))
        }

        Flow {
            Layout.fillWidth: true
            spacing: 8
            layoutDirection: Qt.application.layoutDirection

            AccentButton {
                objectName: "huntPlay"
                visible: !card.found
                enabled: !backend.busy && !backend.gameRunning
                highlighted: card.exit.seconds === undefined
                text: qsTr("Play this test")
                onClicked: backend.launchWithMods()
            }
            AccentButton {
                objectName: "huntBroken"
                visible: !card.found
                enabled: !backend.busy
                highlighted: card.exit.seconds !== undefined && Boolean(card.exit.quick)
                text: qsTr("Still broken")
                onClicked: backend.huntAnswer(true)
            }
            AccentButton {
                objectName: "huntWorks"
                visible: !card.found
                enabled: !backend.busy
                highlighted: card.exit.seconds !== undefined && !card.exit.quick
                text: qsTr("Works now")
                onClicked: backend.huntAnswer(false)
            }
            AccentButton {
                objectName: "huntTurnOff"
                visible: card.found
                enabled: !backend.busy
                highlighted: true
                text: qsTr("Turn it off")
                onClicked: backend.finishHunt(true)
            }
            AccentButton {
                objectName: "huntStop"
                flat: true
                enabled: !backend.busy
                text: card.found ? qsTr("Put everything back") : qsTr("Stop looking")
                onClicked: backend.finishHunt(false)
            }
        }
    }
}
