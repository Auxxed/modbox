import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    signal openInstallDialog()

    readonly property bool asking: detailDialog.opened
    readonly property bool hasThunderstore: (backend.currentGame.thunderstoreSlug || "") !== ""
    readonly property bool hasNexus: (backend.currentGame.nexusDomain || "") !== ""
    readonly property bool blocked: Boolean(backend.currentGame.modsBlocked)
    // No mods to offer here: the middle of the page says why.
    readonly property bool unsupported: backend.setupStep === "unsupported"
    readonly property bool closed: blocked || unsupported
    readonly property bool narrow: width < 620

    readonly property bool noResults: !closed && !backend.storeLoading && !backend.storeUnavailable
                                      && backend.storePackages.length === 0 && backend.storeQuery.trim() !== ""

    // 1234567 as 1.2M
    function shortCount(count) {
        const n = Number(count || 0)
        const [part, unit] = n >= 999500 ? [n / 1e6, "M"] : n >= 1000 ? [n / 1e3, "k"] : [n, ""]
        return part.toLocaleString(Qt.locale(), "f", unit !== "" && part < 99.95 ? 1 : 0) + unit
    }
    function fullCount(count) {
        return Number(count || 0).toLocaleString(Qt.locale(), "f", 0)
    }

    ModDetailDialog {
        id: detailDialog
        objectName: "modDetailDialog"
    }

    Connections {
        target: backend
        function onNexusFileChoiceNeeded(modInfo) {
            detailDialog.openFor(modInfo, true)
        }
    }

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

        // Where to look, what for, and in which order
        GridLayout {
            Layout.fillWidth: true
            visible: !page.closed && (page.hasThunderstore || page.hasNexus)
            columns: page.narrow ? 1 : 3
            columnSpacing: 8
            rowSpacing: 8

            Segments {
                objectName: "storeSwitch"
                visible: page.hasThunderstore && page.hasNexus
                Layout.fillWidth: page.narrow
                options: [
                    { key: "thunderstore", label: "Thunderstore" },
                    { key: "nexus", label: "Nexus Mods" }
                ]
                current: backend.storeSource
                onPicked: key => {
                    backend.storeSource = key
                    backend.refreshStore(false)
                }
            }

            Field {
                objectName: "storeSearch"
                Layout.fillWidth: true
                placeholderText: qsTr("Search mods...")
                text: backend.storeQuery
                onTextEdited: backend.storeQuery = text
            }

            RowLayout {
                spacing: 4

                Choice {
                    readonly property var keys: ["downloads", "rating", "updated"]
                    Layout.preferredWidth: 168
                    Layout.fillWidth: page.narrow
                    model: [qsTr("Most popular"), qsTr("Top rated"), qsTr("Newest")]
                    currentIndex: Math.max(0, keys.indexOf(backend.storeSort))
                    onActivated: backend.storeSort = keys[currentIndex]
                }

                AccentButton {
                    objectName: "refreshStoreButton"
                    flat: true
                    text: "↻"
                    enabled: !backend.storeLoading
                    Accessible.name: qsTr("Refresh")
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Refresh")
                    onClicked: backend.refreshStore(true)
                }

                AccentButton {
                    objectName: "nexusPageButton"
                    visible: page.hasNexus
                    flat: true
                    text: "↗"
                    Accessible.name: qsTr("Browse on Nexus Mods ↗")
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Browse on Nexus Mods ↗")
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
            radius: Math.min(8, theme.radius)
            color: theme.panel
            border.color: theme.hairline

            // Case 1: Live 1-click mod catalog (Thunderstore / Nexus API)
            ListView {
                id: storeList
                objectName: "storeList"
                anchors.fill: parent
                anchors.margins: 10
                clip: true
                spacing: 8
                visible: backend.storePackages.length > 0 && !page.closed

                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                // Counted rather than handed the list: adding a mod would rebuild it and scroll to the top.
                readonly property var packages: {
                    backend.mods // Adding or removing one changes what the buttons here say
                    return backend.storePackages
                }
                readonly property string first: packages.length > 0 ? packages[0].fullName : ""
                onFirstChanged: positionViewAtBeginning()
                model: packages.length

                footer: Item {
                    width: storeList.width
                    height: moreButton.visible ? moreButton.implicitHeight + 16 : 0
                    AccentButton {
                        id: moreButton
                        objectName: "showMoreButton"
                        anchors.centerIn: parent
                        visible: backend.storeMore > 0
                        text: qsTr("Show more (%1 left)").arg(backend.storeMore)
                        onClicked: backend.showMoreStore()
                    }
                }

                delegate: ListRow {
                    id: storeRow
                    required property int index
                    readonly property var modelData: storeList.packages[index] || {
                        name: "", owner: "", latestVersion: "", description: "", downloads: 0
                    }
                    width: ListView.view.width
                    height: 88
                    restingColor: theme.background
                    hovered: hover.hovered
                    border.color: hovered ? theme.outline : theme.hairline

                    HoverHandler { id: hover }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: detailDialog.openFor(storeRow.modelData)
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        spacing: 12

                        Picture {
                            url: storeRow.modelData.iconUrl || ""
                            side: page.narrow ? 44 : 56
                        }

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
                                BadgePill {
                                    visible: !page.narrow // Then it goes with the author
                                    text: "↓ " + page.shortCount(storeRow.modelData.downloads)
                                    hint: qsTr("%1 downloads").arg(page.fullCount(storeRow.modelData.downloads))
                                    surface: storeRow.surface
                                }
                                BadgePill {
                                    visible: (storeRow.modelData.ratingScore || 0) > 0 && !page.narrow
                                    text: "★ " + page.shortCount(storeRow.modelData.ratingScore)
                                    hint: qsTr("%1 people like it").arg(page.fullCount(storeRow.modelData.ratingScore))
                                    surface: storeRow.surface
                                }
                                Item { Layout.fillWidth: true; Layout.maximumWidth: 1 }
                            }

                            Label {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignLeft
                                text: storeRow.modelData.description || ""
                                textFormat: Text.PlainText
                                color: theme.readable(theme.secondaryText, storeRow.surface)
                                font.pixelSize: 12
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }

                            Label {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignLeft
                                text: (page.narrow ? "↓ " + page.shortCount(storeRow.modelData.downloads) + " · " : "") + (storeRow.modelData.latestVersion
                                      ? qsTr("by %1 · v%2").arg(storeRow.modelData.owner).arg(storeRow.modelData.latestVersion)
                                      : qsTr("by %1").arg(storeRow.modelData.owner))
                                textFormat: Text.PlainText
                                color: theme.readable(theme.secondaryText, storeRow.surface)
                                font.pixelSize: 11
                                elide: Text.ElideRight
                            }
                        }

                        // Without a key, Nexus only starts downloads from its own site; they come back as nxm:// links.
                        AccentButton {
                            readonly property bool onNexus: storeRow.modelData.source === "nexus"
                            readonly property bool done: Boolean(storeRow.modelData.installed) && !storeRow.modelData.updateAvailable
                            text: done ? qsTr("Added ✓")
                                  : onNexus && backend.nexusApiKey === "" ? (page.narrow ? qsTr("Nexus ↗") : qsTr("Get on Nexus ↗"))
                                  : storeRow.modelData.updateAvailable ? qsTr("Update") : qsTr("Add")
                            highlighted: !done
                            leftPadding: page.narrow ? 12 : 20
                            enabled: !done && !backend.busy
                            onClicked: onNexus ? backend.installNexusMod(storeRow.modelData.packageUrl, storeRow.modelData.fullName, storeRow.modelData.name)
                                               : backend.installStorePackage(storeRow.modelData.fullName)
                        }
                    }
                }
            }

            // A search without results is no reason to send anyone to a website.
            Label {
                anchors.centerIn: parent
                width: Math.min(implicitWidth, parent.width - 40)
                visible: page.noResults
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                color: theme.secondaryText
                text: qsTr("No mods match your search.")
            }

            // Case 2: Friendly Nexus Mods / Steam Workshop / Drag-and-Drop Hub
            Flickable {
                id: hub
                anchors.fill: parent
                anchors.margins: 20
                visible: page.closed || (backend.storePackages.length === 0 && !backend.storeLoading && !page.noResults)
                contentWidth: width
                contentHeight: hubCol.implicitHeight
                clip: true

                ColumnLayout {
                    id: hubCol
                    readonly property bool canMod: Boolean(backend.currentGame.modsAvailable)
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
                            visible: page.hasNexus && !page.closed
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
                        visible: getKey.visible
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        font.pixelSize: 12
                        color: theme.secondaryText
                        text: qsTr("Want 1-click Nexus downloads? Paste your free Nexus API key in Share & Settings.")
                    }
                    AccentButton {
                        id: getKey
                        Layout.alignment: Qt.AlignHCenter
                        visible: page.hasNexus && !page.closed && backend.nexusApiKey === ""
                        text: qsTr("Get free key")
                        onClicked: backend.openNexusApiKeysPage()
                    }
                }
            }

            // Loading state
            ColumnLayout {
                anchors.centerIn: parent
                visible: backend.storeLoading && backend.storePackages.length === 0 && !page.closed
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
