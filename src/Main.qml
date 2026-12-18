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
    // 0: My Mods, 1: Get Mods, 2: Share & Settings
    property int mode: 0
    property bool showOtherGames: false
    readonly property bool otherGamesShown: showOtherGames || backend.gameFilter !== ""
    readonly property bool blocked: Boolean(backend.currentGame.modsBlocked)
    readonly property int modsOn: backend.activeProfile === "Vanilla" ? 0 : (backend.currentGame.enabledModCount || 0)
    // Restoring the game takes the mods out but keeps the pack, so being on isn't being in the game.
    readonly property bool modsInGame: modsOn > 0 && backend.currentGame.deployedProfile === backend.activeProfile
    // Both play buttons stay while any profile has mods on, so playing without them is never a dead end.
    readonly property bool hasModsToPlay: !blocked && (backend.moddedProfile !== "" || modsOn > 0)

    // Read once for all rows, which would otherwise each ask for the whole list.
    readonly property var moddableGames: backend.moddableGames
    readonly property var otherGames: backend.otherGames
    // Which game the mod site was picked for. It stays picked until another game comes up.
    property string storeGame: ""

    function maybeAutoLoadStore() {
        if (win.mode !== 1 || backend.games.length === 0 || win.blocked || backend.setupStep === "unsupported")
            return
        const sites = []
        if ((backend.currentGame.thunderstoreSlug || "") !== "")
            sites.push("thunderstore")
        if ((backend.currentGame.nexusDomain || "") !== "")
            sites.push("nexus")
        if (sites.length === 0)
            return
        if (storeGame !== backend.selectedGameId || !sites.includes(backend.storeSource)) {
            storeGame = backend.selectedGameId
            backend.storeSource = sites[0]
        }
        if (!backend.storeLoading && backend.storePackages.length === 0 && backend.storeQuery === "")
            backend.refreshStore(false)
    }

    // ↑ and ↓ walk the rows on screen, so never into the folded group.
    function selectGame(step) {
        const rows = win.otherGamesShown ? win.moddableGames.concat(win.otherGames) : win.moddableGames
        const at = rows.findIndex(g => g.id === backend.selectedGameId)
        const next = at < 0 ? (step > 0 ? 0 : rows.length - 1) : at + step
        if (next >= 0 && next < rows.length)
            backend.selectGameById(rows[next].id)
    }

    function showSelectedGame() {
        gameList.following = true
        for (const rows of [moddableRows, otherRows]) {
            for (let i = 0; i < rows.count; ++i) {
                const row = rows.itemAt(i)
                if (!row || !row.selected)
                    continue
                if (row.y < gameList.contentY)
                    gameList.contentY = i === 0 && rows === moddableRows ? 0 : row.y
                else if (row.y + row.height > gameList.contentY + gameList.height)
                    gameList.contentY = row.y + row.height - gameList.height
                return
            }
        }
    }

    onModeChanged: maybeAutoLoadStore()

    Connections {
        target: backend
        property string shownGame: ""
        function onSelectionChanged() {
            win.maybeAutoLoadStore()
            if (shownGame === backend.selectedGameId)
                return
            shownGame = backend.selectedGameId
            if (win.otherGames.some(g => g.id === shownGame))
                win.showOtherGames = true
            Qt.callLater(win.showSelectedGame)
        }
        function onCollectionOffered(url) { collectionDialog.openWithUrl(url) }
    }

    // Single keys are typing in a text field, and rest while a question is open.
    readonly property bool typing: Boolean(activeFocusItem && "cursorPosition" in activeFocusItem)
                                   || addGameDialog.opened || newProfileDialog.opened || installModDialog.opened
                                   || linkDialog.opened || fomodDialog.opened || collectionDialog.opened || modsPage.asking || browsePage.asking || settingsSharePage.asking
    // Lists use the arrow keys themselves.
    readonly property bool inList: modsPage.keysInList || Boolean(activeFocusItem && "currentIndex" in activeFocusItem)

    Shortcut { sequence: "1"; enabled: !win.typing; onActivated: win.mode = 0 }
    Shortcut { sequence: "2"; enabled: !win.typing; onActivated: win.mode = 1 }
    Shortcut { sequence: "3"; enabled: !win.typing; onActivated: win.mode = 2 }
    Shortcut { sequence: "Up"; enabled: !win.typing && !win.inList; onActivated: win.selectGame(-1) }
    Shortcut { sequence: "Down"; enabled: !win.typing && !win.inList; onActivated: win.selectGame(1) }
    Shortcut { sequence: "S"; enabled: !win.typing && !win.blocked && Boolean(backend.currentGame.modsAvailable) && !backend.busy; onActivated: backend.runOneClickSetup() }
    Shortcut { sequence: "L"; enabled: !win.typing; onActivated: backend.launchCurrentGame() }
    Shortcut { sequence: "R"; enabled: !win.typing; onActivated: backend.rescanGames() }
    Shortcut { sequence: "A"; enabled: !win.typing; onActivated: addGameDialog.open() }
    Shortcut { sequence: "N"; enabled: !win.typing && !win.blocked && backend.games.length > 0; onActivated: newProfileDialog.open() }
    Shortcut { sequence: "I"; enabled: !win.typing && !win.blocked && backend.games.length > 0; onActivated: installModDialog.open() }
    Shortcut { sequence: "/"; enabled: !win.typing; onActivated: gameFilterField.forceActiveFocus() }
    Shortcut { sequence: "?"; enabled: !win.typing; onActivated: helpPopup.opened ? helpPopup.close() : helpPopup.open() }
    Shortcut { sequence: "Escape"; enabled: !(addGameDialog.opened || newProfileDialog.opened || installModDialog.opened
                                              || linkDialog.opened || fomodDialog.opened || collectionDialog.opened || modsPage.asking || browsePage.asking || settingsSharePage.asking); onActivated: {
        if (helpPopup.opened) helpPopup.close()
        else if (win.typing || win.inList) win.contentItem.forceActiveFocus()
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
                    Layout.preferredWidth: Math.min(280, Math.max(220, Math.round(win.width * 0.27)))
                    Layout.fillHeight: true
                    color: theme.panel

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
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                            AccentButton {
                                objectName: "rescanButton"
                                flat: true
                                leftPadding: 8
                                text: "↻"
                                Accessible.name: qsTr("Refresh game list")
                                ToolTip.visible: hovered
                                ToolTip.text: qsTr("Refresh game list")
                                onClicked: backend.rescanGames()
                            }
                            AccentButton {
                                objectName: "addGameButton"
                                text: qsTr("+ Add")
                                leftPadding: 12
                                ToolTip.visible: hovered
                                ToolTip.text: qsTr("Add a game folder manually")
                                onClicked: addGameDialog.open()
                            }
                        }

                        Field {
                            id: gameFilterField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Search games...")
                            text: backend.gameFilter
                            onTextEdited: backend.gameFilter = text
                        }

                        // Scrollable two-section game list
                        Flickable {
                            id: gameList
                            objectName: "gameList"
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            clip: true
                            contentWidth: width
                            contentHeight: sidebarListCol.implicitHeight
                            // A message below takes some of the height, but not the picked game out of view.
                            property bool following: false
                            onMovementStarted: following = false
                            onHeightChanged: if (following) win.showSelectedGame()
                            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                            // Rows have no place yet (y is 0) while the list is being built.
                            function near(row) {
                                return row.y > 0 && row.y < contentY + height + 300 && row.y + row.height > contentY - 300
                            }

                            ColumnLayout {
                                id: sidebarListCol
                                width: parent.width
                                spacing: 4

                                // Section 1: Games that can be modded
                                Label {
                                    Layout.fillWidth: true
                                    Layout.topMargin: 2
                                    Layout.bottomMargin: 2
                                    visible: win.moddableGames.length > 0
                                    text: qsTr("MODS AVAILABLE (%1)").arg(win.moddableGames.length)
                                    textFormat: Text.PlainText
                                    font.pixelSize: 11
                                    font.bold: true
                                    color: theme.secondaryText
                                }

                                Repeater {
                                    id: moddableRows
                                    model: win.moddableGames.length // Counted, so a switched mod doesn't rebuild the rows
                                    delegate: GameRow {
                                        games: win.moddableGames
                                        near: gameList.near(this)
                                    }
                                }

                                // Divider + collapsible Section 2: Games without mod catalogs
                                Item {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 8
                                    visible: win.moddableGames.length > 0 && win.otherGames.length > 0
                                }

                                AccentButton {
                                    objectName: "otherGamesButton"
                                    Layout.fillWidth: true
                                    visible: win.otherGames.length > 0
                                    flat: true
                                    leftPadding: 0
                                    textAlignment: Text.AlignLeft
                                    textColor: theme.secondaryText
                                    font.pixelSize: 11
                                    font.bold: true
                                    text: (win.otherGamesShown ? qsTr("▾ NO MODS AVAILABLE (%1)") : qsTr("▸ NO MODS AVAILABLE (%1)"))
                                              .arg(win.otherGames.length)
                                    onClicked: win.showOtherGames = !win.showOtherGames
                                }

                                Repeater {
                                    id: otherRows
                                    model: win.otherGamesShown ? win.otherGames.length : 0
                                    delegate: GameRow {
                                        games: win.otherGames
                                        near: gameList.near(this)
                                    }
                                }
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            visible: backend.games.length === 0 && backend.gameFilter.trim() !== ""
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            text: qsTr("No games match your search.")
                            color: theme.secondaryText
                        }

                        AccentButton {
                            objectName: "newVersionButton"
                            Layout.fillWidth: true
                            visible: backend.newVersion !== ""
                            text: qsTr("Modbox %1 is out").arg(backend.newVersion)
                            onClicked: backend.openNewVersionPage()
                        }
                    }
                }

                // Divider
                Rectangle {
                    Layout.preferredWidth: 1
                    Layout.fillHeight: true
                    color: theme.hairline
                }

                // Right Main Area
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 0

                    // The game's name and play buttons, with its own picture faintly behind them
                    Rectangle {
                        id: hero
                        readonly property bool narrow: width < 560
                        // The brightest (or in a light theme darkest) the picture can make the background
                        readonly property color surface: backdrop.visible
                            ? Qt.tint(theme.background, theme.light ? Qt.rgba(0, 0, 0, 0.07) : Qt.rgba(1, 1, 1, 0.13)) : theme.background
                        Layout.fillWidth: true
                        implicitHeight: heroCol.implicitHeight + (narrow ? 14 : 22)
                        visible: backend.games.length > 0
                        clip: true
                        color: theme.background

                        Image {
                            id: backdrop
                            readonly property string path: backend.currentGame.heroCoverPath || backend.currentGame.coverPath || ""
                            anchors.fill: parent
                            asynchronous: true
                            fillMode: Image.PreserveAspectCrop
                            sourceSize.width: 1600
                            opacity: theme.light ? 0.12 : 0.22
                            visible: status === Image.Ready
                            source: path.startsWith("/") ? "file://" + path.split("/").map(encodeURIComponent).join("/") : ""
                        }
                        Rectangle {
                            anchors.fill: parent
                            visible: backdrop.visible
                            gradient: Gradient {
                                GradientStop { position: 0.0; color: Qt.alpha(theme.background, 0.45) }
                                GradientStop { position: 0.7; color: Qt.alpha(theme.background, 0.88) }
                                GradientStop { position: 1.0; color: theme.background }
                            }
                        }

                        ColumnLayout {
                            id: heroCol
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.leftMargin: 20
                            anchors.rightMargin: 20
                            anchors.topMargin: hero.narrow ? 12 : 18
                            spacing: hero.narrow ? 8 : 12

                            GridLayout {
                                Layout.fillWidth: true
                                columns: hero.narrow && win.hasModsToPlay ? 1 : 2 // Two buttons need a row of their own
                                columnSpacing: 14
                                rowSpacing: 8

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: hero.narrow ? 10 : 14

                                    Picture {
                                        path: backend.currentGame.coverPath || ""
                                        side: hero.narrow ? 44 : 52
                                    }

                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 4

                                        Label {
                                            objectName: "gameTitle"
                                            horizontalAlignment: Text.AlignLeft
                                            Layout.fillWidth: true
                                            text: backend.currentGame.title || ""
                                            textFormat: Text.PlainText
                                            font.pixelSize: hero.narrow ? 20 : 24
                                            font.bold: true
                                            elide: Text.ElideRight
                                        }

                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: 8
                                            BadgePill {
                                                objectName: "modsPill"
                                                text: {
                                                    if (backend.activeProfile === "Vanilla")
                                                        return qsTr("Original (no mods)")
                                                    if (win.modsOn === 0)
                                                        return backend.currentGame.modHubLabel || qsTr("Ready for mods")
                                                    const mods = qsTr("%Ln mods", "", win.modsOn)
                                                    return win.modsInGame ? qsTr("Modded · %1").arg(mods) : qsTr("%1 · not in the game").arg(mods)
                                                }
                                                surface: hero.surface
                                                pillColor: win.modsInGame ? theme.colors.green : Qt.tint(surface, Qt.alpha(theme.foreground, 0.1))
                                                textColor: win.modsInGame ? theme.textOn(pillColor) : theme.readable(theme.foreground, pillColor)
                                            }
                                            BadgePill {
                                                visible: Boolean(backend.currentGame.modsAvailable) && backend.setupStep === "ready" && win.width >= 760
                                                text: qsTr("Setup ready ✓")
                                                pillColor: Qt.tint(hero.surface, Qt.alpha(theme.colors.green, 0.18))
                                                textColor: theme.readable(theme.colors.green, pillColor)
                                            }
                                            Label {
                                                Layout.fillWidth: true
                                                horizontalAlignment: Text.AlignLeft
                                                visible: backend.activeProfile !== "Default" && backend.activeProfile !== "Vanilla" && win.width >= 760
                                                text: qsTr("Pack: %1").arg(backend.activeProfile)
                                                textFormat: Text.PlainText
                                                font.pixelSize: 12
                                                color: theme.readable(theme.secondaryText, hero.surface)
                                                elide: Text.ElideRight
                                            }
                                            Item { Layout.fillWidth: true; Layout.maximumWidth: 1 }
                                        }
                                    }
                                }

                                RowLayout {
                                    spacing: 10
                                    AccentButton {
                                        objectName: "playOriginalButton"
                                        visible: win.hasModsToPlay
                                        text: qsTr("Play Original")
                                        ToolTip.visible: hovered
                                        ToolTip.text: qsTr("Temporarily turn off mods and play the stock game")
                                        onClicked: backend.launchOriginalGame()
                                    }

                                    AccentButton {
                                        objectName: "deployButton"
                                        text: win.hasModsToPlay ? qsTr("Play with Mods") : qsTr("Play")
                                        highlighted: true
                                        ToolTip.visible: hovered
                                        ToolTip.text: qsTr("Apply active mods and launch the game (L)")
                                        onClicked: backend.launchWithMods()
                                    }
                                }
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: hero.narrow ? 0 : 6

                                Repeater {
                                    model: [
                                        qsTr("My Mods"),
                                        qsTr("Get Mods"),
                                        qsTr("Share & Settings")
                                    ]
                                    delegate: PageTab {
                                        required property int index
                                        required property string modelData
                                        Layout.fillWidth: true
                                        Layout.maximumWidth: implicitWidth
                                        current: win.mode === index
                                        count: index === 0 ? backend.mods.length : 0
                                        surface: hero.surface
                                        leftPadding: hero.narrow ? 8 : 12
                                        text: modelData
                                        onClicked: win.mode = index
                                    }
                                }

                                Item { Layout.fillWidth: true }

                                AccentButton {
                                    objectName: "helpButton"
                                    flat: true
                                    visible: !hero.narrow // the ? key still works
                                    text: "?"
                                    Accessible.name: qsTr("Keyboard shortcuts")
                                    ToolTip.visible: hovered
                                    ToolTip.text: qsTr("Keyboard shortcuts")
                                    onClicked: helpPopup.open()
                                }
                            }
                        }
                    }

                    // The line under the header moves while Modbox is working.
                    Item {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 2
                        visible: backend.games.length > 0

                        Rectangle {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            height: 1
                            color: theme.hairline
                        }
                        ProgressBar {
                            objectName: "activity"
                            anchors.fill: parent
                            visible: backend.busy || backend.storeLoading
                            indeterminate: true
                        }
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
                            onOpenCollection: url => collectionDialog.openWithUrl(url)
                        }
                    }

                    // Empty state when zero games exist
                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        visible: backend.games.length === 0

                        ColumnLayout {
                            objectName: "welcome"
                            anchors.centerIn: parent
                            visible: backend.gameFilter.trim() === ""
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
                                color: theme.secondaryText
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

            // The last thing that happened. A long message wraps, so it can always be read to the end.
            Rectangle {
                id: statusBar
                objectName: "statusBar"
                readonly property color ink: theme.textOn(color)
                Layout.fillWidth: true
                Layout.preferredHeight: statusRow.implicitHeight + 8
                visible: backend.statusMessage !== ""
                // Not the accent colour: in a red theme, good news would look like an error.
                color: backend.statusError ? theme.colors.red : theme.panel

                Rectangle {
                    width: parent.width
                    height: 1
                    color: theme.outline
                    visible: !backend.statusError
                }
                RowLayout {
                    id: statusRow
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: 20
                    anchors.rightMargin: 12
                    spacing: 10
                    Label {
                        visible: backend.statusError
                        text: "!"
                        font.pixelSize: 15
                        font.bold: true
                        color: statusBar.ink
                        Accessible.name: qsTr("Error")
                    }
                    Label {
                        objectName: "statusText"
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignLeft
                        text: backend.statusMessage
                        textFormat: Text.PlainText
                        font.pixelSize: 12
                        color: statusBar.ink
                        wrapMode: Text.Wrap
                        maximumLineCount: 6
                        elide: Text.ElideRight
                    }
                    AccentButton {
                        flat: true
                        textColor: statusBar.ink
                        text: "×"
                        Accessible.name: qsTr("Close message")
                        onClicked: backend.clearStatus()
                    }
                }
            }
        }

        // Full-window drag-and-drop installer
        DropArea {
            id: dropArea
            anchors.fill: parent
            enabled: backend.games.length > 0 && !win.blocked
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
                    width: Math.min(460, parent.width - 48)
                    height: dropText.implicitHeight + 48
                    radius: theme.radius
                    color: theme.background
                    border.color: theme.accent
                    border.width: 2

                    ColumnLayout {
                        id: dropText
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.margins: 20
                        spacing: 6
                        Label {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            text: qsTr("Drop to add mod to %1").arg(backend.currentGame.title || "")
                            textFormat: Text.PlainText
                            font.pixelSize: 18
                            font.bold: true
                            wrapMode: Text.Wrap
                            maximumLineCount: 2
                            elide: Text.ElideRight
                        }
                        Label {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            color: theme.secondaryText
                            text: qsTr("Supports .zip, .7z, .pak, .dll, folders, and friend packs")
                        }
                    }
                }
            }
        }
    }

    // The file windows take a moment to load, so only once one is asked for.
    Loader {
        id: picker
        property var done: null
        function ask(folder, then) {
            done = then
            active = true
            if (folder)
                item.pickFolder()
            else
                item.pickFile()
        }
        active: false
        source: "FilePicker.qml"
    }
    Connections {
        target: picker.item
        ignoreUnknownSignals: true
        function onPicked(path) { picker.done(path) }
    }

    // Dialog 1: Add Custom Game
    AskDialog {
        id: addGameDialog
        objectName: "addGameDialog"
        property bool more: false
        title: qsTr("Add a game")
        acceptText: qsTr("Add")
        canAccept: addPathField.text.trim() !== ""
        firstFocus: addPathField
        action: () => backend.addCustomGame(addTitleField.text, addPathField.text,
                                            addLoaderBox.currentIndex === 0 ? "" : addLoaderBox.currentText,
                                            addSlugField.text, addNexusField.text, addLaunchField.text)
        onAboutToShow: {
            for (const field of [addTitleField, addPathField, addSlugField, addNexusField, addLaunchField])
                field.text = ""
            addLoaderBox.currentIndex = 0
            more = false
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 8
            spacing: 8
            Field {
                id: addPathField
                objectName: "addPathField"
                Layout.fillWidth: true
                placeholderText: qsTr("Game folder path")
                onAccepted: addGameDialog.submit()
            }
            AccentButton {
                text: qsTr("Browse...")
                onClicked: picker.ask(true, path => { addPathField.text = path })
            }
        }
        Field {
            id: addTitleField
            objectName: "addTitleField"
            Layout.fillWidth: true
            placeholderText: qsTr("Game name (optional)")
            onAccepted: addGameDialog.submit()
        }
        AccentButton {
            flat: true
            text: addGameDialog.more ? qsTr("▾ Fewer options") : qsTr("▸ More options")
            onClicked: addGameDialog.more = !addGameDialog.more
        }
        ColumnLayout {
            Layout.fillWidth: true
            visible: addGameDialog.more
            spacing: 12
            Choice {
                id: addLoaderBox
                Layout.fillWidth: true
                model: [qsTr("Find the mod loader for me"), "BepInEx", "MelonLoader", "GDWeave", "ReturnOfModding", "SMAPI", "CreationEngine", "BG3", "UnrealPak", "UE4SS", "REDengine", "ASI/DLL", "Recomp", "SwitchMod", "Emulator"]
            }
            Field { id: addSlugField; Layout.fillWidth: true; placeholderText: qsTr("Thunderstore page name (optional)") }
            Field { id: addNexusField; Layout.fillWidth: true; placeholderText: qsTr("Nexus Mods page name (optional)") }
            Field { id: addLaunchField; Layout.fillWidth: true; placeholderText: qsTr("Launch command (optional)") }
        }
    }

    // Dialog 2: New Mod Pack (Profile)
    AskDialog {
        id: newProfileDialog
        objectName: "newProfileDialog"
        title: qsTr("New mod pack")
        acceptText: qsTr("Create")
        canAccept: profileNameField.text.trim() !== ""
        firstFocus: profileNameField
        action: () => backend.createProfile(profileNameField.text.trim(), cloneCheck.checked)
        onAboutToShow: {
            profileNameField.text = ""
            cloneCheck.checked = backend.activeProfile !== "Vanilla"
        }

        Field {
            id: profileNameField
            objectName: "profileNameField"
            Layout.fillWidth: true
            Layout.topMargin: 8
            maximumLength: 40
            placeholderText: qsTr("Pack name (e.g. Co-op Night)")
            onAccepted: newProfileDialog.submit()
        }
        CheckBox {
            id: cloneCheck
            Layout.fillWidth: true
            text: qsTr("Copy my current mods into this pack")
        }
    }

    // Dialog 3: Add Mod File or URL
    AskDialog {
        id: installModDialog
        objectName: "installModDialog"
        title: qsTr("Add a mod file or link")
        acceptText: qsTr("Add")
        canAccept: installPathField.text.trim() !== ""
        firstFocus: installPathField
        action: () => backend.installLocalMod(installPathField.text)
        onAboutToShow: installPathField.text = ""

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 8
            spacing: 8
            Field {
                id: installPathField
                objectName: "installPathField"
                Layout.fillWidth: true
                placeholderText: qsTr("File, folder or download link")
                onAccepted: installModDialog.submit()
            }
            AccentButton {
                text: qsTr("Browse...")
                onClicked: picker.ask(false, path => { installPathField.text = path })
            }
        }
        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            font.pixelSize: 12
            color: theme.secondaryText
            text: qsTr("Tip: you can also drag and drop downloaded mod files directly onto the Modbox window.")
        }
    }

    // Dialog 4: a mod from a link on Nexus Mods, for a game that isn't the one on screen
    AskDialog {
        id: linkDialog
        objectName: "linkDialog"
        // The link itself, not just whether there is one: a second link replaces the first, and the
        // question has to name the mod that Add would add.
        readonly property var link: backend.pendingLink
        onLinkChanged: {
            if (!link.gameTitle) {
                close()
                return
            }
            title = qsTr("Add %1 to %2?").arg(link.modName).arg(link.gameTitle)
            open()
        }
        body: qsTr("You clicked a download link on Nexus Mods.")
        acceptText: qsTr("Add")
        action: () => backend.acceptLink()
        onRejected: backend.dismissLink()
    }

    // Dialog 5: Interactive FOMOD option wizard
    FomodDialog {
        id: fomodDialog
        objectName: "fomodDialog"
    }

    // Dialog 6: what is in a collection on Nexus Mods
    CollectionDialog {
        id: collectionDialog
        objectName: "collectionDialog"
        onStarted: win.mode = 0
    }

    // Keyboard Shortcuts Overlay (?)
    Popup {
        id: helpPopup
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        height: Math.min(implicitHeight, win.height - 24)
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.outline
            radius: theme.radius
        }
        Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }

        contentItem: Flickable {
            implicitWidth: helpCol.implicitWidth
            implicitHeight: helpCol.implicitHeight
            contentWidth: width
            contentHeight: helpCol.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            ColumnLayout {
                id: helpCol
                width: parent.width
                spacing: 8

                Label {
                    text: qsTr("Keyboard shortcuts")
                    font.pixelSize: 18
                    font.bold: true
                }
                GridLayout {
                    columns: 2
                    columnSpacing: 20
                    rowSpacing: 6

                    Repeater {
                        model: [
                            "1 – 3", qsTr("Switch tabs (My Mods / Get Mods / Share)"),
                            "↑ / ↓", qsTr("Select game, or a mod when the mod list has the keys"),
                            "Tab", qsTr("Move to the next button or list"),
                            "Space", qsTr("Turn the marked mod on or off"),
                            "Delete", qsTr("Remove the marked mod"),
                            "Alt+↑ / Alt+↓", qsTr("Move the marked mod up or down"),
                            "S", qsTr("Run 1-click mod setup"),
                            "L", qsTr("Play game"),
                            "I", qsTr("Add mod file or link"),
                            "A", qsTr("Add a game folder"),
                            "N", qsTr("New mod pack"),
                            "R", qsTr("Refresh game list"),
                            "/", qsTr("Search games"),
                            "?", qsTr("Show shortcuts"),
                            "Esc", qsTr("Close a message or leave a field"),
                            "Q", qsTr("Quit")
                        ]
                        delegate: Label {
                            required property int index
                            required property string modelData
                            readonly property bool isKey: index % 2 === 0
                            Layout.fillWidth: !isKey
                            horizontalAlignment: Text.AlignLeft
                            text: modelData
                            textFormat: Text.PlainText
                            font.bold: isKey
                            color: isKey ? theme.accentText : theme.foreground
                        }
                    }
                }
            }
        }
    }
}
