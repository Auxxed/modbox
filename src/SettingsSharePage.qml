import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    signal openNewProfileDialog()

    property bool showAdvanced: false
    readonly property bool typingInFields: packPathField.activeFocus || r2CodeField.activeFocus
                                           || nexusKeyField.activeFocus || slugField.activeFocus
                                           || nexusField.activeFocus || launchCmdField.activeFocus
                                           || manualDllField.activeFocus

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

            // Card 1: Mod Packs (Profiles)
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: packProfCol.implicitHeight + 28
                radius: theme.radius
                color: theme.colors.lighter_background || theme.background
                border.color: theme.colors.selection || "#333333"

                ColumnLayout {
                    id: packProfCol
                    anchors.fill: parent
                    anchors.margins: 14
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        Label {
                            text: qsTr("Mod packs (profiles)")
                            font.pixelSize: 16
                            font.bold: true
                            Layout.fillWidth: true
                        }
                        Button {
                            text: qsTr("+ New pack")
                            Material.roundedScale: theme.radius
                            onClicked: page.openNewProfileDialog()
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        font.pixelSize: 12
                        color: theme.colors.muted || theme.foreground
                        text: qsTr("Switch between different sets of mods, or pick Original to play with no mods at all.")
                    }

                    Flow {
                        Layout.fillWidth: true
                        spacing: 8

                        Repeater {
                            model: backend.profiles
                            delegate: AccentButton {
                                required property var modelData
                                text: modelData.name === "Vanilla"
                                      ? qsTr("Original (No mods)")
                                      : (modelData.name === "Default" ? qsTr("Modded") : modelData.name)
                                highlighted: modelData.isActive
                                onClicked: backend.selectProfile(modelData.name)
                            }
                        }
                    }
                }
            }

            // Card 2: Share with Friends
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: shareCol.implicitHeight + 28
                radius: theme.radius
                color: theme.colors.lighter_background || theme.background
                border.color: theme.colors.selection || "#333333"

                ColumnLayout {
                    id: shareCol
                    anchors.fill: parent
                    anchors.margins: 14
                    spacing: 10

                    Label {
                        text: qsTr("Share your mod pack with friends")
                        font.pixelSize: 16
                        font.bold: true
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        font.pixelSize: 12
                        color: theme.colors.muted || theme.foreground
                        text: qsTr("Send your exact mods and settings to a friend on Wi-Fi, save a shareable pack file, or import a friend's code.")
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        font.pixelSize: 12
                        color: theme.colors.muted || theme.foreground
                        text: qsTr("Export code puts your mod list and settings on Thunderstore, where anyone with the code can open them.")
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        AccentButton {
                            text: backend.lanSharing ? qsTr("Stop Wi-Fi share") : qsTr("Share on Wi-Fi")
                            highlighted: true
                            onClicked: backend.toggleLanShare()
                        }
                        Button {
                            text: qsTr("Save pack file")
                            Material.roundedScale: theme.radius
                            onClicked: backend.exportUniversalPack()
                        }
                        Button {
                            text: qsTr("Export code")
                            enabled: !backend.busy
                            Material.roundedScale: theme.radius
                            onClicked: backend.exportR2ModmanCode()
                        }
                        Item { Layout.fillWidth: true }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        visible: backend.lanSharing
                        spacing: 8
                        BadgePill {
                            text: qsTr("LIVE ON WI-FI")
                            pillColor: theme.colors.green || theme.accent
                            textColor: "#111111"
                        }
                        Label {
                            Layout.fillWidth: true
                            text: backend.lanShareUrl
                            font.family: "monospace"
                            elide: Text.ElideMiddle
                        }
                        Button {
                            text: qsTr("Copy link")
                            Material.roundedScale: theme.radius
                            onClicked: backend.copyText(backend.lanShareUrl, qsTr("Wi-Fi share link"))
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        visible: backend.lanFirewallCommand !== ""
                        spacing: 8
                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            font.pixelSize: 12
                            color: theme.colors.muted || theme.foreground
                            text: qsTr("Your firewall is on. If your friend can't connect, run this in a terminal once: %1").arg(backend.lanFirewallCommand)
                        }
                        Button {
                            text: qsTr("Copy command")
                            Material.roundedScale: theme.radius
                            onClicked: backend.copyText(backend.lanFirewallCommand, "")
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        visible: backend.lastExportCode !== ""
                        spacing: 8
                        Label {
                            Layout.fillWidth: true
                            text: qsTr("Share code: %1").arg(backend.lastExportCode)
                            font.family: "monospace"
                            font.bold: true
                            elide: Text.ElideRight
                        }
                        Button {
                            text: qsTr("Copy code")
                            Material.roundedScale: theme.radius
                            onClicked: backend.copyText(backend.lastExportCode, qsTr("share code"))
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        TextField {
                            id: packPathField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Paste a Wi-Fi link or path to a friend's .modbox.zip pack")
                        }
                        Button {
                            text: qsTr("Import pack")
                            enabled: !backend.busy && packPathField.text.trim() !== ""
                            Material.roundedScale: theme.radius
                            onClicked: {
                                backend.importUniversalPack(packPathField.text, "")
                                packPathField.text = ""
                            }
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        TextField {
                            id: r2CodeField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Paste a friend's r2modman / Gale profile code")
                        }
                        Button {
                            text: qsTr("Import code")
                            enabled: !backend.busy && r2CodeField.text.trim() !== ""
                            Material.roundedScale: theme.radius
                            onClicked: {
                                backend.importR2ModmanCode(r2CodeField.text, "")
                                r2CodeField.text = ""
                            }
                        }
                    }
                }
            }

            // Card 3: Mod Settings (only shown when this game has editable mod settings)
            Rectangle {
                Layout.fillWidth: true
                visible: backend.configFiles.length > 0
                implicitHeight: cfgCol.implicitHeight + 28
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
                            text: qsTr("Mod settings")
                            font.pixelSize: 16
                            font.bold: true
                        }
                        ComboBox {
                            Layout.fillWidth: true
                            model: backend.configFileLabels
                            currentIndex: backend.selectedConfigIndex
                            Material.roundedScale: theme.radius
                            onActivated: backend.selectedConfigIndex = currentIndex
                        }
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
                                        text: modelData.key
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
                                    Layout.preferredWidth: 160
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

            // Card 4: Nexus Account Key (1-click setup)
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: nexusCol.implicitHeight + 28
                radius: theme.radius
                color: theme.colors.lighter_background || theme.background
                border.color: theme.colors.selection || "#333333"

                ColumnLayout {
                    id: nexusCol
                    anchors.fill: parent
                    anchors.margins: 14
                    spacing: 8

                    Label {
                        text: qsTr("Nexus Mods 1-click downloads (optional)")
                        font.pixelSize: 15
                        font.bold: true
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        font.pixelSize: 12
                        color: theme.colors.muted || theme.foreground
                        text: qsTr("Paste your free Nexus Mods personal API key so clicking \"Mod Manager Download\" on Nexus downloads mods straight into Modbox.")
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        TextField {
                            id: nexusKeyField
                            Layout.fillWidth: true
                            echoMode: TextInput.Password
                            placeholderText: qsTr("Paste Nexus Mods API key here")
                            text: backend.nexusApiKey
                        }
                        Button {
                            text: qsTr("Get free key")
                            Material.roundedScale: theme.radius
                            onClicked: backend.openNexusApiKeysPage()
                        }
                        AccentButton {
                            text: qsTr("Save")
                            highlighted: nexusKeyField.text !== backend.nexusApiKey
                            onClicked: backend.nexusApiKey = nexusKeyField.text
                        }
                    }
                }
            }

            // Card 5: Advanced / Technical Settings (collapsed by default!)
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: advCol.implicitHeight + 24
                radius: theme.radius
                color: theme.colors.lighter_background || theme.background
                border.color: theme.colors.selection || "#333333"

                ColumnLayout {
                    id: advCol
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        Button {
                            flat: true
                            text: page.showAdvanced
                                  ? qsTr("▾ Hide advanced & Linux settings")
                                  : qsTr("▸ Advanced & Linux / Proton settings")
                            onClicked: page.showAdvanced = !page.showAdvanced
                        }
                        Item { Layout.fillWidth: true }
                        Button {
                            text: qsTr("Open game folder")
                            Material.roundedScale: theme.radius
                            onClicked: backend.openGameFolder()
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: page.showAdvanced
                        spacing: 10

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            CheckBox {
                                text: qsTr("Auto-configure Proton DLL overrides")
                                checked: backend.autoPatchProton
                                onToggled: backend.autoPatchProton = checked
                            }
                            Item { Layout.fillWidth: true }
                            Button {
                                text: qsTr("Re-run 1-click setup")
                                enabled: !backend.busy
                                Material.roundedScale: theme.radius
                                onClicked: backend.runOneClickSetup()
                            }
                            Button {
                                text: qsTr("Re-apply mods")
                                Material.roundedScale: theme.radius
                                onClicked: backend.deployActiveProfile()
                            }
                            Button {
                                text: qsTr("Restore clean game")
                                Material.roundedScale: theme.radius
                                onClicked: backend.undeployCurrentGame()
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            font.pixelSize: 12
                            color: theme.colors.muted || theme.foreground
                            text: backend.protonReport.summary || ""
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            Label {
                                Layout.fillWidth: true
                                text: backend.protonReport.steamLaunchOption || "%command%"
                                font.family: "monospace"
                                font.pixelSize: 12
                                elide: Text.ElideMiddle
                            }
                            Button {
                                text: qsTr("Copy launch option")
                                Material.roundedScale: theme.radius
                                onClicked: backend.copyText(backend.protonReport.steamLaunchOption || "%command%", qsTr("launch option"))
                            }
                            Button {
                                text: qsTr("Wire Proton")
                                enabled: Boolean(backend.protonReport.prefixExists)
                                Material.roundedScale: theme.radius
                                onClicked: backend.patchProtonPrefix()
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            TextField {
                                id: manualDllField
                                Layout.fillWidth: true
                                placeholderText: qsTr("Extra DLL override (e.g. dinput8=n,b)")
                                onAccepted: {
                                    backend.addManualDllOverride(text)
                                    text = ""
                                }
                            }
                            Button {
                                text: qsTr("Add override")
                                Material.roundedScale: theme.radius
                                onClicked: {
                                    backend.addManualDllOverride(manualDllField.text)
                                    manualDllField.text = ""
                                }
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            TextField {
                                id: slugField
                                Layout.fillWidth: true
                                placeholderText: qsTr("Thunderstore slug")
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
                                model: ["BepInEx", "MelonLoader", "UE4SS", "UnrealPak", "REDengine", "ASI/DLL", "Recomp", "SwitchMod", "Emulator", "Generic"]
                                currentIndex: Math.max(0, model.indexOf(backend.currentGame.loaderType || "Generic"))
                                Material.roundedScale: theme.radius
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            TextField {
                                id: launchCmdField
                                Layout.fillWidth: true
                                placeholderText: qsTr("Custom launch command (optional)")
                                text: backend.currentGame.customLaunchCommand || ""
                            }
                            Button {
                                text: qsTr("Save game settings")
                                Material.roundedScale: theme.radius
                                onClicked: backend.updateGameSettings(slugField.text, nexusField.text, loaderBox.currentText, launchCmdField.text)
                            }
                        }
                    }
                }
            }
        }
    }
}
