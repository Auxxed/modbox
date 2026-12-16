import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    signal openInstallDialog()
    signal openBrowseTab()

    property int selectedModIndex: -1
    property string installedFilter: ""

    readonly property bool filterFocused: modFilterField.activeFocus
    readonly property var displayedMods: {
        const q = installedFilter.trim().toLowerCase()
        if (q === "")
            return backend.mods
        return backend.mods.filter(m =>
            String(m.name || "").toLowerCase().indexOf(q) >= 0
            || String(m.author || "").toLowerCase().indexOf(q) >= 0)
    }

    function selectedMod() {
        if (selectedModIndex >= 0 && selectedModIndex < displayedMods.length)
            return displayedMods[selectedModIndex]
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

            TextField {
                id: modFilterField
                visible: backend.mods.length >= 6
                Layout.preferredWidth: 220
                placeholderText: qsTr("Filter installed mods...")
                text: page.installedFilter
                onTextEdited: page.installedFilter = text
            }
            Label {
                visible: backend.mods.length < 6
                text: qsTr("Active mods — flip any switch on or off")
                color: theme.colors.muted || theme.foreground
                font.pixelSize: 13
                Layout.fillWidth: true
                elide: Text.ElideRight
            }
            Item {
                visible: backend.mods.length >= 6
                Layout.fillWidth: true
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
            radius: Math.min(8, theme.radius)
            color: theme.colors.lighter_background || theme.background
            border.color: Qt.alpha(theme.foreground, theme.light ? 0.12 : 0.09)

            ListView {
                id: modList
                objectName: "modList"
                anchors.fill: parent
                anchors.margins: 10
                clip: true
                spacing: 8
                model: page.displayedMods
                currentIndex: page.selectedModIndex
                onCurrentIndexChanged: page.selectedModIndex = currentIndex
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                delegate: Rectangle {
                    id: modCard
                    required property int index
                    required property var modelData
                    width: ListView.view.width
                    height: 68
                    radius: Math.min(6, theme.radius)
                    color: ListView.isCurrentItem
                           ? Qt.alpha(theme.accent, theme.light ? 0.12 : 0.16)
                           : (modHover.containsMouse ? Qt.alpha(theme.foreground, theme.light ? 0.04 : 0.05) : theme.background)
                    border.color: (modelData.conflicts && modelData.conflicts.length > 0)
                                  ? (theme.colors.yellow || "#e5c07b")
                                  : (ListView.isCurrentItem ? Qt.alpha(theme.accent, 0.45) : Qt.alpha(theme.foreground, theme.light ? 0.10 : 0.08))

                    Behavior on color { ColorAnimation { duration: 110 } }

                    MouseArea {
                        id: modHover
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: modList.currentIndex = modCard.index
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        spacing: 12

                        Switch {
                            checked: modCard.modelData.enabled
                            onToggled: backend.toggleMod(modCard.modelData.id)
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 3

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                Label {
                                    text: modCard.modelData.name
                                    font.pixelSize: 15
                                    font.bold: true
                                    elide: Text.ElideRight
                                    opacity: modCard.modelData.enabled ? 1.0 : 0.5
                                }
                                BadgePill {
                                    visible: Boolean(modCard.modelData.kindLabel) && modCard.modelData.kindLabel !== "Game Root"
                                    text: modCard.modelData.kindLabel || ""
                                    pillColor: Qt.alpha(theme.foreground, theme.light ? 0.07 : 0.09)
                                    textColor: theme.colors.muted || theme.foreground
                                }
                                BadgePill {
                                    visible: modCard.modelData.conflicts && modCard.modelData.conflicts.length > 0
                                    text: modCard.modelData.conflictSummary
                                          ? qsTr("Overlaps: %1").arg(modCard.modelData.conflictSummary)
                                          : qsTr("Overlaps another mod")
                                    pillColor: theme.colors.yellow || "#d19a66"
                                    textColor: "#111111"
                                }
                                Item { Layout.fillWidth: true }
                            }

                            Label {
                                Layout.fillWidth: true
                                text: modCard.modelData.author !== ""
                                      ? qsTr("by %1 · v%2").arg(modCard.modelData.author, modCard.modelData.version)
                                      : qsTr("v%1").arg(modCard.modelData.version)
                                color: theme.colors.muted || theme.foreground
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                        }

                        AccentButton {
                            visible: Boolean(modCard.modelData.updateAvailable)
                            enabled: !backend.busy
                            text: qsTr("Update → v%1").arg(modCard.modelData.latestVersion || "")
                            highlighted: true
                            onClicked: backend.updateMod(modCard.modelData.id)
                        }

                        ToolButton {
                            visible: page.installedFilter.trim() === "" && backend.mods.length > 1
                            enabled: modCard.index > 0
                            text: "↑"
                            opacity: modHover.containsMouse || (modCard.modelData.conflicts && modCard.modelData.conflicts.length > 0) ? 1.0 : 0.45
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Move earlier in load order")
                            onClicked: backend.moveMod(modCard.modelData.id, -1)
                        }

                        ToolButton {
                            visible: page.installedFilter.trim() === "" && backend.mods.length > 1
                            enabled: modCard.index < backend.mods.length - 1
                            text: "↓"
                            opacity: modHover.containsMouse || (modCard.modelData.conflicts && modCard.modelData.conflicts.length > 0) ? 1.0 : 0.45
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Move later in load order (wins file overlaps)")
                            onClicked: backend.moveMod(modCard.modelData.id, 1)
                        }

                        Button {
                            flat: true
                            text: qsTr("Remove")
                            onClicked: backend.removeMod(modCard.modelData.id)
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
