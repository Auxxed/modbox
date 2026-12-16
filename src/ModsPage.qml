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

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 14

        // 1-Click Mod Setup card (automatically hides once loader + Proton setup is complete!)
        Rectangle {
            Layout.fillWidth: true
            visible: Boolean(backend.currentGame.modsAvailable) && !backend.modSetupReady
            implicitHeight: setupRow.implicitHeight + 24
            radius: Math.min(4, theme.radius)
            color: theme.colors.lighter_background || theme.background
            border.color: theme.accent
            border.width: 1

            RowLayout {
                id: setupRow
                anchors.fill: parent
                anchors.margins: 12
                spacing: 12

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 3
                    Label {
                        text: qsTr("First-time setup for %1").arg(backend.currentGame.title || "")
                        font.pixelSize: 14
                        font.bold: true
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        font.pixelSize: 12
                        color: theme.colors.muted || theme.foreground
                        text: backend.modSetupSummary
                    }
                }

                AccentButton {
                    objectName: "oneClickSetupButton"
                    text: backend.busy ? qsTr("Setting up...") : qsTr("1-Click Mod Setup")
                    highlighted: true
                    enabled: !backend.busy
                    onClicked: backend.runOneClickSetup()
                }
            }
        }

        // Calm banner if user paused mods (Vanilla mode)
        Rectangle {
            Layout.fillWidth: true
            visible: backend.activeProfile === "Vanilla"
            implicitHeight: pausedRow.implicitHeight + 16
            radius: Math.min(4, theme.radius)
            color: theme.colors.lighter_background || theme.background
            border.color: theme.colors.selection || "#333333"

            RowLayout {
                id: pausedRow
                anchors.fill: parent
                anchors.margins: 8
                spacing: 10
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    font.pixelSize: 13
                    text: qsTr("Mods are turned off — this game is in Original mode.")
                }
                AccentButton {
                    text: qsTr("Turn mods on")
                    highlighted: true
                    onClicked: backend.selectProfile("Default")
                }
            }
        }

        // Top action row (only shown once at least one mod is installed)
        RowLayout {
            Layout.fillWidth: true
            visible: backend.mods.length > 0
            spacing: 10

            Label {
                text: qsTr("Active mods — flip any switch on or off")
                color: theme.colors.muted || theme.foreground
                font.pixelSize: 13
                Layout.fillWidth: true
                elide: Text.ElideRight
            }
            Button {
                visible: (backend.currentGame.thunderstoreSlug || "") !== "" && backend.outdatedModCount === 0
                enabled: !backend.busy
                text: qsTr("Check updates")
                Material.roundedScale: theme.radius
                onClicked: backend.checkModUpdates()
            }
            AccentButton {
                visible: backend.outdatedModCount > 0
                enabled: !backend.busy
                text: qsTr("Update all (%1)").arg(backend.outdatedModCount)
                highlighted: true
                onClicked: backend.updateAllMods()
            }
            Button {
                text: qsTr("Add mod file")
                Material.roundedScale: theme.radius
                onClicked: page.openInstallDialog()
            }
            AccentButton {
                text: qsTr("Get more mods")
                highlighted: true
                onClicked: page.openBrowseTab()
            }
        }

        // Main mods card area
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
                anchors.margins: 10
                clip: true
                spacing: 8
                model: backend.mods
                currentIndex: page.selectedModIndex
                onCurrentIndexChanged: page.selectedModIndex = currentIndex

                delegate: Rectangle {
                    required property int index
                    required property var modelData
                    width: ListView.view.width
                    height: 64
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
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        spacing: 12

                        Switch {
                            checked: modelData.enabled
                            onToggled: backend.toggleMod(modelData.id)
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                Label {
                                    text: modelData.name
                                    font.pixelSize: 15
                                    font.bold: true
                                    elide: Text.ElideRight
                                    opacity: modelData.enabled ? 1.0 : 0.5
                                }
                                BadgePill {
                                    visible: modelData.conflicts && modelData.conflicts.length > 0
                                    text: modelData.conflictSummary
                                          ? qsTr("Overlaps: %1").arg(modelData.conflictSummary)
                                          : qsTr("Overlaps another mod")
                                    pillColor: theme.colors.yellow || "#d19a66"
                                    textColor: "#111111"
                                }
                                Item { Layout.fillWidth: true }
                            }

                            Label {
                                Layout.fillWidth: true
                                text: modelData.author !== ""
                                      ? qsTr("by %1 · v%2").arg(modelData.author, modelData.version)
                                      : qsTr("v%1").arg(modelData.version)
                                color: theme.colors.muted || theme.foreground
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                        }

                        AccentButton {
                            visible: Boolean(modelData.updateAvailable)
                            enabled: !backend.busy
                            text: qsTr("Update → v%1").arg(modelData.latestVersion || "")
                            highlighted: true
                            onClicked: backend.updateMod(modelData.id)
                        }

                        ToolButton {
                            visible: backend.mods.length > 1
                            enabled: index > 0
                            text: "↑"
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Move earlier in load order")
                            onClicked: backend.moveMod(modelData.id, -1)
                        }

                        ToolButton {
                            visible: backend.mods.length > 1
                            enabled: index < backend.mods.length - 1
                            text: "↓"
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Move later in load order (wins file overlaps)")
                            onClicked: backend.moveMod(modelData.id, 1)
                        }

                        Button {
                            flat: true
                            text: qsTr("Remove")
                            onClicked: backend.removeMod(modelData.id)
                        }
                    }
                }
            }

            // Friendly empty state
            Flickable {
                anchors.fill: parent
                anchors.margins: 20
                visible: backend.mods.length === 0
                contentWidth: width
                contentHeight: emptyCol.implicitHeight
                clip: true

                ColumnLayout {
                    id: emptyCol
                    width: Math.min(parent.width, 440)
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: Math.max(0, Math.round((parent.height - implicitHeight) / 2))
                    spacing: 12

                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                        font.pixelSize: 19
                        font.bold: true
                        text: {
                            if (backend.activeProfile === "Vanilla")
                                return qsTr("Playing original game (no mods)")
                            if (!backend.currentGame.modsAvailable)
                                return qsTr("No mod hub for %1").arg(backend.currentGame.title || "")
                            return qsTr("No mods added yet")
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        font.pixelSize: 13
                        color: theme.colors.muted || theme.foreground
                        text: {
                            if (backend.activeProfile === "Vanilla")
                                return qsTr("All mods are safely paused. Switch back to Modded whenever you want them back.")
                            if (!backend.currentGame.modsAvailable)
                                return qsTr("%1 doesn't have an online mod catalog (%2). If you already have a mod file, you can still drag and drop it here.").arg(backend.currentGame.title || "", backend.currentGame.modHubLabel || "")
                            return qsTr("Click Get Mods to browse popular mods, or simply drag any downloaded mod file (.zip or .pak) onto this window.")
                        }
                    }

                    RowLayout {
                        Layout.alignment: Qt.AlignHCenter
                        visible: backend.activeProfile !== "Vanilla"
                        spacing: 10

                        AccentButton {
                            visible: Boolean(backend.currentGame.modsAvailable)
                            text: qsTr("Get Mods")
                            highlighted: true
                            onClicked: page.openBrowseTab()
                        }
                        Button {
                            text: qsTr("Add mod file")
                            Material.roundedScale: theme.radius
                            onClicked: page.openInstallDialog()
                        }
                    }
                }
            }
        }
    }
}
