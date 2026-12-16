import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Dialogs
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1120
    height: 740
    minimumWidth: 640
    minimumHeight: 400
    visible: true
    title: qsTr("Modbox")
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    // 0: My Mods, 1: Get Mods, 2: Share & Settings
    property int mode: 0
    property bool showOtherGames: false

    function maybeAutoLoadStore() {
        if (win.mode !== 1 || backend.games.length === 0 || backend.storeLoading)
            return
        if ((backend.currentGame.thunderstoreSlug || "") !== "") {
            backend.storeSource = "thunderstore"
            backend.refreshStore(false)
        } else if ((backend.currentGame.nexusDomain || "") !== "") {
            backend.storeSource = "nexus"
            backend.refreshStore(false)
        }
    }

    onModeChanged: maybeAutoLoadStore()

    Connections {
        target: backend
        function onSelectionChanged() {
            win.maybeAutoLoadStore()
        }
    }

    readonly property bool typing: gameFilterField.activeFocus
                                   || addGameDialog.opened
                                   || newProfileDialog.opened
                                   || installModDialog.opened
                                   || (mode === 1 && browsePage.searchFocused)
                                   || (mode === 2 && settingsSharePage.typingInFields)

    Shortcut { sequence: "1"; enabled: !win.typing; onActivated: win.mode = 0 }
    Shortcut { sequence: "2"; enabled: !win.typing; onActivated: win.mode = 1 }
    Shortcut { sequence: "3"; enabled: !win.typing; onActivated: win.mode = 2 }
    Shortcut { sequence: "Up"; enabled: !win.typing; onActivated: backend.selectAdjacentGame(-1) }
    Shortcut { sequence: "Down"; enabled: !win.typing; onActivated: backend.selectAdjacentGame(1) }
    Shortcut { sequence: "Space"; enabled: !win.typing && win.mode === 0; onActivated: modsPage.toggleCurrentMod() }
    Shortcut { sequence: "S"; enabled: !win.typing && Boolean(backend.currentGame.modsAvailable) && !backend.busy; onActivated: backend.runOneClickSetup() }
    Shortcut { sequence: "L"; enabled: !win.typing; onActivated: backend.launchCurrentGame() }
    Shortcut { sequence: "R"; enabled: !win.typing; onActivated: backend.rescanGames() }
    Shortcut { sequence: "A"; enabled: !win.typing; onActivated: addGameDialog.open() }
    Shortcut { sequence: "N"; enabled: !win.typing && backend.games.length > 0; onActivated: newProfileDialog.open() }
    Shortcut { sequence: "I"; enabled: !win.typing && backend.games.length > 0; onActivated: installModDialog.open() }
    Shortcut { sequence: "/"; enabled: !win.typing; onActivated: gameFilterField.forceActiveFocus() }
    Shortcut { sequence: "?"; enabled: !win.typing; onActivated: helpPopup.opened ? helpPopup.close() : helpPopup.open() }
    Shortcut { sequence: "Escape"; enabled: true; onActivated: {
        if (helpPopup.opened) helpPopup.close()
        else if (gameFilterField.activeFocus) { gameFilterField.focus = false }
        else backend.clearStatus()
    } }
    Shortcut { sequence: "Q"; enabled: !win.typing; onActivated: Qt.quit() }

    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 0

                // Left Sidebar: Clean split into "Mods available" and "No mods available"
                Rectangle {
                    Layout.preferredWidth: Math.min(280, Math.max(200, Math.round(win.width * 0.27)))
                    Layout.fillHeight: true
                    color: theme.colors.lighter_background || theme.background

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 10

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            Label {
                                text: qsTr("Modbox")
                                font.pixelSize: 20
                                font.bold: true
                                Layout.fillWidth: true
                            }
                            ToolButton {
                                objectName: "rescanButton"
                                text: "↻"
                                ToolTip.visible: hovered
                                ToolTip.text: qsTr("Refresh game list")
                                onClicked: backend.rescanGames()
                            }
                            Button {
                                objectName: "addGameButton"
                                text: qsTr("+ Add")
                                Material.roundedScale: theme.radius
                                ToolTip.visible: hovered
                                ToolTip.text: qsTr("Add a game folder manually")
                                onClicked: addGameDialog.open()
                            }
                        }

                        TextField {
                            id: gameFilterField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Search games...")
                            text: backend.gameFilter
                            onTextEdited: backend.gameFilter = text
                        }

                        // Scrollable two-section game list
                        Flickable {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            clip: true
                            contentWidth: width
                            contentHeight: sidebarListCol.implicitHeight

                            ColumnLayout {
                                id: sidebarListCol
                                width: parent.width
                                spacing: 4

                                // Section 1: Games that can be modded
                                Label {
                                    Layout.fillWidth: true
                                    Layout.topMargin: 2
                                    Layout.bottomMargin: 2
                                    visible: backend.moddableGames.length > 0
                                    text: qsTr("MODS AVAILABLE (%1)").arg(backend.moddableGames.length)
                                    font.pixelSize: 11
                                    font.bold: true
                                    color: theme.colors.muted || theme.foreground
                                }

                                Repeater {
                                    model: backend.moddableGames
                                    delegate: Rectangle {
                                        required property var modelData
                                        readonly property bool selected: modelData.id === backend.selectedGameId
                                        Layout.fillWidth: true
                                        implicitHeight: 54
                                        radius: Math.min(4, theme.radius)
                                        color: selected
                                               ? (theme.colors.selection || "#2c2c2c")
                                               : "transparent"

                                        MouseArea {
                                            anchors.fill: parent
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: backend.selectGameById(modelData.id)
                                        }

                                        ColumnLayout {
                                            anchors.fill: parent
                                            anchors.leftMargin: 10
                                            anchors.rightMargin: 10
                                            anchors.topMargin: 7
                                            anchors.bottomMargin: 7
                                            spacing: 2

                                            RowLayout {
                                                Layout.fillWidth: true
                                                spacing: 6
                                                Label {
                                                    Layout.fillWidth: true
                                                    text: modelData.title
                                                    font.pixelSize: 14
                                                    font.bold: selected
                                                    elide: Text.ElideRight
                                                }
                                                Rectangle {
                                                    visible: modelData.enabledModCount > 0 && modelData.activeProfile !== "Vanilla"
                                                    Layout.preferredWidth: 8
                                                    Layout.preferredHeight: 8
                                                    radius: 4
                                                    color: theme.colors.green || theme.accent
                                                }
                                            }

                                            Label {
                                                Layout.fillWidth: true
                                                font.pixelSize: 11
                                                elide: Text.ElideRight
                                                color: modelData.enabledModCount > 0 && modelData.activeProfile !== "Vanilla"
                                                       ? (theme.colors.green || theme.accent)
                                                       : (theme.colors.muted || theme.foreground)
                                                text: modelData.enabledModCount > 0 && modelData.activeProfile !== "Vanilla"
                                                      ? qsTr("%Ln mods on", "", modelData.enabledModCount)
                                                      : (modelData.modHubLabel || "")
                                            }
                                        }
                                    }
                                }

                                // Divider + collapsible Section 2: Games without mod catalogs
                                Item {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 8
                                    visible: backend.moddableGames.length > 0 && backend.otherGames.length > 0
                                }

                                Button {
                                    Layout.fillWidth: true
                                    visible: backend.otherGames.length > 0
                                    flat: true
                                    contentItem: Label {
                                        text: (win.showOtherGames || backend.gameFilter !== "")
                                              ? qsTr("▾ NO MODS AVAILABLE (%1)").arg(backend.otherGames.length)
                                              : qsTr("▸ NO MODS AVAILABLE (%1)").arg(backend.otherGames.length)
                                        font.pixelSize: 11
                                        font.bold: true
                                        color: theme.colors.muted || theme.foreground
                                        verticalAlignment: Text.AlignVCenter
                                    }
                                    onClicked: win.showOtherGames = !win.showOtherGames
                                }

                                Repeater {
                                    model: (win.showOtherGames || backend.gameFilter !== "") ? backend.otherGames : []
                                    delegate: Rectangle {
                                        required property var modelData
                                        readonly property bool selected: modelData.id === backend.selectedGameId
                                        Layout.fillWidth: true
                                        implicitHeight: 50
                                        radius: Math.min(4, theme.radius)
                                        color: selected
                                               ? (theme.colors.selection || "#2c2c2c")
                                               : "transparent"
                                        opacity: selected ? 1.0 : 0.72

                                        MouseArea {
                                            anchors.fill: parent
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: backend.selectGameById(modelData.id)
                                        }

                                        ColumnLayout {
                                            anchors.fill: parent
                                            anchors.leftMargin: 10
                                            anchors.rightMargin: 10
                                            anchors.topMargin: 6
                                            anchors.bottomMargin: 6
                                            spacing: 2

                                            Label {
                                                Layout.fillWidth: true
                                                text: modelData.title
                                                font.pixelSize: 13
                                                font.bold: selected
                                                elide: Text.ElideRight
                                            }
                                            Label {
                                                Layout.fillWidth: true
                                                text: modelData.modHubLabel || ""
                                                font.pixelSize: 11
                                                color: theme.colors.muted || theme.foreground
                                                elide: Text.ElideRight
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            visible: backend.games.length === 0
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            text: qsTr("No games found. Click + Add to pick a game folder.")
                            color: theme.colors.muted || theme.foreground
                        }
                    }
                }

                // Divider
                Rectangle {
                    Layout.preferredWidth: 1
                    Layout.fillHeight: true
                    color: theme.colors.selection || "#333333"
                }

                // Right Main Area
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 0

                    // Clean, Calm Game Header
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: heroCol.implicitHeight + 28
                        visible: backend.games.length > 0
                        color: theme.background

                        ColumnLayout {
                            id: heroCol
                            anchors.fill: parent
                            anchors.margins: 18
                            spacing: 12

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 12

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 4

                                    Label {
                                        objectName: "gameTitle"
                                        Layout.fillWidth: true
                                        text: backend.currentGame.title || ""
                                        font.pixelSize: 24
                                        font.bold: true
                                        elide: Text.ElideRight
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 8
                                        BadgePill {
                                            text: {
                                                if (backend.activeProfile === "Vanilla")
                                                    return qsTr("Original (no mods)")
                                                const count = backend.currentGame.enabledModCount || 0
                                                return count > 0
                                                       ? qsTr("Modded · %1").arg(qsTr("%Ln mods", "", count))
                                                       : (backend.currentGame.modHubLabel || qsTr("Ready for mods"))
                                            }
                                            pillColor: (backend.activeProfile !== "Vanilla" && (backend.currentGame.enabledModCount || 0) > 0)
                                                       ? (theme.colors.green || theme.accent)
                                                       : (theme.colors.selection || "#2a2a2a")
                                            textColor: (backend.activeProfile !== "Vanilla" && (backend.currentGame.enabledModCount || 0) > 0)
                                                       ? "#111111"
                                                       : theme.foreground
                                        }
                                        BadgePill {
                                            visible: Boolean(backend.currentGame.modsAvailable) && backend.modSetupReady
                                            text: qsTr("Setup ready ✓")
                                            pillColor: theme.colors.selection || "#2a2a2a"
                                            textColor: theme.colors.green || theme.accent
                                        }
                                        Label {
                                            visible: backend.activeProfile !== "Default" && backend.activeProfile !== "Vanilla"
                                            text: qsTr("Pack: %1").arg(backend.activeProfile)
                                            font.pixelSize: 12
                                            color: theme.colors.muted || theme.foreground
                                        }
                                        Item { Layout.fillWidth: true }
                                    }
                                }

                                Button {
                                    visible: (backend.currentGame.enabledModCount || 0) > 0 && backend.activeProfile !== "Vanilla"
                                    text: qsTr("Play Original")
                                    Material.roundedScale: theme.radius
                                    ToolTip.visible: hovered
                                    ToolTip.text: qsTr("Temporarily turn off mods and play the stock game")
                                    onClicked: backend.launchOriginalGame()
                                }

                                AccentButton {
                                    objectName: "deployButton"
                                    text: (backend.currentGame.enabledModCount || 0) > 0 && backend.activeProfile !== "Vanilla"
                                          ? qsTr("Play with Mods")
                                          : qsTr("Play")
                                    highlighted: true
                                    ToolTip.visible: hovered
                                    ToolTip.text: qsTr("Apply active mods and launch the game (L)")
                                    onClicked: backend.launchCurrentGame()
                                }
                            }

                            // Simple 3-Tab Navigation
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                Repeater {
                                    model: [
                                        qsTr("My Mods"),
                                        qsTr("Get Mods"),
                                        qsTr("Share & Settings")
                                    ]
                                    delegate: AccentButton {
                                        required property int index
                                        required property string modelData
                                        flat: win.mode !== index
                                        highlighted: win.mode === index
                                        text: modelData
                                        onClicked: win.mode = index
                                    }
                                }

                                Item { Layout.fillWidth: true }

                                ToolButton {
                                    text: "?"
                                    ToolTip.visible: hovered
                                    ToolTip.text: qsTr("Keyboard shortcuts")
                                    onClicked: helpPopup.open()
                                }
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 1
                        visible: backend.games.length > 0
                        color: theme.colors.selection || "#333333"
                    }

                    // 3 Clean Content Pages
                    StackLayout {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        visible: backend.games.length > 0
                        currentIndex: win.mode

                        ModsPage {
                            id: modsPage
                            onOpenInstallDialog: installModDialog.open()
                            onOpenBrowseTab: win.mode = 1
                        }
                        BrowsePage {
                            id: browsePage
                            onOpenInstallDialog: installModDialog.open()
                        }
                        SettingsSharePage {
                            id: settingsSharePage
                            onOpenNewProfileDialog: newProfileDialog.open()
                        }
                    }

                    // Empty state when zero games exist
                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        visible: backend.games.length === 0

                        ColumnLayout {
                            anchors.centerIn: parent
                            spacing: 12
                            width: Math.min(parent.width - 48, 400)
                            Label {
                                Layout.alignment: Qt.AlignHCenter
                                text: qsTr("Welcome to Modbox")
                                font.pixelSize: 24
                                font.bold: true
                            }
                            Label {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.Wrap
                                color: theme.colors.muted || theme.foreground
                                text: qsTr("No games were found automatically. Add any game folder to start modding.")
                            }
                            AccentButton {
                                Layout.alignment: Qt.AlignHCenter
                                text: qsTr("Add game folder")
                                highlighted: true
                                onClicked: addGameDialog.open()
                            }
                        }
                    }
                }
            }

            // Bottom Status Toast Bar
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: backend.statusMessage !== "" ? 34 : 0
                visible: backend.statusMessage !== ""
                color: backend.statusError
                       ? (theme.colors.red || "#bf616a")
                       : (theme.colors.selection || "#2c2c2c")

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 16
                    anchors.rightMargin: 12
                    spacing: 10
                    Label {
                        Layout.fillWidth: true
                        text: backend.statusMessage
                        font.pixelSize: 12
                        color: backend.statusError ? "#ffffff" : theme.foreground
                        elide: Text.ElideRight
                    }
                    ToolButton {
                        text: "×"
                        onClicked: backend.clearStatus()
                    }
                }
            }
        }

        // Full-window drag-and-drop installer
        DropArea {
            id: dropArea
            anchors.fill: parent
            enabled: backend.games.length > 0
            onDropped: function(drop) {
                if (drop.hasUrls)
                    backend.handleDroppedUrls(drop.urls)
            }

            Rectangle {
                anchors.fill: parent
                visible: dropArea.containsDrag
                color: Qt.rgba(0, 0, 0, 0.72)

                Rectangle {
                    anchors.centerIn: parent
                    width: 420
                    height: 130
                    radius: theme.radius
                    color: theme.background
                    border.color: theme.accent
                    border.width: 2

                    ColumnLayout {
                        anchors.centerIn: parent
                        spacing: 6
                        Label {
                            Layout.alignment: Qt.AlignHCenter
                            text: qsTr("Drop to add mod to %1").arg(backend.currentGame.title || "")
                            font.pixelSize: 18
                            font.bold: true
                        }
                        Label {
                            Layout.alignment: Qt.AlignHCenter
                            color: theme.colors.muted || theme.foreground
                            text: qsTr("Supports .zip, .7z, .pak, .dll, folders, and friend packs")
                        }
                    }
                }
            }
        }
    }

    // Dialog 1: Add Custom Game
    Dialog {
        id: addGameDialog
        objectName: "addGameDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Add a game")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || "#333333"
            radius: theme.radius
        }
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: {
            addTitleField.text = ""
            addPathField.text = ""
            addSlugField.text = ""
            addNexusField.text = ""
            addLaunchField.text = ""
            addTitleField.forceActiveFocus()
        }
        onAccepted: backend.addCustomGame(addTitleField.text, addPathField.text, addLoaderBox.currentText,
                                          addSlugField.text, addNexusField.text, addLaunchField.text)

        ColumnLayout {
            implicitWidth: 400
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            TextField { id: addTitleField; Layout.fillWidth: true; placeholderText: qsTr("Game name") }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                TextField { id: addPathField; Layout.fillWidth: true; placeholderText: qsTr("Game folder path") }
                Button {
                    text: qsTr("Browse...")
                    Material.roundedScale: theme.radius
                    onClicked: gameFolderDialog.open()
                }
            }
            ComboBox {
                id: addLoaderBox
                Layout.fillWidth: true
                model: ["Generic", "BepInEx", "UnrealPak", "UE4SS", "REDengine", "ASI/DLL", "Recomp", "SwitchMod", "Emulator"]
                Material.roundedScale: theme.radius
            }
            TextField { id: addSlugField; Layout.fillWidth: true; placeholderText: qsTr("Thunderstore slug (optional)") }
            TextField { id: addNexusField; Layout.fillWidth: true; placeholderText: qsTr("Nexus Mods domain (optional)") }
            TextField { id: addLaunchField; Layout.fillWidth: true; placeholderText: qsTr("Launch command (optional)") }
        }
    }

    // Dialog 2: New Mod Pack (Profile)
    Dialog {
        id: newProfileDialog
        objectName: "newProfileDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("New mod pack")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || "#333333"
            radius: theme.radius
        }
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: {
            profileNameField.text = ""
            cloneCheck.checked = backend.activeProfile !== "Vanilla"
            profileNameField.forceActiveFocus()
        }
        onAccepted: backend.createProfile(profileNameField.text, cloneCheck.checked)

        ColumnLayout {
            implicitWidth: 340
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            TextField {
                id: profileNameField
                Layout.fillWidth: true
                placeholderText: qsTr("Pack name (e.g. Co-op Night)")
                onAccepted: newProfileDialog.accept()
            }
            CheckBox {
                id: cloneCheck
                text: qsTr("Copy my current mods into this pack")
            }
        }
    }

    // Dialog 3: Add Mod File or URL
    Dialog {
        id: installModDialog
        objectName: "installModDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Add a mod file or link")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || "#333333"
            radius: theme.radius
        }
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: {
            installPathField.text = ""
            installPathField.forceActiveFocus()
        }
        onAccepted: backend.installLocalMod(installPathField.text)

        ColumnLayout {
            implicitWidth: 420
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                TextField {
                    id: installPathField
                    Layout.fillWidth: true
                    placeholderText: qsTr("Path to .zip, .7z, .pak, .dll, folder, or download URL")
                    onAccepted: installModDialog.accept()
                }
                Button {
                    text: qsTr("Browse...")
                    Material.roundedScale: theme.radius
                    onClicked: modFileDialog.open()
                }
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.pixelSize: 12
                color: theme.colors.muted || theme.foreground
                text: qsTr("Tip: you can also drag and drop downloaded mod files directly onto the Modbox window.")
            }
        }
    }

    FolderDialog {
        id: gameFolderDialog
        title: qsTr("Choose game folder")
        onAccepted: {
            const path = decodeURIComponent(selectedFolder.toString().replace(/^file:\/\//, ""))
            addPathField.text = path
            if (addTitleField.text.trim() === "") {
                const parts = path.split("/").filter(p => p.length > 0)
                if (parts.length > 0)
                    addTitleField.text = parts[parts.length - 1]
            }
        }
    }

    FileDialog {
        id: modFileDialog
        title: qsTr("Choose mod file")
        nameFilters: [
            qsTr("Mod files (*.zip *.7z *.rar *.pak *.dll *.asi *.r2z *.json)"),
            qsTr("All files (*)")
        ]
        onAccepted: {
            installPathField.text = decodeURIComponent(selectedFile.toString().replace(/^file:\/\//, ""))
        }
    }

    // Keyboard Shortcuts Overlay (?)
    Popup {
        id: helpPopup
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || "#333333"
            radius: theme.radius
        }

        ColumnLayout {
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                text: qsTr("Keyboard shortcuts")
                font.pixelSize: 18
                font.bold: true
            }
            GridLayout {
                columns: 2
                columnSpacing: 20
                rowSpacing: 6

                Label { text: "1 – 3"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Switch tabs (My Mods / Get Mods / Share)") }
                Label { text: "↑ / ↓"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Select game") }
                Label { text: "Space"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Turn selected mod on or off") }
                Label { text: "S"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Run 1-click mod setup") }
                Label { text: "L"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Play game") }
                Label { text: "I"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Add mod file or link") }
                Label { text: "A"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Add a game folder") }
                Label { text: "N"; font.bold: true; color: theme.accent }
                Label { text: qsTr("New mod pack") }
                Label { text: "R"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Refresh game list") }
                Label { text: "/"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Search games") }
                Label { text: "?"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Show shortcuts") }
                Label { text: "Q"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Quit") }
            }
        }
    }
}
