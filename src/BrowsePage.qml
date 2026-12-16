import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    signal openInstallDialog()

    property bool showMoreOptions: false
    readonly property bool searchFocused: searchField.activeFocus || communitySearchField.activeFocus
    readonly property bool hasDirectStore: (backend.currentGame.thunderstoreSlug || "") !== ""

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 12

        // 1-Click Mod Setup banner when the game hasn't had its mod loader / Proton configured yet.
        Rectangle {
            Layout.fillWidth: true
            visible: Boolean(backend.currentGame.modsAvailable) && !backend.modSetupReady
            implicitHeight: browseSetupRow.implicitHeight + 20
            radius: Math.min(4, theme.radius)
            color: theme.colors.lighter_background || theme.background
            border.color: theme.accent

            RowLayout {
                id: browseSetupRow
                anchors.fill: parent
                anchors.margins: 10
                spacing: 12

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    Label {
                        text: qsTr("Set up %1 for mods first").arg(backend.currentGame.title || "")
                        font.pixelSize: 13
                        font.bold: true
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        font.pixelSize: 11
                        color: theme.colors.muted || theme.foreground
                        text: backend.modSetupSummary
                    }
                }

                AccentButton {
                    text: backend.busy ? qsTr("Setting up...") : qsTr("1-Click Mod Setup")
                    highlighted: true
                    enabled: !backend.busy
                    onClicked: backend.runOneClickSetup()
                }
            }
        }

        // Search & sort bar — only shown when this game has an in-app 1-click mod catalog
        RowLayout {
            Layout.fillWidth: true
            visible: page.hasDirectStore || backend.storePackages.length > 0
            spacing: 8

            TextField {
                id: searchField
                Layout.fillWidth: true
                placeholderText: qsTr("Search mods for %1...").arg(backend.currentGame.title || "")
                text: backend.storeQuery
                onTextEdited: backend.storeQuery = text
            }

            ComboBox {
                id: sortBox
                Layout.preferredWidth: 150
                model: [qsTr("Most popular"), qsTr("Top rated"), qsTr("Newest")]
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

            Button {
                visible: (backend.currentGame.nexusDomain || "") !== ""
                text: qsTr("Also on Nexus ↗")
                Material.roundedScale: theme.radius
                onClicked: backend.openNexusPage()
            }
        }

        // Main browse area
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            radius: theme.radius
            color: theme.colors.lighter_background || theme.background
            border.color: theme.colors.selection || "#333333"

            // Case 1: Live 1-click mod catalog (Thunderstore / Nexus API)
            ListView {
                id: storeList
                anchors.fill: parent
                anchors.margins: 10
                clip: true
                spacing: 8
                visible: backend.storePackages.length > 0
                model: backend.storePackages

                delegate: Rectangle {
                    required property var modelData
                    width: ListView.view.width
                    height: 82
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
                                spacing: 8
                                Label {
                                    text: modelData.name
                                    font.pixelSize: 15
                                    font.bold: true
                                    elide: Text.ElideRight
                                }
                                Label {
                                    text: qsTr("%1 downloads").arg(Number(modelData.downloads).toLocaleString(Qt.locale(), 'f', 0))
                                    color: theme.colors.muted || theme.foreground
                                    font.pixelSize: 11
                                }
                                Item { Layout.fillWidth: true }
                            }

                            Label {
                                Layout.fillWidth: true
                                text: modelData.description
                                color: theme.colors.dark_foreground || theme.foreground
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }

                            Label {
                                Layout.fillWidth: true
                                text: qsTr("by %1 · v%2").arg(modelData.owner, modelData.latestVersion)
                                color: theme.colors.muted || theme.foreground
                                font.pixelSize: 11
                            }
                        }

                        AccentButton {
                            text: modelData.installed ? qsTr("Added ✓") : qsTr("Add")
                            highlighted: !modelData.installed
                            enabled: !backend.busy
                            onClicked: backend.installStorePackage(modelData.fullName)
                        }
                    }
                }
            }

            // Case 2: Friendly Nexus Mods / Steam Workshop / Drag-and-Drop Hub
            Flickable {
                anchors.fill: parent
                anchors.margins: 24
                visible: backend.storePackages.length === 0 && !backend.storeLoading
                contentWidth: width
                contentHeight: hubCol.implicitHeight
                clip: true

                ColumnLayout {
                    id: hubCol
                    width: Math.min(parent.width, 500)
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: Math.max(0, Math.round((parent.height - implicitHeight) / 2))
                    spacing: 14

                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                        text: Boolean(backend.currentGame.modsAvailable)
                              ? qsTr("Get mods for %1").arg(backend.currentGame.title || "")
                              : qsTr("No mod catalog for %1").arg(backend.currentGame.title || "")
                        font.pixelSize: 20
                        font.bold: true
                    }

                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        font.pixelSize: 13
                        color: theme.colors.muted || theme.foreground
                        text: Boolean(backend.currentGame.modsAvailable)
                              ? qsTr("1. Open the mod page below and download any mod you like.\n2. Drag the downloaded file right onto Modbox — we install and activate it for you automatically.")
                              : qsTr("This game doesn't have a mod storefront (%1). If you have a mod file, just drag and drop it onto this window.").arg(backend.currentGame.modHubLabel || "")
                    }

                    RowLayout {
                        Layout.alignment: Qt.AlignHCenter
                        spacing: 10

                        AccentButton {
                            visible: (backend.currentGame.nexusDomain || "") !== ""
                            text: qsTr("Browse on Nexus Mods ↗")
                            highlighted: true
                            onClicked: backend.openNexusPage()
                        }

                        Button {
                            visible: (backend.currentGame.appId || "") !== "" && backend.currentGame.source === "Steam" && Boolean(backend.currentGame.modsAvailable)
                            text: qsTr("Steam Workshop ↗")
                            Material.roundedScale: theme.radius
                            onClicked: backend.openSteamWorkshop()
                        }

                        Button {
                            text: qsTr("Add downloaded file")
                            Material.roundedScale: theme.radius
                            onClicked: page.openInstallDialog()
                        }
                    }

                    // Neat collapsible extra options so the main page stays uncluttered
                    Button {
                        Layout.alignment: Qt.AlignHCenter
                        flat: true
                        text: page.showMoreOptions
                              ? qsTr("▾ Hide other mod sources")
                              : qsTr("▸ Connect Thunderstore or Nexus API")
                        onClicked: {
                            page.showMoreOptions = !page.showMoreOptions
                            if (page.showMoreOptions && backend.thunderstoreCommunities.length === 0)
                                backend.loadThunderstoreCommunities()
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        visible: page.showMoreOptions
                        implicitHeight: moreCol.implicitHeight + 24
                        radius: Math.min(4, theme.radius)
                        color: theme.background
                        border.color: theme.colors.selection || "#333333"

                        ColumnLayout {
                            id: moreCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 10

                            RowLayout {
                                Layout.fillWidth: true
                                visible: (backend.currentGame.nexusDomain || "") !== ""
                                spacing: 8
                                Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    font.pixelSize: 12
                                    text: backend.nexusApiKey !== ""
                                          ? qsTr("Browse trending Nexus mods right inside Modbox:")
                                          : qsTr("Want 1-click Nexus downloads? Paste your free Nexus API key in Share & Settings.")
                                }
                                Button {
                                    text: backend.nexusApiKey !== "" ? qsTr("Load Nexus mods") : qsTr("Get free key")
                                    Material.roundedScale: theme.radius
                                    onClicked: {
                                        if (backend.nexusApiKey !== "") {
                                            backend.storeSource = "nexus"
                                            backend.refreshStore(true)
                                        } else {
                                            backend.openNexusApiKeysPage()
                                        }
                                    }
                                }
                            }

                            TextField {
                                id: communitySearchField
                                Layout.fillWidth: true
                                placeholderText: qsTr("Search 390+ Thunderstore games...")
                                text: backend.communityFilter
                                onTextEdited: backend.communityFilter = text
                            }

                            Flow {
                                Layout.fillWidth: true
                                spacing: 6
                                visible: backend.thunderstoreCommunities.length > 0

                                Repeater {
                                    model: backend.thunderstoreCommunities.slice(0, 10)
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
                    text: qsTr("Finding mods...")
                    font.pixelSize: 15
                    color: theme.colors.muted || theme.foreground
                }
            }
        }
    }
}
