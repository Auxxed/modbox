import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// What is left to do before mods work in this game.
Rectangle {
    id: card
    readonly property string step: backend.setupStep
    readonly property string game: backend.currentGame.title || ""
    readonly property bool onSteam: backend.currentGame.source === "Steam"
    // Text to copy: the game's launch option, or the command that lets Flatpak see the mods.
    readonly property string snippet: step === "launchOption" ? backend.protonReport.launchOption || ""
                                      : step === "unsupported" ? backend.unsupportedCommand : ""
    readonly property bool wanted: step !== "ready" && step !== "blocked"

    objectName: "setupCard"
    visible: wanted
    implicitHeight: column.implicitHeight + 24
    radius: Math.min(4, theme.radius)
    color: theme.panel
    border.color: step === "unsupported" ? theme.outline : theme.accent

    ColumnLayout {
        id: column
        anchors.fill: parent
        anchors.margins: 12
        spacing: 8

        GridLayout {
            Layout.fillWidth: true
            // The button goes below the text when there is little room beside it.
            columns: card.width >= 520 ? 2 : 1
            columnSpacing: 12
            rowSpacing: 8

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 3
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: {
                        switch (card.step) {
                        case "firstStart": return qsTr("Start %1 once").arg(card.game)
                        case "launchOption": return qsTr("One last step for %1").arg(card.game)
                        case "unsupported": return qsTr("Modbox can't set up %1").arg(card.game)
                        default: return qsTr("First-time setup for %1").arg(card.game)
                        }
                    }
                    textFormat: Text.PlainText
                    font.pixelSize: 14
                    font.bold: true
                    elide: Text.ElideRight
                }
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    wrapMode: Text.Wrap
                    font.pixelSize: 12
                    color: theme.secondaryText
                    textFormat: Text.PlainText
                    text: {
                        switch (card.step) {
                        case "firstStart": return qsTr("Proton sets the game up the first time it runs. Start it, quit it, then click Play with Mods.")
                        case "launchOption": return card.onSteam
                                                 ? qsTr("Modbox can't reach this game's Proton settings. In Steam, open the game's Properties and paste this into Launch Options:")
                                                 : qsTr("Modbox can't reach this game's Proton settings. In your launcher, add this environment variable to the game:")
                        case "unsupported": return backend.unsupportedReason
                        default: return backend.modSetupSummary
                        }
                    }
                }
            }

            AccentButton {
                objectName: "oneClickSetupButton"
                visible: card.step === "setup"
                text: backend.busy ? qsTr("Setting up...") : qsTr("1-Click Mod Setup")
                highlighted: true
                enabled: !backend.busy
                onClicked: backend.runOneClickSetup()
            }
        }

        Label {
            objectName: "launchOption"
            Layout.fillWidth: true
            visible: card.snippet !== ""
            horizontalAlignment: Text.AlignLeft
            text: card.snippet
            textFormat: Text.PlainText
            font.family: "monospace"
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
        Flow {
            Layout.fillWidth: true
            visible: card.snippet !== ""
            spacing: 8
            AccentButton {
                text: qsTr("Copy")
                highlighted: true
                onClicked: backend.copyText(card.snippet, card.step === "launchOption" ? qsTr("launch option") : "")
            }
            AccentButton {
                objectName: "launchOptionDone"
                visible: card.step === "launchOption"
                text: qsTr("Done")
                onClicked: backend.confirmLaunchOption()
            }
        }
    }
}
