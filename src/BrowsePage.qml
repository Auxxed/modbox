import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    signal openInstallDialog()

    readonly property bool searchFocused: searchField.activeFocus || communitySearchField.activeFocus

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 12

        // Friendly reminder if user is browsing while Vanilla profile is active.
        Rectangle {
            Layout.fillWidth: true
            visible: backend.activeProfile === "Vanilla"
            implicitHeight: vanillaRow.implicitHeight + 16
            radius: Math.min(4, theme.radius)
            color: theme.colors.selection || "#2c2c2c"

            RowLayout {
                id: vanillaRow
                anchors.fill: parent
                anchors.margins: 8
                spacing: 10
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    font.pixelSize: 12
                    text: qsTr("You are viewing the clean Vanilla profile. Switch to Default (or a custom profile) to install mods.")
                }
                AccentButton {
                    text: qsTr("Switch to Default")
                    highlighted: true
                    onClicked: backend.selectProfile("Default")
                }
            }
        }

        // Source selector + search + sort
        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            AccentButton {
                text: "Thunderstore"
                highlighted: backend.storeSource === "thunderstore"
                onClicked: {
                    backend.storeSource = "thunderstore"
                    backend.refreshStore(false)
                }
            }
            AccentButton {
                text: "Nexus Mods"
                highlighted: backend.storeSource === "nexus"
                onClicked: {
                    backend.storeSource = "nexus"
                    backend.refreshStore(false)
                }
            }

            TextField {
                id: searchField
                Layout.fillWidth: true
                placeholderText: qsTr("Search mods...")
                text: backend.storeQuery
                onTextEdited: backend.storeQuery = text
            }

            ComboBox {
                id: sortBox
                model: [qsTr("Popular"), qsTr("Rating"), qsTr("Updated")]
                currentIndex: backend.storeSort === "rating" ? 1 : (backend.storeSort === "updated" ? 2 : 0)
                Material.roundedScale: theme.radius
                onActivated: {
                    if (currentIndex === 1)
                        backend.storeSort = "rating"
                    else if (currentIndex === 2)
                        backend.storeSort = "updated"
                    else
                        backend.storeSort = "downloads"
                }
            }

            Button {
                text: backend.storeLoading ? qsTr("Loading...") : qsTr("Refresh")
                enabled: !backend.storeLoading
                Material.roundedScale: theme.radius
                onClicked: backend.refreshStore(true)
            }
        }

        Label {
            Layout.fillWidth: true
            visible: backend.storeStatus !== "" && !backend.storeUnavailable
            text: backend.storeStatus
            color: theme.colors.muted || theme.foreground
            font.pixelSize: 12
            elide: Text.ElideRight
        }

        // Main package list OR friendly "Where to get mods" hub when unavailable
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: theme.radius
            color: theme.colors.lighter_background || theme.background
            border.color: theme.colors.selection || "#333333"

            ListView {
                id: storeList
                anchors.fill: parent
                anchors.margins: 8
                clip: true
                spacing: 8
                visible: backend.storePackages.length > 0
                model: backend.storePackages

                delegate: Rectangle {
                    required property var modelData
                    width: ListView.view.width
                    height: 86
                    radius: Math.min(4, theme.radius)
                    color: theme.background
                    border.color: theme.colors.selection || "#333333"

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 12

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 3

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 6
                                Label {
                                    text: modelData.name
                                    font.pixelSize: 14
                                    font.bold: true
                                    elide: Text.ElideRight
                                }
                                BadgePill { text: "v" + modelData.latestVersion }
                                BadgePill {
                                    text: qsTr("%1 dl").arg(Number(modelData.downloads).toLocaleString(Qt.locale(), 'f', 0))
                                    pillColor: theme.colors.selection || "#2a2a2a"
                                    textColor: theme.colors.muted || theme.foreground
                                }
                                Item { Layout.fillWidth: true }
                            }

                            Label {
                                Layout.fillWidth: true
                                text: modelData.owner + (modelData.dependencies && modelData.dependencies.length > 0
                                      ? " · " + qsTr("%Ln deps", "", modelData.dependencies.length)
                                      : "")
                                color: theme.colors.muted || theme.foreground
                                font.pixelSize: 11
                            }

                            Label {
                                Layout.fillWidth: true
                                text: modelData.description
                                color: theme.colors.dark_foreground || theme.foreground
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                        }

                        AccentButton {
                            text: modelData.installed ? qsTr("Reinstall") : qsTr("Install")
                            highlighted: !modelData.installed
                            enabled: !backend.busy && backend.activeProfile !== "Vanilla"
                            onClicked: backend.installStorePackage(modelData.fullName)
                        }
                    }
                }
            }

            // Friendly "Where to get mods" hub when game isn't on Thunderstore / no API key
            Flickable {
                anchors.fill: parent
                anchors.margins: 24
                visible: backend.storePackages.length === 0 && !backend.storeLoading
                contentWidth: width
                contentHeight: emptyCol.implicitHeight
                clip: true

                ColumnLayout {
                    id: emptyCol
                    width: Math.min(parent.width, 560)
                    anchors.horizontalCenter: parent.horizontalCenter
                    spacing: 14

                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        text: qsTr("Get mods for %1").arg(backend.currentGame.title || "")
                        font.pixelSize: 19
                        font.bold: true
                    }

                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        color: theme.colors.muted || theme.foreground
                        text: backend.storeUnavailable && backend.storeUnavailableReason !== ""
                              ? backend.storeUnavailableReason
                              : qsTr("Browse mods on Nexus Mods or Steam Workshop, drag-and-drop any downloaded .zip / .pak / .dll directly onto this window, or link a Thunderstore community below.")
                    }

                    // Quick 1-click mod source buttons
                    RowLayout {
                        Layout.alignment: Qt.AlignHCenter
                        spacing: 10

                        AccentButton {
                            text: qsTr("Open on Nexus Mods")
                            highlighted: true
                            onClicked: backend.openNexusPage()
                        }

                        Button {
                            visible: backend.storeSource === "nexus" && backend.nexusApiKey === ""
                            text: qsTr("Get Nexus API key")
                            Material.roundedScale: theme.radius
                            onClicked: backend.openNexusApiKeysPage()
                        }

                        Button {
                            visible: (backend.currentGame.appId || "") !== "" && backend.currentGame.source === "Steam"
                            text: qsTr("Steam Workshop")
                            Material.roundedScale: theme.radius
                            onClicked: backend.openSteamWorkshop()
                        }

                        Button {
                            text: qsTr("Install file / URL")
                            Material.roundedScale: theme.radius
                            onClicked: page.openInstallDialog()
                        }
                    }

                    // Live Thunderstore community picker (398 verified communities)
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: pickerCol.implicitHeight + 24
                        radius: Math.min(4, theme.radius)
                        color: theme.background
                        border.color: theme.colors.selection || "#333333"

                        ColumnLayout {
                            id: pickerCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 8

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                Label {
                                    text: qsTr("Link a Thunderstore community")
                                    font.bold: true
                                    font.pixelSize: 13
                                    Layout.fillWidth: true
                                }
                                Button {
                                    visible: backend.thunderstoreCommunities.length === 0
                                    text: qsTr("Load community list")
                                    Material.roundedScale: theme.radius
                                    onClicked: backend.loadThunderstoreCommunities()
                                }
                            }

                            TextField {
                                id: communitySearchField
                                Layout.fillWidth: true
                                placeholderText: qsTr("Search 390+ Thunderstore games (e.g. Palworld, Valheim, Lethal Company)...")
                                text: backend.communityFilter
                                onActiveFocusChanged: {
                                    if (activeFocus && backend.thunderstoreCommunities.length === 0)
                                        backend.loadThunderstoreCommunities()
                                }
                                onTextEdited: {
                                    if (backend.thunderstoreCommunities.length === 0)
                                        backend.loadThunderstoreCommunities()
                                    backend.communityFilter = text
                                }
                            }

                            Flow {
                                Layout.fillWidth: true
                                spacing: 6
                                visible: backend.thunderstoreCommunities.length > 0

                                Repeater {
                                    model: backend.thunderstoreCommunities.slice(0, 12)
                                    delegate: Button {
                                        required property var modelData
                                        text: modelData.name
                                        Material.roundedScale: theme.radius
                                        implicitHeight: 30
                                        onClicked: backend.setGameThunderstoreSlug(modelData.identifier)
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // Loading state
            ColumnLayout {
                anchors.centerIn: parent
                visible: backend.storeLoading
                spacing: 8
                BusyIndicator {
                    Layout.alignment: Qt.AlignHCenter
                    running: backend.storeLoading
                }
                Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: qsTr("Fetching catalog...")
                    font.pixelSize: 15
                    color: theme.colors.muted || theme.foreground
                }
            }
        }
    }
}
