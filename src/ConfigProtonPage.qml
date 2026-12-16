import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    readonly property bool typingInFields: slugField.activeFocus || nexusField.activeFocus
                                           || launchCmdField.activeFocus || manualDllField.activeFocus
                                           || nexusKeyField.activeFocus

    Flickable {
        anchors.fill: parent
        anchors.margins: 20
        contentWidth: width
        contentHeight: mainCol.implicitHeight
        clip: true

        ColumnLayout {
            id: mainCol
            width: parent.width
            spacing: 16

            // Card 1: Proton & Launch Wiring
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: protonCol.implicitHeight + 28
                radius: theme.radius
                color: theme.colors.lighter_background || theme.background
                border.color: theme.colors.selection || "#333333"

                ColumnLayout {
                    id: protonCol
                    anchors.fill: parent
                    anchors.margins: 14
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Label {
                            text: qsTr("Proton & launch wiring")
                            font.pixelSize: 16
                            font.bold: true
                        }
                        BadgePill {
                            text: backend.protonReport.prefixPatched
                                  ? qsTr("Prefix wired")
                                  : (backend.protonReport.steamLaunchWired
                                     ? qsTr("Steam wired")
                                     : (backend.protonReport.isProton ? qsTr("Proton") : qsTr("Native")))
                            pillColor: (backend.protonReport.prefixPatched || backend.protonReport.steamLaunchWired)
                                       ? (theme.colors.green || theme.accent)
                                       : (theme.colors.selection || "#2a2a2a")
                            textColor: (backend.protonReport.prefixPatched || backend.protonReport.steamLaunchWired)
                                       ? "#111111"
                                       : theme.foreground
                        }
                        Item { Layout.fillWidth: true }
                        CheckBox {
                            text: qsTr("Auto-wire on deploy")
                            checked: backend.autoPatchProton
                            onToggled: backend.autoPatchProton = checked
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: theme.colors.muted || theme.foreground
                        text: backend.protonReport.summary || qsTr("Select a game to inspect Proton and DLL overrides.")
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Label {
                            text: qsTr("Steam launch options:")
                            font.pixelSize: 12
                            color: theme.colors.muted || theme.foreground
                        }
                        Label {
                            Layout.fillWidth: true
                            text: backend.protonReport.steamLaunchOption || "%command%"
                            font.family: "monospace"
                            font.pixelSize: 12
                            elide: Text.ElideMiddle
                        }
                        Button {
                            text: qsTr("Copy")
                            Material.roundedScale: theme.radius
                            onClicked: backend.copyText(backend.protonReport.steamLaunchOption || "%command%", qsTr("Steam launch option"))
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        AccentButton {
                            text: qsTr("Wire Proton prefix")
                            highlighted: true
                            enabled: Boolean(backend.protonReport.prefixExists)
                            onClicked: backend.patchProtonPrefix()
                        }
                        Button {
                            text: qsTr("Revert prefix")
                            enabled: Boolean(backend.protonReport.prefixPatched)
                            Material.roundedScale: theme.radius
                            onClicked: backend.unpatchProtonPrefix()
                        }
                        TextField {
                            id: manualDllField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Add DLL override (e.g. dinput8=n,b)")
                            onAccepted: {
                                backend.addManualDllOverride(text)
                                text = ""
                            }
                        }
                        Button {
                            text: qsTr("Add")
                            Material.roundedScale: theme.radius
                            onClicked: {
                                backend.addManualDllOverride(manualDllField.text)
                                manualDllField.text = ""
                            }
                        }
                    }
                }
            }

            // Card 2: Game Storefront & Recomp/Custom Launch Settings
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: gameSetCol.implicitHeight + 28
                radius: theme.radius
                color: theme.colors.lighter_background || theme.background
                border.color: theme.colors.selection || "#333333"

                ColumnLayout {
                    id: gameSetCol
                    anchors.fill: parent
                    anchors.margins: 14
                    spacing: 10

                    Label {
                        text: qsTr("Game storefront & launch settings")
                        font.pixelSize: 15
                        font.bold: true
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        TextField {
                            id: slugField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Thunderstore community slug")
                            text: backend.currentGame.thunderstoreSlug || ""
                        }
                        TextField {
                            id: nexusField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Nexus Mods domain")
                            text: backend.currentGame.nexusDomain || ""
                        }
                        ComboBox {
                            id: loaderBox
                            model: ["BepInEx", "UE4SS", "UnrealPak", "REDengine", "ASI/DLL", "Recomp", "SwitchMod", "Emulator", "Generic"]
                            currentIndex: Math.max(0, model.indexOf(backend.currentGame.loaderType || "Generic"))
                            Material.roundedScale: theme.radius
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        TextField {
                            id: launchCmdField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Custom launch command (optional, e.g. ./gta-sa-recomp)")
                            text: backend.currentGame.customLaunchCommand || ""
                        }
                        Button {
                            text: qsTr("Save settings")
                            Material.roundedScale: theme.radius
                            onClicked: backend.updateGameSettings(slugField.text, nexusField.text, loaderBox.currentText, launchCmdField.text)
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        TextField {
                            id: nexusKeyField
                            Layout.fillWidth: true
                            echoMode: TextInput.Password
                            placeholderText: qsTr("Nexus Mods personal API key (stored locally)")
                            text: backend.nexusApiKey
                        }
                        Button {
                            text: qsTr("Get API key")
                            Material.roundedScale: theme.radius
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Open Nexus Mods API Keys page in your browser")
                            onClicked: backend.openNexusApiKeysPage()
                        }
                        Button {
                            text: qsTr("Save key")
                            Material.roundedScale: theme.radius
                            onClicked: backend.nexusApiKey = nexusKeyField.text
                        }
                    }
                }
            }

            // Card 3: Structured Config Editor
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: Math.max(220, cfgCol.implicitHeight + 28)
                radius: theme.radius
                color: theme.colors.lighter_background || theme.background
                border.color: theme.colors.selection || "#333333"

                ColumnLayout {
                    id: cfgCol
                    anchors.fill: parent
                    anchors.margins: 14
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Label {
                            text: qsTr("Mod config editor")
                            font.pixelSize: 15
                            font.bold: true
                        }
                        ComboBox {
                            Layout.fillWidth: true
                            visible: backend.configFiles.length > 0
                            model: backend.configFiles
                            currentIndex: backend.selectedConfigIndex
                            Material.roundedScale: theme.radius
                            onActivated: backend.selectedConfigIndex = currentIndex
                        }
                    }

                    Label {
                        visible: backend.configFiles.length === 0
                        text: qsTr("No .cfg, .ini, or .toml mod config files detected for this game yet. Deploy mods or run the game once to generate configs.")
                        wrapMode: Text.Wrap
                        Layout.fillWidth: true
                        color: theme.colors.muted || theme.foreground
                    }

                    Repeater {
                        model: backend.configFields
                        delegate: Rectangle {
                            required property var modelData
                            Layout.fillWidth: true
                            implicitHeight: fieldRow.implicitHeight + 14
                            radius: Math.min(4, theme.radius)
                            color: theme.background
                            border.color: theme.colors.selection || "#333333"

                            RowLayout {
                                id: fieldRow
                                anchors.fill: parent
                                anchors.margins: 8
                                spacing: 10

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 2
                                    Label {
                                        text: "[" + modelData.section + "] " + modelData.key
                                        font.bold: true
                                        font.pixelSize: 13
                                        elide: Text.ElideRight
                                        Layout.fillWidth: true
                                    }
                                    Label {
                                        visible: modelData.description !== ""
                                        text: modelData.description
                                        font.pixelSize: 11
                                        wrapMode: Text.Wrap
                                        Layout.fillWidth: true
                                        color: theme.colors.muted || theme.foreground
                                    }
                                }

                                Switch {
                                    visible: modelData.valueType === "bool"
                                    checked: modelData.value.toLowerCase() === "true"
                                    onToggled: backend.updateConfigValue(modelData.section, modelData.key, checked ? "true" : "false")
                                }

                                TextField {
                                    visible: modelData.valueType !== "bool"
                                    Layout.preferredWidth: 180
                                    text: modelData.value
                                    onEditingFinished: {
                                        if (text !== modelData.value)
                                            backend.updateConfigValue(modelData.section, modelData.key, text)
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
