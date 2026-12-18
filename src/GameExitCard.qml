import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The game closed soon after Modbox started it with mods: likely a crash.
Rectangle {
    id: card
    readonly property var exit: backend.gameExit
    signal showLog()

    objectName: "gameExitCard"
    visible: Boolean(exit.quick) && !backend.hunt.running
    implicitHeight: column.implicitHeight + 24
    radius: Math.min(4, theme.radius)
    color: theme.panel
    border.color: theme.colors.yellow

    ColumnLayout {
        id: column
        anchors.fill: parent
        anchors.margins: 12
        spacing: 6

        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            font.pixelSize: 14
            font.bold: true
            text: qsTr("%1 closed %2 seconds after it started").arg(card.exit.title || "").arg(card.exit.seconds || 0)
        }
        Label {
            objectName: "gameExitBlame"
            Layout.fillWidth: true
            visible: text !== ""
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            font.pixelSize: 13
            text: card.exit.blamedName
                  ? qsTr("The %1 log names %2: “%3”").arg(card.exit.log || "").arg(card.exit.blamedName).arg(card.exit.line || "")
                  : card.exit.line ? qsTr("The %1 log says: “%2”").arg(card.exit.log || "").arg(card.exit.line) : ""
        }
        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            font.pixelSize: 12
            color: theme.secondaryText
            text: qsTr("If it crashed, Modbox can find the mod that does it: you play a few short tests, with half of the mods each time.")
        }
        Flow {
            Layout.fillWidth: true
            spacing: 8
            layoutDirection: Qt.application.layoutDirection

            AccentButton {
                objectName: "gameExitTurnOff"
                visible: Boolean(card.exit.blamedId)
                enabled: !backend.busy
                text: qsTr("Turn off %1").arg(card.exit.blamedName || "")
                onClicked: {
                    backend.toggleMod(card.exit.blamedId)
                    backend.dismissGameExit()
                }
            }
            AccentButton {
                objectName: "gameExitHunt"
                visible: backend.mods.filter(mod => mod.enabled).length >= 2
                enabled: !backend.busy
                highlighted: true
                text: qsTr("Find the broken mod")
                onClicked: backend.startHunt()
            }
            AccentButton {
                visible: backend.loaderLogs.length > 0
                text: qsTr("Show log")
                onClicked: card.showLog()
            }
            AccentButton {
                flat: true
                text: qsTr("It didn't crash")
                onClicked: backend.dismissGameExit()
            }
        }
    }
}
