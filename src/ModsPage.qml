import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    signal openInstallDialog()
    signal openBrowseTab()

    property int selectedModIndex: -1

    function selectedMod() {
        if (selectedModIndex >= 0 && selectedModIndex < backend.mods.length)
            return backend.mods[selectedModIndex]
        return null
    }

    function toggleCurrentMod() {
        const m = selectedMod()
        if (m)
            backend.toggleMod(m.id)
    }

    function moveCurrentMod(delta) {
        const m = selectedMod()
        if (!m)
            return
        backend.moveMod(m.id, delta)
        selectedModIndex = Math.max(0, Math.min(backend.mods.length - 1, selectedModIndex + delta))
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 12

        // Clear banner whenever staged changes haven't been deployed to the game folder yet.
        Rectangle {
            Layout.fillWidth: true
            visible: backend.needsDeploy
            implicitHeight: pendingRow.implicitHeight + 16
            radius: Math.min(4, theme.radius)
            color: theme.colors.selection || "#2c2c2c"
            border.color: theme.accent

            RowLayout {
                id: pendingRow
                anchors.fill: parent
                anchors.margins: 8
                spacing: 10
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    font.pixelSize: 12
                    text: backend.activeProfile === "Vanilla"
                          ? qsTr("Vanilla is selected, but modded files are still active in the game folder. Click Deploy to restore clean vanilla files.")
                          : qsTr("Your mod list has unapplied changes. Click Deploy to link enabled mods into the game folder safely.")
                }
                AccentButton {
                    text: qsTr("Deploy now")
                    highlighted: true
                    onClicked: backend.deployActiveProfile()
                }
            }
        }

        // Friendly banner when on Vanilla so users immediately know how to start modding.
        Rectangle {
            Layout.fillWidth: true
            visible: backend.activeProfile === "Vanilla" && !backend.needsDeploy
            implicitHeight: vanillaInfoRow.implicitHeight + 16
            radius: Math.min(4, theme.radius)
            color: theme.colors.lighter_background || theme.background
            border.color: theme.colors.selection || "#333333"

            RowLayout {
                id: vanillaInfoRow
                anchors.fill: parent
                anchors.margins: 8
                spacing: 10
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    font.pixelSize: 12
                    color: theme.colors.muted || theme.foreground
                    text: qsTr("Vanilla keeps your game folder completely stock. Switch to Default or create a profile to add mods.")
                }
                AccentButton {
                    text: qsTr("Switch to Default")
                    highlighted: true
                    onClicked: backend.selectProfile("Default")
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            Label {
                text: qsTr("Installed mods")
                font.pixelSize: 15
                font.bold: true
            }
            Label {
                text: qsTr("Toggle on/off · higher priority wins conflicts · drag & drop files anywhere")
                color: theme.colors.muted || theme.foreground
                font.pixelSize: 12
                Layout.fillWidth: true
                elide: Text.ElideRight
            }
            Button {
                text: qsTr("Add file / URL")
                enabled: backend.activeProfile !== "Vanilla"
                Material.roundedScale: theme.radius
                onClicked: page.openInstallDialog()
            }
            Button {
                text: qsTr("Browse online")
                Material.roundedScale: theme.radius
                onClicked: page.openBrowseTab()
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            radius: theme.radius
            color: theme.colors.lighter_background || theme.background
            border.color: theme.colors.selection || "#333333"

            ListView {
                id: modList
                objectName: "modList"
                anchors.fill: parent
                anchors.margins: 8
                clip: true
                spacing: 6
                model: backend.mods
                currentIndex: page.selectedModIndex
                onCurrentIndexChanged: page.selectedModIndex = currentIndex

                delegate: Rectangle {
                    required property int index
                    required property var modelData
                    width: ListView.view.width
                    height: 62
                    radius: Math.min(4, theme.radius)
                    color: ListView.isCurrentItem
                           ? (theme.colors.selection || "#2c2c2c")
                           : theme.background
                    border.color: (modelData.conflicts && modelData.conflicts.length > 0)
                                  ? (theme.colors.yellow || "#e5c07b")
                                  : (theme.colors.selection || "#333333")

                    MouseArea {
                        anchors.fill: parent
                        onClicked: modList.currentIndex = index
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 10

                        Switch {
                            checked: modelData.enabled
                            onToggled: backend.toggleMod(modelData.id)
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 6

                                Label {
                                    text: modelData.name
                                    font.pixelSize: 14
                                    font.bold: true
                                    elide: Text.ElideRight
                                    opacity: modelData.enabled ? 1.0 : 0.55
                                }
                                BadgePill {
                                    text: "v" + modelData.version
                                }
                                BadgePill {
                                    text: modelData.kindLabel || modelData.installKind
                                    pillColor: theme.colors.selection || "#2a2a2a"
                                    textColor: theme.colors.muted || theme.foreground
                                }
                                BadgePill {
                                    visible: modelData.conflicts && modelData.conflicts.length > 0
                                    text: qsTr("%Ln conflicts", "", modelData.conflicts ? modelData.conflicts.length : 0)
                                    pillColor: theme.colors.yellow || "#d19a66"
                                    textColor: "#111111"
                                }
                                Item { Layout.fillWidth: true }
                            }

                            Label {
                                Layout.fillWidth: true
                                text: {
                                    const fileText = qsTr("%Ln files", "", modelData.files ? modelData.files.length : 0)
                                    return modelData.author !== ""
                                           ? qsTr("%1 · %2 · priority %3").arg(modelData.author, fileText).arg(modelData.priority)
                                           : qsTr("%1 · priority %2").arg(fileText).arg(modelData.priority)
                                }
                                color: theme.colors.muted || theme.foreground
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                        }

                        ToolButton {
                            text: "↑"
                            enabled: index > 0
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Load earlier")
                            onClicked: backend.moveMod(modelData.id, -1)
                        }
                        ToolButton {
                            text: "↓"
                            enabled: index < backend.mods.length - 1
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Load later (higher priority)")
                            onClicked: backend.moveMod(modelData.id, 1)
                        }
                        ToolButton {
                            text: "×"
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Remove mod from profile")
                            onClicked: backend.removeMod(modelData.id)
                        }
                    }
                }
            }

            // Friendly 3-step getting-started empty state (scrolls cleanly in small tiles)
            Flickable {
                anchors.fill: parent
                anchors.margins: 16
                visible: backend.mods.length === 0
                contentWidth: width
                contentHeight: emptyModsCol.implicitHeight
                clip: true

                ColumnLayout {
                    id: emptyModsCol
                    width: Math.min(parent.width, 460)
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: Math.max(0, Math.round((parent.height - implicitHeight) / 2))
                    spacing: 10

                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                        text: backend.activeProfile === "Vanilla"
                              ? qsTr("Clean Vanilla profile")
                              : qsTr("No mods in %1 yet").arg(backend.activeProfile)
                        font.pixelSize: 17
                        font.bold: true
                    }
                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        font.pixelSize: 12
                        color: theme.colors.muted || theme.foreground
                        text: backend.activeProfile === "Vanilla"
                              ? qsTr("Deploying Vanilla restores all backed-up originals and reverts Modbox Proton overrides.")
                              : qsTr("1. Browse online or drag & drop any .zip, .7z, .pak, or .dll onto this window.\n2. Click Deploy to symlink mods safely (originals are backed up automatically).\n3. Click Launch to play — or switch back to Vanilla anytime.")
                    }
                    RowLayout {
                        Layout.alignment: Qt.AlignHCenter
                        visible: backend.activeProfile !== "Vanilla"
                        spacing: 10
                        AccentButton {
                            text: qsTr("Browse mods")
                            highlighted: true
                            onClicked: page.openBrowseTab()
                        }
                        Button {
                            text: qsTr("Install local file")
                            Material.roundedScale: theme.radius
                            onClicked: page.openInstallDialog()
                        }
                    }
                }
            }
        }

        // Selected mod file & conflict inspector.
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: inspectorCol.implicitHeight + 20
            visible: page.selectedMod() !== null
            radius: theme.radius
            color: theme.colors.lighter_background || theme.background
            border.color: theme.colors.selection || "#333333"

            ColumnLayout {
                id: inspectorCol
                anchors.fill: parent
                anchors.margins: 10
                spacing: 4

                Label {
                    Layout.fillWidth: true
                    font.pixelSize: 12
                    font.bold: true
                    elide: Text.ElideRight
                    text: {
                        const m = page.selectedMod()
                        return m ? qsTr("Inspector: %1 (%2)").arg(m.name, m.source) : ""
                    }
                }
                Label {
                    Layout.fillWidth: true
                    font.pixelSize: 11
                    wrapMode: Text.Wrap
                    color: theme.colors.muted || theme.foreground
                    text: {
                        const m = page.selectedMod()
                        if (!m)
                            return ""
                        const files = m.files || []
                        const preview = files.slice(0, 4).join(", ") + (files.length > 4 ? " ..." : "")
                        return qsTr("Deploys to: %1").arg(preview.length > 0 ? preview : qsTr("(none)"))
                    }
                }
            }
        }
    }
}
