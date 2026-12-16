import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    signal openInstallDialog()

    readonly property bool hasDirectStore: (backend.currentGame.thunderstoreSlug || "") !== ""
    readonly property bool blocked: Boolean(backend.currentGame.modsBlocked)
    // No mods to offer here: the middle of the page says why.
    readonly property bool unsupported: backend.setupStep === "unsupported"
    readonly property bool closed: blocked || unsupported

    FittingPage {
        anchors.fill: parent
        spacing: 12

        AntiCheatWarning { Layout.fillWidth: true }

        SetupCard {
            Layout.fillWidth: true
            visible: wanted && !page.unsupported
        }

        // Only a link made by hand can point at another game, so always say so and offer the way back.
        RowLayout {
            Layout.fillWidth: true
            visible: backend.linkedCommunity !== ""
            spacing: 12

            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.Wrap
                font.pixelSize: 12
                text: qsTr("%1 was linked by hand to the Thunderstore page for %2. If that is a different game, unlink it.")
                          .arg(backend.currentGame.title || "").arg(backend.linkedCommunity)
                textFormat: Text.PlainText
            }
            AccentButton {
                objectName: "unlinkButton"
                text: qsTr("Unlink")
                onClicked: backend.unlinkThunderstore()
            }
        }

        // Search & sort bar — only shown when this game has an in-app 1-click mod catalog
        GridLayout {
            id: searchBar
            readonly property bool narrow: page.width < 620
            Layout.fillWidth: true
            visible: !page.closed && (page.hasDirectStore || backend.storePackages.length > 0)
            columns: narrow ? 1 : 2
            columnSpacing: 8
            rowSpacing: 8

            Field {
                Layout.fillWidth: true
                placeholderText: qsTr("Search mods...")
                text: backend.storeQuery
                onTextEdited: backend.storeQuery = text
            }

            RowLayout {
                spacing: 8
                AccentButton {
                    visible: backend.storeSource === "nexus"
                    text: qsTr("Back")
                    onClicked: {
                        backend.storeSource = "thunderstore"
                        if (page.hasDirectStore)
                            backend.refreshStore(false)
                    }
                }

                Choice {
                    Layout.preferredWidth: 150
                    Layout.fillWidth: searchBar.narrow
                    model: [qsTr("Most popular"), qsTr("Top rated"), qsTr("Newest")]
                    currentIndex: backend.storeSort === "rating" ? 1 : (backend.storeSort === "updated" ? 2 : 0)
                    onActivated: {
                        if (currentIndex === 1)
                            backend.storeSort = "rating"
                        else if (currentIndex === 2)
                            backend.storeSort = "updated"
                        else
                            backend.storeSort = "downloads"
                    }
                }

                AccentButton {
                    text: backend.storeLoading ? qsTr("Loading...") : qsTr("Refresh")
                    enabled: !backend.storeLoading
                    onClicked: backend.refreshStore(true)
                }

                AccentButton {
                    visible: (backend.currentGame.nexusDomain || "") !== ""
                    text: searchBar.narrow ? qsTr("Nexus ↗") : qsTr("Also on Nexus ↗")
                    onClicked: backend.openNexusPage()
                }
            }
        }

        // Main browse area
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 200
            clip: true
            radius: theme.radius
            color: theme.panel
            border.color: theme.selection

            // Case 1: Live 1-click mod catalog (Thunderstore / Nexus API)
            ListView {
                id: storeList
                objectName: "storeList"
                anchors.fill: parent
                anchors.margins: 10
                clip: true
                spacing: 8
                visible: backend.storePackages.length > 0 && !page.closed

                // Counted rather than handed the list: adding a mod would rebuild it and scroll to the top.
                readonly property var packages: backend.storePackages
                readonly property string first: packages.length > 0 ? packages[0].fullName : ""
                onFirstChanged: positionViewAtBeginning()
                model: packages.length

                delegate: Rectangle {
                    id: storeRow
                    required property int index
                    readonly property var modelData: storeList.packages[index] || {
                        name: "", owner: "", latestVersion: "", description: "", downloads: 0
                    }
                    width: ListView.view.width
                    height: 82
                    radius: Math.min(4, theme.radius)
                    color: theme.background
                    border.color: theme.selection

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
                                    Layout.fillWidth: true
                                    Layout.maximumWidth: Math.ceil(implicitWidth)
                                    text: storeRow.modelData.name
                                    textFormat: Text.PlainText
                                    font.pixelSize: 15
                                    font.bold: true
                                    elide: Text.ElideRight
                                }
                                Label {
                                    text: qsTr("%1 downloads").arg(Number(storeRow.modelData.downloads).toLocaleString(Qt.locale(), 'f', 0))
                                    textFormat: Text.PlainText
                                    color: theme.secondaryText
                                    font.pixelSize: 11
                                }
                                Item { Layout.fillWidth: true }
                            }

                            Label {
                                Layout.fillWidth: true
                                text: storeRow.modelData.description
                                textFormat: Text.PlainText
                                color: theme.secondaryText
                                font.pixelSize: 12
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }

                            Label {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignLeft
                                text: qsTr("by %1 · v%2").arg(storeRow.modelData.owner).arg(storeRow.modelData.latestVersion)
                                textFormat: Text.PlainText
                                color: theme.secondaryText
                                font.pixelSize: 11
                                elide: Text.ElideRight
                            }
                        }

                        // Nexus only starts downloads from its own site; they come back as nxm:// links.
                        AccentButton {
                            readonly property bool onNexus: storeRow.modelData.source === "nexus"
                            readonly property bool done: Boolean(storeRow.modelData.installed) && !storeRow.modelData.updateAvailable
                            text: done ? qsTr("Added ✓")
                                  : onNexus ? qsTr("Get on Nexus ↗")
                                  : storeRow.modelData.updateAvailable ? qsTr("Update") : qsTr("Add")
                            highlighted: !done
                            enabled: !done && !backend.busy
                            onClicked: onNexus ? Qt.openUrlExternally(storeRow.modelData.packageUrl + "?tab=files")
                                               : backend.installStorePackage(storeRow.modelData.fullName)
                        }
                    }
                }
            }

            // Case 2: Friendly Nexus Mods / Steam Workshop / Drag-and-Drop Hub
            Flickable {
                id: hub
                anchors.fill: parent
                anchors.margins: 20
                visible: page.closed || (backend.storePackages.length === 0 && !backend.storeLoading)
                contentWidth: width
                contentHeight: hubCol.implicitHeight
                clip: true

                ColumnLayout {
                    id: hubCol
                    readonly property bool canMod: Boolean(backend.currentGame.modsAvailable)
                    readonly property bool onNexus: (backend.currentGame.nexusDomain || "") !== ""
                    width: Math.min(parent.width, 560)
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: Math.max(0, Math.round((hub.height - implicitHeight) / 2))
                    spacing: 14

                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                        text: (page.blocked ? qsTr("No mods for %1")
                               : page.unsupported ? qsTr("Modbox can't set up %1")
                               : hubCol.canMod ? qsTr("Get mods for %1") : qsTr("No mod site for %1")).arg(backend.currentGame.title || "")
                        textFormat: Text.PlainText
                        font.pixelSize: 20
                        font.bold: true
                    }

                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        font.pixelSize: 13
                        color: theme.secondaryText
                        text: page.unsupported ? backend.unsupportedReason
                              : page.blocked
                              ? qsTr("%1 is an online game with anti-cheat. Modbox won't put mods into it, because that can get your account banned.").arg(backend.currentGame.title || "")
                              : hubCol.canMod
                                ? qsTr("1. Open the mod page below and download any mod you like.\n2. Drag the downloaded file right onto Modbox — we install and activate it for you automatically.")
                                : qsTr("Modbox doesn't know where to find mods for this game. If you have a mod file, drop it onto this window.")
                        textFormat: Text.PlainText
                    }

                    ButtonRow {
                        Layout.alignment: Qt.AlignHCenter
                        visible: !page.closed || (page.unsupported && Boolean(backend.currentGame.hasSteamWorkshop))
                        room: hubCol.width

                        AccentButton {
                            Layout.fillWidth: true
                            visible: hubCol.onNexus && !page.closed
                            text: qsTr("Browse on Nexus Mods ↗")
                            highlighted: true
                            onClicked: backend.openNexusPage()
                        }

                        AccentButton {
                            Layout.fillWidth: true
                            visible: Boolean(backend.currentGame.hasSteamWorkshop)
                            text: qsTr("Steam Workshop ↗")
                            onClicked: backend.openSteamWorkshop()
                        }

                        AccentButton {
                            Layout.fillWidth: true
                            visible: !page.closed
                            text: qsTr("Add downloaded file")
                            onClicked: page.openInstallDialog()
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        visible: text !== "" && !page.closed
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        font.pixelSize: 12
                        text: backend.storeUnavailableReason
                        textFormat: Text.PlainText
                    }

                    Label {
                        Layout.fillWidth: true
                        Layout.topMargin: 6
                        visible: hubCol.onNexus && !page.closed
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        font.pixelSize: 12
                        color: theme.secondaryText
                        text: backend.nexusApiKey !== ""
                              ? qsTr("See what's trending on Nexus for %1 without leaving Modbox:").arg(backend.currentGame.title || "")
                              : qsTr("Want 1-click Nexus downloads? Paste your free Nexus API key in Share & Settings.")
                        textFormat: Text.PlainText
                    }
                    AccentButton {
                        Layout.alignment: Qt.AlignHCenter
                        visible: hubCol.onNexus && !page.closed
                        text: backend.nexusApiKey !== "" ? qsTr("Show trending mods") : qsTr("Get free key")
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
            }

            // Loading state
            ColumnLayout {
                anchors.centerIn: parent
                visible: backend.storeLoading && !page.closed
                spacing: 8
                BusyIndicator {
                    Layout.alignment: Qt.AlignHCenter
                    running: backend.storeLoading
                }
                Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: qsTr("Finding mods...")
                    font.pixelSize: 15
                    color: theme.secondaryText
                }
            }
        }
    }
}
