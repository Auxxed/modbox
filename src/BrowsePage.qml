import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    signal openInstallDialog()

    readonly property bool searchFocused: searchField.activeFocus
    readonly property bool hasThunderstore: (backend.currentGame.thunderstoreSlug || "") !== ""
    readonly property bool hasNexus: (backend.currentGame.nexusDomain || "") !== ""
    readonly property bool hasDirectStore: hasThunderstore || hasNexus

    function formatCompactCount(n) {
        const val = Number(n || 0)
        if (val >= 1000000)
            return (val / 1000000).toFixed(1) + "M"
        if (val >= 1000)
            return (val / 1000).toFixed(val >= 100000 ? 0 : 1) + "k"
        return String(val)
    }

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

        // Only a link made by hand can point at another game, so always say so and offer the way back.
        RowLayout {
            Layout.fillWidth: true
            visible: backend.linkedCommunity !== ""
            spacing: 12

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.pixelSize: 12
                text: qsTr("%1 was linked by hand to the Thunderstore page for %2. If that is a different game, unlink it.")
                          .arg(backend.currentGame.title || "").arg(backend.linkedCommunity)
            }
            Button {
                objectName: "unlinkButton"
                text: qsTr("Unlink")
                Material.roundedScale: theme.radius
                onClicked: backend.unlinkThunderstore()
            }
        }

        // Search & sort bar — only shown when this game has an in-app 1-click mod catalog
        RowLayout {
            Layout.fillWidth: true
            visible: page.hasDirectStore || backend.storePackages.length > 0
            spacing: 8

            // Clean segmented store toggle when a game has BOTH Thunderstore and Nexus Mods
            Rectangle {
                visible: page.hasThunderstore && page.hasNexus
                implicitWidth: segRow.implicitWidth + 6
                implicitHeight: 36
                radius: Math.min(6, theme.radius)
                color: theme.colors.lighter_background || theme.background
                border.color: Qt.alpha(theme.foreground, theme.light ? 0.14 : 0.12)

                RowLayout {
                    id: segRow
                    anchors.centerIn: parent
                    spacing: 2

                    Repeater {
                        model: [
                            { key: "thunderstore", label: qsTr("Thunderstore") },
                            { key: "nexus", label: qsTr("Nexus Mods") }
                        ]
                        delegate: Rectangle {
                            id: segPill
                            required property var modelData
                            readonly property bool active: backend.storeSource === modelData.key
                            implicitWidth: segLbl.implicitWidth + 16
                            implicitHeight: 28
                            radius: Math.min(4, theme.radius)
                            color: active ? theme.accent : "transparent"

                            Label {
                                id: segLbl
                                anchors.centerIn: parent
                                text: segPill.modelData.label
                                font.pixelSize: 12
                                font.bold: segPill.active
                                color: segPill.active ? theme.accentForeground : (theme.colors.muted || theme.foreground)
                            }
                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    if (!segPill.active) {
                                        backend.storeSource = segPill.modelData.key
                                        backend.refreshStore(false)
                                    }
                                }
                            }
                        }
                    }
                }
            }

            TextField {
                id: searchField
                Layout.fillWidth: true
                placeholderText: qsTr("Search mods for %1...").arg(backend.currentGame.title || "")
                text: backend.storeQuery
                onTextEdited: backend.storeQuery = text
            }

            ComboBox {
                id: sortBox
                Layout.preferredWidth: 168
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

            ToolButton {
                text: "↻"
                enabled: !backend.storeLoading
                ToolTip.visible: hovered
                ToolTip.text: backend.storeLoading ? qsTr("Loading...") : qsTr("Refresh")
                onClicked: backend.refreshStore(true)
            }

            ToolButton {
                visible: page.hasNexus
                text: "↗"
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Browse on Nexus Mods ↗")
                onClicked: backend.openNexusPage()
            }
        }

        // Main browse area
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            radius: Math.min(8, theme.radius)
            color: theme.colors.lighter_background || theme.background
            border.color: Qt.alpha(theme.foreground, theme.light ? 0.12 : 0.09)

            // Case 1: Live 1-click mod catalog (Thunderstore / Nexus API)
            ListView {
                id: storeList
                anchors.fill: parent
                anchors.margins: 10
                clip: true
                spacing: 8
                visible: backend.storePackages.length > 0
                model: backend.storePackages
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                delegate: Rectangle {
                    id: pkgCard
                    required property var modelData
                    width: ListView.view.width
                    height: 88
                    radius: Math.min(6, theme.radius)
                    color: pkgHover.containsMouse
                           ? Qt.alpha(theme.foreground, theme.light ? 0.04 : 0.05)
                           : theme.background
                    border.color: pkgHover.containsMouse
                                  ? Qt.alpha(theme.accent, 0.35)
                                  : Qt.alpha(theme.foreground, theme.light ? 0.10 : 0.08)

                    Behavior on color { ColorAnimation { duration: 110 } }
                    Behavior on border.color { ColorAnimation { duration: 110 } }

                    MouseArea {
                        id: pkgHover
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.NoButton
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        spacing: 12

                        // Mod thumbnail with clean monogram fallback
                        Rectangle {
                            Layout.preferredWidth: 56
                            Layout.preferredHeight: 56
                            radius: Math.min(6, theme.radius)
                            clip: true
                            color: Qt.alpha(theme.accent, theme.light ? 0.12 : 0.16)
                            border.color: Qt.alpha(theme.foreground, theme.light ? 0.08 : 0.10)

                            Label {
                                anchors.centerIn: parent
                                visible: pkgIcon.status !== Image.Ready
                                text: (pkgCard.modelData.name || "?").charAt(0).toUpperCase()
                                font.pixelSize: 20
                                font.bold: true
                                color: theme.accent
                            }
                            Image {
                                id: pkgIcon
                                anchors.fill: parent
                                asynchronous: true
                                fillMode: Image.PreserveAspectCrop
                                source: pkgCard.modelData.iconUrl || ""
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 3

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                Label {
                                    text: pkgCard.modelData.name
                                    font.pixelSize: 15
                                    font.bold: true
                                    elide: Text.ElideRight
                                    Layout.maximumWidth: 360
                                }
                                BadgePill {
                                    text: "↓ " + page.formatCompactCount(pkgCard.modelData.downloads)
                                    pillColor: Qt.alpha(theme.foreground, theme.light ? 0.07 : 0.09)
                                    textColor: theme.colors.muted || theme.foreground
                                }
                                BadgePill {
                                    visible: (pkgCard.modelData.ratingScore || 0) > 0
                                    text: "★ " + page.formatCompactCount(pkgCard.modelData.ratingScore)
                                    pillColor: Qt.alpha(theme.foreground, theme.light ? 0.07 : 0.09)
                                    textColor: theme.colors.muted || theme.foreground
                                }
                                Item { Layout.fillWidth: true }
                            }

                            Label {
                                Layout.fillWidth: true
                                text: pkgCard.modelData.description || ""
                                color: theme.colors.muted || theme.foreground
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }

                            Label {
                                Layout.fillWidth: true
                                text: qsTr("by %1 · v%2").arg(pkgCard.modelData.owner, pkgCard.modelData.latestVersion)
                                color: theme.colors.muted || theme.foreground
                                font.pixelSize: 11
                            }
                        }

                        // Nexus tries direct API install (Premium) and falls back cleanly to 1-click nxm:// for Free accounts.
                        AccentButton {
                            readonly property bool onNexus: pkgCard.modelData.source === "nexus"
                            readonly property bool hasUpdate: Boolean(pkgCard.modelData.updateAvailable)
                            text: hasUpdate ? qsTr("Update")
                                  : pkgCard.modelData.installed ? qsTr("Added ✓")
                                  : onNexus ? (backend.nexusApiKey !== "" ? qsTr("Install") : qsTr("Get on Nexus ↗"))
                                  : qsTr("Add")
                            highlighted: !pkgCard.modelData.installed || hasUpdate
                            enabled: !backend.busy
                            onClicked: onNexus ? backend.installNexusMod(pkgCard.modelData.packageUrl, pkgCard.modelData.fullName, pkgCard.modelData.name)
                                               : backend.installStorePackage(pkgCard.modelData.fullName)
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

                    Label {
                        Layout.fillWidth: true
                        visible: text !== ""
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        font.pixelSize: 12
                        text: backend.storeUnavailableReason
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        visible: (backend.currentGame.nexusDomain || "") !== ""
                        spacing: 8
                        Label {
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            font.pixelSize: 12
                            text: backend.nexusApiKey !== ""
                                  ? qsTr("See what's trending on Nexus for %1 without leaving Modbox:").arg(backend.currentGame.title || "")
                                  : qsTr("Want 1-click Nexus downloads? Paste your free Nexus API key in Share & Settings.")
                        }
                        Button {
                            text: backend.nexusApiKey !== "" ? qsTr("Show trending mods") : qsTr("Get free key")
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
