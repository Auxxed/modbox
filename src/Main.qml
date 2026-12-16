import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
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
    // 0: Mods, 1: Browse, 2: Config & Proton, 3: Packs & Sync
    property int mode: 0

    onModeChanged: {
        if (mode === 1 && backend.games.length > 0 && backend.storePackages.length === 0
            && !backend.storeLoading && !backend.storeUnavailable) {
            backend.refreshStore(false)
        }
    }

    Connections {
        target: backend
        function onSelectionChanged() {
            if (win.mode === 1 && backend.games.length > 0 && !backend.storeLoading)
                backend.refreshStore(false)
        }
    }

    readonly property bool typing: gameFilterField.activeFocus
                                   || addGameDialog.opened
                                   || newProfileDialog.opened
                                   || installModDialog.opened
                                   || (mode === 1 && browsePage.searchFocused)
                                   || (mode === 2 && configProtonPage.typingInFields)
                                   || (mode === 3 && syncPage.typingInFields)

    // Keyboard-first navigation & actions.
    Shortcut { sequence: "1"; enabled: !win.typing; onActivated: win.mode = 0 }
    Shortcut { sequence: "2"; enabled: !win.typing; onActivated: win.mode = 1 }
    Shortcut { sequence: "3"; enabled: !win.typing; onActivated: win.mode = 2 }
    Shortcut { sequence: "4"; enabled: !win.typing; onActivated: win.mode = 3 }
    Shortcut { sequence: "Up"; enabled: !win.typing; onActivated: backend.selectedGameIndex = Math.max(0, backend.selectedGameIndex - 1) }
    Shortcut { sequence: "Down"; enabled: !win.typing; onActivated: backend.selectedGameIndex = Math.min(backend.games.length - 1, backend.selectedGameIndex + 1) }
    Shortcut { sequence: "Space"; enabled: !win.typing && win.mode === 0; onActivated: modsPage.toggleCurrentMod() }
    Shortcut { sequence: "D"; enabled: !win.typing; onActivated: backend.deployActiveProfile() }
    Shortcut { sequence: "L"; enabled: !win.typing; onActivated: backend.launchCurrentGame() }
    Shortcut { sequence: "R"; enabled: !win.typing; onActivated: backend.rescanGames() }
    Shortcut { sequence: "A"; enabled: !win.typing; onActivated: addGameDialog.open() }
    Shortcut { sequence: "N"; enabled: !win.typing && backend.games.length > 0; onActivated: newProfileDialog.open() }
    Shortcut { sequence: "I"; enabled: !win.typing && backend.games.length > 0 && backend.activeProfile !== "Vanilla"; onActivated: installModDialog.open() }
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

                // Left Sidebar: Game library (scales down cleanly when tiled)
                Rectangle {
                    Layout.preferredWidth: Math.min(270, Math.max(180, Math.round(win.width * 0.27)))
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
                                onClicked: backend.rescanGames()
                            }
                            Button {
                                objectName: "addGameButton"
                                text: qsTr("+ Game")
                                Material.roundedScale: theme.radius
                                onClicked: addGameDialog.open()
                            }
                        }

                        TextField {
                            id: gameFilterField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Filter games (/)")
                            text: backend.gameFilter
                            onTextEdited: backend.gameFilter = text
                        }

                        ListView {
                            id: gameList
                            objectName: "gameList"
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            clip: true
                            spacing: 4
                            model: backend.games
                            currentIndex: backend.selectedGameIndex

                            delegate: Rectangle {
                                required property int index
                                required property var modelData
                                width: ListView.view.width
                                height: 64
                                radius: Math.min(4, theme.radius)
                                color: index === backend.selectedGameIndex
                                       ? (theme.colors.selection || "#2c2c2c")
                                       : "transparent"

                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: backend.selectedGameIndex = index
                                }

                                ColumnLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 10
                                    anchors.rightMargin: 10
                                    anchors.topMargin: 8
                                    anchors.bottomMargin: 8
                                    spacing: 4

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 6
                                        Label {
                                            Layout.fillWidth: true
                                            text: modelData.title
                                            font.pixelSize: 14
                                            font.bold: index === backend.selectedGameIndex
                                            elide: Text.ElideRight
                                        }
                                        Rectangle {
                                            visible: modelData.deployedProfile !== "" && modelData.deployedProfile !== "Vanilla"
                                            Layout.preferredWidth: 8
                                            Layout.preferredHeight: 8
                                            radius: 4
                                            color: modelData.conflictCount > 0
                                                   ? (theme.colors.yellow || "#e5c07b")
                                                   : (theme.colors.green || theme.accent)
                                        }
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 6
                                        BadgePill {
                                            text: modelData.loaderType
                                            pillColor: theme.background
                                            textColor: theme.colors.muted || theme.foreground
                                        }
                                        Label {
                                            Layout.fillWidth: true
                                            text: qsTr("%1 · %2").arg(modelData.activeProfile, qsTr("%Ln mods", "", modelData.enabledModCount))
                                            font.pixelSize: 11
                                            color: theme.colors.muted || theme.foreground
                                            elide: Text.ElideRight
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
                            text: qsTr("No games found. Press A to add any folder or recompilation.")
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

                // Right Main Workspace
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 0

                    // Hero Header for Selected Game
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: heroCol.implicitHeight + 28
                        visible: backend.games.length > 0
                        color: theme.background

                        ColumnLayout {
                            id: heroCol
                            anchors.fill: parent
                            anchors.margins: 16
                            spacing: 10

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 10

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 4

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 8
                                        Label {
                                            objectName: "gameTitle"
                                            text: backend.currentGame.title || ""
                                            font.pixelSize: 22
                                            font.bold: true
                                            elide: Text.ElideRight
                                        }
                                        BadgePill { text: backend.currentGame.source || "" }
                                        BadgePill {
                                            text: backend.currentGame.loaderType || ""
                                            pillColor: theme.accent
                                            textColor: theme.accentForeground
                                        }
                                        BadgePill {
                                            visible: Boolean(backend.protonReport.isProton)
                                            text: backend.protonReport.prefixPatched ? qsTr("Proton OK") : qsTr("Proton")
                                            pillColor: backend.protonReport.prefixPatched
                                                       ? (theme.colors.green || theme.accent)
                                                       : (theme.colors.selection || "#2a2a2a")
                                            textColor: backend.protonReport.prefixPatched ? "#111111" : theme.foreground
                                        }
                                        BadgePill {
                                            visible: backend.needsDeploy || backend.deployedProfile !== ""
                                            text: backend.needsDeploy
                                                  ? qsTr("Not deployed")
                                                  : (backend.deployedProfile === "Vanilla" ? qsTr("Clean Vanilla") : qsTr("Live"))
                                            pillColor: backend.needsDeploy
                                                       ? (theme.colors.yellow || "#e5c07b")
                                                       : (backend.deployedProfile === "Vanilla"
                                                          ? (theme.colors.selection || "#2a2a2a")
                                                          : (theme.colors.green || theme.accent))
                                            textColor: (backend.needsDeploy || backend.deployedProfile !== "Vanilla")
                                                       ? "#111111"
                                                       : theme.foreground
                                        }
                                        Item { Layout.fillWidth: true }
                                    }

                                    Label {
                                        Layout.fillWidth: true
                                        text: backend.currentGame.installPath || ""
                                        font.pixelSize: 11
                                        color: theme.colors.muted || theme.foreground
                                        elide: Text.ElideMiddle
                                    }
                                }

                                Button {
                                    text: qsTr("Folder")
                                    Material.roundedScale: theme.radius
                                    ToolTip.visible: hovered
                                    ToolTip.text: qsTr("Open game installation folder")
                                    onClicked: backend.openGameFolder()
                                }

                                AccentButton {
                                    objectName: "deployButton"
                                    text: backend.needsDeploy
                                          ? qsTr("Deploy")
                                          : (backend.deployedProfile === backend.activeProfile && backend.deployedProfile !== ""
                                             ? qsTr("Redeploy")
                                             : qsTr("Deploy"))
                                    highlighted: true
                                    ToolTip.visible: hovered
                                    ToolTip.text: qsTr("Safely symlink enabled mods into the game folder (D)")
                                    onClicked: backend.deployActiveProfile()
                                }

                                Button {
                                    objectName: "launchButton"
                                    text: qsTr("Launch")
                                    Material.roundedScale: theme.radius
                                    ToolTip.visible: hovered
                                    ToolTip.text: qsTr("Deploy active profile and launch the game (L)")
                                    onClicked: backend.launchCurrentGame()
                                }
                            }

                            // Profile Switcher Strip
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 6

                                Label {
                                    text: qsTr("Profiles:")
                                    font.pixelSize: 12
                                    color: theme.colors.muted || theme.foreground
                                }

                                Repeater {
                                    model: backend.profiles
                                    delegate: AccentButton {
                                        required property var modelData
                                        text: modelData.isDeployed
                                              ? "● " + modelData.name
                                              : modelData.name
                                        highlighted: modelData.isActive
                                        implicitHeight: 30
                                        onClicked: backend.selectProfile(modelData.name)
                                    }
                                }

                                ToolButton {
                                    text: "+"
                                    onClicked: newProfileDialog.open()
                                }

                                Item { Layout.fillWidth: true }

                                ToolButton {
                                    text: "?"
                                    onClicked: helpPopup.open()
                                }
                            }

                            // Mode Tab Strip
                            Flow {
                                Layout.fillWidth: true
                                spacing: 6

                                Repeater {
                                    model: [
                                        qsTr("1  Mods"),
                                        qsTr("2  Browse"),
                                        qsTr("3  Config & Proton"),
                                        qsTr("4  Packs & Sync")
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
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 1
                        visible: backend.games.length > 0
                        color: theme.colors.selection || "#333333"
                    }

                    // Main Content Stack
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
                        ConfigProtonPage { id: configProtonPage }
                        SyncPage { id: syncPage }
                    }

                    // Empty State when zero games exist
                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        visible: backend.games.length === 0

                        ColumnLayout {
                            anchors.centerIn: parent
                            spacing: 12
                            width: 420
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
                                text: qsTr("No Steam, Omakade, Heroic, or Lutris games were found automatically. Add any game or static recompilation folder to start modding.")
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

        // Full-window drag-and-drop installer for .zip, .7z, .pak, .dll, .asi, and .modbox.zip files.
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
                    height: 140
                    radius: theme.radius
                    color: theme.background
                    border.color: theme.accent
                    border.width: 2

                    ColumnLayout {
                        anchors.centerIn: parent
                        spacing: 6
                        Label {
                            Layout.alignment: Qt.AlignHCenter
                            text: qsTr("Drop to install into %1").arg(backend.currentGame.title || "")
                            font.pixelSize: 18
                            font.bold: true
                        }
                        Label {
                            Layout.alignment: Qt.AlignHCenter
                            color: theme.colors.muted || theme.foreground
                            text: qsTr("Supports .zip, .7z, .pak, .dll, .asi, folders, and .modbox.zip packs")
                        }
                    }
                }
            }
        }
    }

    // Dialog 1: Add Custom / Recomp Game
    Dialog {
        id: addGameDialog
        objectName: "addGameDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Add game or recompilation")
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
            implicitWidth: 420
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            TextField { id: addTitleField; Layout.fillWidth: true; placeholderText: qsTr("Game title (e.g. GTA San Andreas Recompiled)") }
            TextField { id: addPathField; Layout.fillWidth: true; placeholderText: qsTr("Install directory path") }
            ComboBox {
                id: addLoaderBox
                Layout.fillWidth: true
                model: ["Recomp", "BepInEx", "UE4SS", "UnrealPak", "REDengine", "ASI/DLL", "SwitchMod", "Emulator", "Generic"]
                Material.roundedScale: theme.radius
            }
            TextField { id: addSlugField; Layout.fillWidth: true; placeholderText: qsTr("Thunderstore slug (optional)") }
            TextField { id: addNexusField; Layout.fillWidth: true; placeholderText: qsTr("Nexus Mods domain (optional)") }
            TextField { id: addLaunchField; Layout.fillWidth: true; placeholderText: qsTr("Launch command (optional)") }
        }
    }

    // Dialog 2: New / Clone Profile
    Dialog {
        id: newProfileDialog
        objectName: "newProfileDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("New profile")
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
                placeholderText: qsTr("Profile name (e.g. Co-op Night)")
                onAccepted: newProfileDialog.accept()
            }
            CheckBox {
                id: cloneCheck
                text: qsTr("Clone mods from active profile")
            }
        }
    }

    // Dialog 3: Install Local Mod or URL
    Dialog {
        id: installModDialog
        objectName: "installModDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Install local archive, file, or URL")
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

            TextField {
                id: installPathField
                Layout.fillWidth: true
                placeholderText: qsTr("Path to .zip, .7z, .pak, .dll, .asi, folder, or https:// URL")
                onAccepted: installModDialog.accept()
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.pixelSize: 11
                color: theme.colors.muted || theme.foreground
                text: qsTr("Files are staged in isolation and deployed with non-destructive symlinks.")
            }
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

                Label { text: "1 – 4"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Switch mode tabs") }
                Label { text: "↑ / ↓"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Select game") }
                Label { text: "Space"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Toggle selected mod") }
                Label { text: "D"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Deploy active profile") }
                Label { text: "L"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Deploy and launch game") }
                Label { text: "A"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Add custom or recomp game") }
                Label { text: "N"; font.bold: true; color: theme.accent }
                Label { text: qsTr("New profile") }
                Label { text: "I"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Install local mod or URL") }
                Label { text: "R"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Rescan installed games") }
                Label { text: "/"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Filter games") }
                Label { text: "?"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Show shortcuts") }
                Label { text: "Q"; font.bold: true; color: theme.accent }
                Label { text: qsTr("Quit") }
            }
        }
    }
}
