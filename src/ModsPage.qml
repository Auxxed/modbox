import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    signal openInstallDialog()
    signal openBrowseTab()

    readonly property bool asking: question.opened || conflictDialog.opened || savesDialog.opened || huntQuestion.opened || exitLog.opened
    readonly property bool keysInList: modList.activeFocus
    readonly property bool blocked: Boolean(backend.currentGame.modsBlocked)
    readonly property bool unsupported: backend.setupStep === "unsupported"
    readonly property bool narrow: width < 600
    readonly property string gameId: backend.selectedGameId
    onGameIdChanged: filterField.clear()

    // The whole list, or the part of it that was searched for
    readonly property string filter: filterField.text.trim().toLowerCase()
    readonly property var shownMods: filter === "" ? backend.mods : backend.mods.filter(
        mod => (mod.name + "\n" + mod.author).toLowerCase().includes(filter))
    readonly property bool sortable: filter === "" && shownMods.length > 1 && !backend.busy && !backend.hunt.running
    readonly property int enabledCount: backend.mods.filter(mod => mod.enabled).length
    readonly property var newestSave: backend.saveBackups.length > 0 ? backend.saveBackups[0] : null

    // Later in the list wins where two mods change the same file.
    function move(index, delta) {
        const mod = modList.mods[index]
        if (!sortable || !mod || index + delta < 0 || index + delta >= modList.count)
            return
        backend.moveMod(mod.id, delta)
        modList.currentIndex = modList.mods.findIndex(other => other.id === mod.id)
    }

    // Turning off or removing a mod that others can't run without is asked about first.
    function change(mod, remove) {
        const needed = mod.enabled && (mod.isLoader || mod.neededBy.length > 0)
        if (!needed) {
            page.act(mod.id, remove)
            return
        }
        question.title = (remove ? qsTr("Remove %1?") : qsTr("Turn off %1?")).arg(mod.name)
        question.acceptText = remove ? qsTr("Remove") : qsTr("Turn off")
        question.body = mod.isLoader
                        ? qsTr("The other mods can't start without it.")
                        : qsTr("These mods need it: %1.").arg(mod.neededBy.join(", "))
        question.action = () => page.act(mod.id, remove)
        question.open()
    }

    function act(modId, remove) {
        const fromList = keysInList
        if (remove)
            backend.removeMod(modId)
        else
            backend.toggleMod(modId)
        if (fromList)
            modList.forceActiveFocus() // Its row may be gone
    }

    AskDialog {
        id: question
        objectName: "modQuestion"
        dangerous: true
        property bool fromList: false
        onAboutToShow: fromList = page.keysInList
        onClosed: if (fromList) modList.forceActiveFocus()
    }

    ConflictDialog {
        id: conflictDialog
        objectName: "conflictDialog"
    }

    SavesDialog { id: savesDialog }

    LogDialog {
        id: exitLog
        objectName: "exitLog"
    }

    AskDialog {
        id: huntQuestion
        objectName: "huntQuestion"
        title: qsTr("Find the mod that breaks %1?").arg(backend.currentGame.title || "")
        acceptText: qsTr("Start")
        body: qsTr("Modbox turns half of your mods off, and you try the game. Then you say whether it's still broken, and it halves again. With %Ln mods on, that takes at most %1 tries. Your mods are put back as they were when it's done, and your saves are backed up before each try.", "", page.enabledCount)
              .arg(Math.ceil(Math.log(Math.max(2, page.enabledCount)) / Math.LN2))
        action: () => {
            backend.startHunt()
            return !backend.statusError
        }
    }

    FittingPage {
        anchors.fill: parent
        spacing: 14

        // Games that can be modded offline but ban for it online
        AntiCheatWarning { Layout.fillWidth: true }

        HuntCard { Layout.fillWidth: true }

        GameExitCard {
            Layout.fillWidth: true
            onShowLog: exitLog.openLog()
        }

        SetupCard {
            Layout.fillWidth: true
            visible: wanted && !(page.unsupported && backend.mods.length === 0) // Then the empty list says it
        }

        ExtenderCard { Layout.fillWidth: true }

        CollectionCard { Layout.fillWidth: true }

        // Mods are paused
        Rectangle {
            Layout.fillWidth: true
            visible: backend.activeProfile === "Vanilla" && backend.moddedProfile !== ""
            implicitHeight: pausedRow.implicitHeight + 16
            radius: Math.min(4, theme.radius)
            color: theme.panel
            border.color: theme.hairline

            RowLayout {
                id: pausedRow
                anchors.fill: parent
                anchors.margins: 8
                anchors.leftMargin: 12
                anchors.rightMargin: 12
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
                    onClicked: backend.selectProfile(backend.moddedProfile || "Default")
                }
            }
        }

        // Top action row (only shown once at least one mod is installed)
        GridLayout {
            Layout.fillWidth: true
            visible: backend.mods.length > 0 && !page.blocked
            columns: page.narrow ? 1 : 2
            columnSpacing: 10
            rowSpacing: 8

            RowLayout {
                Layout.fillWidth: true
                spacing: 0

                Field {
                    id: filterField
                    objectName: "modFilter"
                    visible: backend.mods.length >= 6 || text !== ""
                    Layout.fillWidth: true
                    Layout.maximumWidth: page.narrow ? Number.POSITIVE_INFINITY : 260
                    placeholderText: qsTr("Search your mods...")
                }
                Label {
                    visible: !filterField.visible
                    text: qsTr("Active mods — flip any switch on or off")
                    color: theme.secondaryText
                    font.pixelSize: 13
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    wrapMode: Text.Wrap
                }
                Item { // The buttons stay at the end of the row
                    visible: filterField.visible && !page.narrow
                    Layout.fillWidth: true
                }
            }
            RowLayout {
                spacing: 10

                AccentButton {
                    objectName: "checkUpdatesButton"
                    visible: backend.canCheckUpdates && backend.outdatedModCount === 0
                    enabled: !backend.busy && !backend.storeLoading
                    text: qsTr("Check updates")
                    onClicked: backend.checkModUpdates()
                }
                AccentButton {
                    objectName: "updateAllButton"
                    visible: backend.outdatedModCount > 0
                    enabled: !backend.busy
                    text: qsTr("Update all (%1)").arg(backend.outdatedModCount)
                    highlighted: true
                    onClicked: backend.updateAllMods()
                }
                AccentButton {
                    objectName: "sortOrderButton"
                    visible: page.sortable && backend.mods.length > 1
                    enabled: !backend.busy
                    text: qsTr("Sort order")
                    onClicked: backend.sortLoadOrder()
                }
                AccentButton {
                    text: qsTr("Add mod file")
                    onClicked: page.openInstallDialog()
                }
                AccentButton {
                    visible: !page.narrow // The tab above does the same
                    text: qsTr("Get more mods")
                    highlighted: backend.outdatedModCount === 0
                    onClicked: page.openBrowseTab()
                }
            }
        }

        // Main mods card area
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 200
            clip: true
            radius: Math.min(8, theme.radius)
            color: theme.panel
            border.color: theme.hairline

            // Tab or a click moves the keyboard in here: ↑ ↓ pick a mod, Space flips it, Alt with ↑ ↓ moves it.
            ListView {
                id: modList
                objectName: "modList"
                anchors.fill: parent
                anchors.margins: 10
                clip: true
                spacing: 8
                // Counted rather than handed the list, which every switch would rebuild from the top.
                readonly property var mods: page.shownMods
                model: mods.length
                activeFocusOnTab: count > 0 || activeFocus // It can't be taken away while the keyboard is in here
                Keys.onSpacePressed: if (currentIndex >= 0) page.change(mods[currentIndex], false)
                Keys.onReturnPressed: if (currentIndex >= 0 && mods[currentIndex].conflicts && mods[currentIndex].conflicts.length > 0) conflictDialog.openFor(mods[currentIndex].id)
                Keys.onEnterPressed: if (currentIndex >= 0 && mods[currentIndex].conflicts && mods[currentIndex].conflicts.length > 0) conflictDialog.openFor(mods[currentIndex].id)
                Keys.onDeletePressed: if (currentIndex >= 0) page.change(mods[currentIndex], true)
                Keys.onPressed: event => {
                    if (!(event.modifiers & Qt.AltModifier) || (event.key !== Qt.Key_Up && event.key !== Qt.Key_Down))
                        return
                    event.accepted = true
                    page.move(currentIndex, event.key === Qt.Key_Up ? -1 : 1)
                }
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                delegate: ListRow {
                    id: modRow
                    required property int index
                    readonly property var modelData: modList.mods[index] || {
                        id: "", name: "", author: "", version: "", enabled: false, isLoader: false, neededBy: [], conflicts: [], disabledDepIds: [], disabledDepSummary: ""
                    }
                    readonly property bool clashes: modelData.conflicts && modelData.conflicts.length > 0
                    readonly property bool missingDep: Boolean(modelData.disabledDepIds && modelData.disabledDepIds.length > 0)
                    width: ListView.view.width
                    height: page.narrow ? 100 : 68
                    restingColor: theme.background
                    selected: modList.activeFocus && ListView.isCurrentItem
                    hovered: mouse.containsMouse
                    border.color: (clashes || missingDep) ? theme.colors.yellow : theme.hairline

                    MouseArea {
                        id: mouse
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: {
                            modList.currentIndex = modRow.index
                            modList.forceActiveFocus()
                        }
                    }

                    GridLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        anchors.topMargin: 6
                        anchors.bottomMargin: 6
                        columns: page.narrow ? 2 : 3 // The buttons go below the name when there is little room
                        columnSpacing: 12
                        rowSpacing: 0

                        Switch {
                            checked: modRow.modelData.enabled
                            Accessible.name: modRow.modelData.name
                            onActiveFocusChanged: if (activeFocus) modList.currentIndex = modRow.index
                            onToggled: {
                                // The switch follows the mod, which stays as it is when the answer is no.
                                checked = Qt.binding(() => modRow.modelData.enabled)
                                page.change(modRow.modelData, false)
                            }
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
                                    Layout.minimumWidth: Math.min(90, Math.ceil(implicitWidth))
                                    text: modRow.modelData.name
                                    textFormat: Text.PlainText
                                    font.pixelSize: 15
                                    font.bold: true
                                    elide: Text.ElideRight
                                    color: theme.readable(modRow.modelData.enabled ? theme.foreground : theme.secondaryText, modRow.surface)
                                }
                                BadgePill {
                                    objectName: "conflictBadge"
                                    Layout.fillWidth: true
                                    Layout.maximumWidth: implicitWidth
                                    visible: modRow.clashes
                                    clickable: true
                                    text: modRow.modelData.conflictSummary
                                          ? qsTr("Overlaps: %1").arg(modRow.modelData.conflictSummary) : qsTr("Overlaps another mod")
                                    hint: text + "\n" + qsTr("Click to inspect overlapping files and pick which mod wins.")
                                    pillColor: theme.colors.yellow
                                    textColor: theme.textOn(pillColor)
                                    onClicked: conflictDialog.openFor(modRow.modelData.id)
                                }
                                BadgePill {
                                    objectName: "disabledDepBadge"
                                    Layout.fillWidth: true
                                    Layout.maximumWidth: implicitWidth
                                    visible: modRow.missingDep
                                    text: qsTr("Needs %1 (off)").arg(modRow.modelData.disabledDepSummary || "")
                                    hint: qsTr("This mod needs %1, which is turned off.").arg(modRow.modelData.disabledDepSummary || "")
                                    pillColor: theme.colors.yellow
                                    textColor: theme.textOn(pillColor)
                                }
                                Item { Layout.fillWidth: true; Layout.maximumWidth: 1 }
                            }

                            Label {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignLeft
                                text: modRow.modelData.author !== ""
                                      ? qsTr("by %1 · v%2").arg(modRow.modelData.author).arg(modRow.modelData.version)
                                      : qsTr("v%1").arg(modRow.modelData.version)
                                textFormat: Text.PlainText
                                color: theme.readable(theme.secondaryText, modRow.surface)
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                        }

                        RowLayout {
                            Layout.columnSpan: page.narrow ? 2 : 1
                            Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                            spacing: 6

                            AccentButton {
                                objectName: "turnOnDepsButton"
                                visible: modRow.missingDep
                                enabled: !backend.busy
                                text: qsTr("Turn on")
                                Accessible.name: qsTr("Turn on %1").arg(modRow.modelData.disabledDepSummary || "")
                                ToolTip.visible: hovered
                                ToolTip.text: Accessible.name
                                onActiveFocusChanged: if (activeFocus) modList.currentIndex = modRow.index
                                onClicked: backend.enableMods(modRow.modelData.disabledDepIds)
                            }
                            AccentButton {
                                visible: Boolean(modRow.modelData.updateAvailable)
                                enabled: !backend.busy
                                leftPadding: 14
                                text: qsTr("Update to v%1").arg(modRow.modelData.latestVersion || "")
                                Layout.maximumWidth: 200
                                highlighted: true
                                onActiveFocusChanged: if (activeFocus) modList.currentIndex = modRow.index
                                onClicked: backend.updateMod(modRow.modelData.id)
                            }
                            AccentButton {
                                flat: true
                                visible: page.filter === "" && modList.count > 1
                                enabled: page.sortable && modRow.index > 0
                                text: "↑"
                                Accessible.name: qsTr("Move up. Mods further down win when two change the same file.")
                                ToolTip.visible: hovered
                                ToolTip.text: Accessible.name
                                onActiveFocusChanged: if (activeFocus) modList.currentIndex = modRow.index
                                onClicked: page.move(modRow.index, -1)
                            }
                            AccentButton {
                                flat: true
                                visible: page.filter === "" && modList.count > 1
                                enabled: page.sortable && modRow.index < modList.count - 1
                                text: "↓"
                                Accessible.name: qsTr("Move down. Mods further down win when two change the same file.")
                                ToolTip.visible: hovered
                                ToolTip.text: Accessible.name
                                onActiveFocusChanged: if (activeFocus) modList.currentIndex = modRow.index
                                onClicked: page.move(modRow.index, 1)
                            }
                            AccentButton {
                                flat: true
                                text: qsTr("Remove")
                                onActiveFocusChanged: if (activeFocus) modList.currentIndex = modRow.index
                                onClicked: page.change(modRow.modelData, true)
                            }
                        }
                    }
                }
            }

            Label {
                anchors.centerIn: parent
                width: Math.min(implicitWidth, parent.width - 40)
                visible: backend.mods.length > 0 && modList.count === 0
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                color: theme.secondaryText
                text: qsTr("None of your mods match that search.")
            }

            // Friendly empty state
            Flickable {
                id: empty
                anchors.fill: parent
                anchors.margins: 20
                visible: backend.mods.length === 0
                contentWidth: width
                contentHeight: emptyCol.implicitHeight
                clip: true

                ColumnLayout {
                    id: emptyCol
                    readonly property bool paused: backend.activeProfile === "Vanilla"
                    readonly property string game: backend.currentGame.title || ""
                    width: Math.min(parent.width, 440)
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: Math.max(0, Math.round((empty.height - implicitHeight) / 2))
                    spacing: 12

                    Label {
                        objectName: "emptyTitle"
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                        font.pixelSize: 19
                        font.bold: true
                        textFormat: Text.PlainText
                        text: {
                            if (page.blocked)
                                return qsTr("No mods for %1").arg(emptyCol.game)
                            if (emptyCol.paused)
                                return qsTr("Playing original game (no mods)")
                            if (page.unsupported)
                                return qsTr("Modbox can't set up %1").arg(emptyCol.game)
                            if (!backend.currentGame.modsAvailable)
                                return qsTr("No mod site for %1").arg(emptyCol.game)
                            return qsTr("No mods added yet")
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        font.pixelSize: 13
                        color: theme.secondaryText
                        text: {
                            if (page.blocked)
                                return qsTr("%1 is an online game with anti-cheat. Modbox won't put mods into it, because that can get your account banned.").arg(emptyCol.game)
                            if (emptyCol.paused)
                                return backend.moddedProfile !== ""
                                       ? qsTr("Your mods are paused, not deleted. Click Turn mods on to use them again.")
                                       : qsTr("Add a mod, and Modbox turns mods on for you.")
                            if (page.unsupported)
                                return backend.unsupportedReason
                            if (!backend.currentGame.modsAvailable)
                                return qsTr("Modbox doesn't know where to find mods for this game. If you have a mod file, drop it onto this window.")
                            return qsTr("Click Get Mods to browse popular mods, or simply drag any downloaded mod file (.zip or .pak) onto this window.")
                        }
                        textFormat: Text.PlainText
                    }

                    ButtonRow {
                        Layout.alignment: Qt.AlignHCenter
                        visible: !page.blocked && !page.unsupported && !(emptyCol.paused && backend.moddedProfile !== "")
                        room: emptyCol.width

                        AccentButton {
                            Layout.fillWidth: true
                            visible: Boolean(backend.currentGame.modsAvailable)
                            text: qsTr("Get Mods")
                            highlighted: true
                            onClicked: page.openBrowseTab()
                        }
                        AccentButton {
                            Layout.fillWidth: true
                            text: qsTr("Add mod file")
                            onClicked: page.openInstallDialog()
                        }
                    }
                }
            }
        }

        // Where the saves are, and the way to the mod that breaks the game
        RowLayout {
            objectName: "modsFooter"
            Layout.fillWidth: true
            visible: !page.blocked && (backend.saveFolders.length > 0 || backend.saveBackups.length > 0 || page.enabledCount >= 2)
            spacing: 10

            Label {
                objectName: "savesLine"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                elide: Text.ElideRight
                textFormat: Text.PlainText
                font.pixelSize: 12
                color: theme.secondaryText
                text: {
                    if (page.newestSave)
                        return qsTr("Saves backed up %1, before each play").arg(savesDialog.when(page.newestSave.when, savesDialog.now))
                    if (backend.saveFolders.length > 0)
                        return qsTr("Your saves are backed up each time you play from here")
                    return ""
                }
            }
            AccentButton {
                objectName: "savesButton"
                visible: backend.saveFolders.length > 0 || backend.saveBackups.length > 0
                flat: true
                text: qsTr("Saves")
                onClicked: savesDialog.open()
            }
            AccentButton {
                objectName: "huntButton"
                visible: page.enabledCount >= 2 && !backend.hunt.running && backend.activeProfile !== "Vanilla"
                enabled: !backend.busy
                flat: true
                text: qsTr("Find the broken mod")
                onClicked: huntQuestion.open()
            }
        }
    }
}
