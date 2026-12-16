import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    signal openInstallDialog()
    signal openBrowseTab()

    readonly property bool asking: question.opened
    readonly property bool keysInList: modList.activeFocus
    readonly property bool blocked: Boolean(backend.currentGame.modsBlocked)
    readonly property bool unsupported: backend.setupStep === "unsupported"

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

    FittingPage {
        anchors.fill: parent
        spacing: 14

        // Games that can be modded offline but ban for it online
        AntiCheatWarning { Layout.fillWidth: true }

        SetupCard {
            Layout.fillWidth: true
            visible: wanted && !(page.unsupported && backend.mods.length === 0) // Then the empty list says it
        }

        // Mods are paused
        Rectangle {
            Layout.fillWidth: true
            visible: backend.activeProfile === "Vanilla" && backend.moddedProfile !== ""
            implicitHeight: pausedRow.implicitHeight + 16
            radius: Math.min(4, theme.radius)
            color: theme.panel
            border.color: theme.selection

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
        RowLayout {
            Layout.fillWidth: true
            visible: backend.mods.length > 0 && !page.blocked
            spacing: 10

            Label {
                text: qsTr("Active mods — flip any switch on or off")
                color: theme.secondaryText
                font.pixelSize: 13
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.Wrap
            }
            AccentButton {
                text: qsTr("Add mod file")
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
            Layout.minimumHeight: 200
            clip: true
            radius: theme.radius
            color: theme.panel
            border.color: theme.selection

            // Tab or a click moves the keyboard in here: ↑ ↓ pick a mod, Space flips it.
            ListView {
                id: modList
                objectName: "modList"
                anchors.fill: parent
                anchors.margins: 10
                clip: true
                spacing: 8
                // Counted rather than handed the list, which every switch would rebuild from the top.
                readonly property var mods: backend.mods
                model: mods.length
                activeFocusOnTab: count > 0
                Keys.onSpacePressed: if (currentIndex >= 0) page.change(mods[currentIndex], false)
                Keys.onDeletePressed: if (currentIndex >= 0) page.change(mods[currentIndex], true)

                delegate: ListRow {
                    id: modRow
                    required property int index
                    readonly property var modelData: modList.mods[index] || {
                        id: "", name: "", author: "", version: "", enabled: false, isLoader: false, neededBy: [], conflicts: []
                    }
                    readonly property bool clashes: modelData.conflicts && modelData.conflicts.length > 0
                    width: ListView.view.width
                    height: 64
                    restingColor: theme.background
                    selected: modList.activeFocus && ListView.isCurrentItem
                    border.color: clashes ? theme.colors.yellow : theme.selection

                    MouseArea {
                        anchors.fill: parent
                        onClicked: {
                            modList.currentIndex = modRow.index
                            modList.forceActiveFocus()
                        }
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 12
                        spacing: 12

                        Switch {
                            checked: modRow.modelData.enabled
                            onActiveFocusChanged: if (activeFocus) modList.currentIndex = modRow.index
                            onToggled: {
                                // The switch follows the mod, which stays as it is when the answer is no.
                                checked = Qt.binding(() => modRow.modelData.enabled)
                                page.change(modRow.modelData, false)
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                Label {
                                    Layout.fillWidth: true
                                    Layout.maximumWidth: Math.ceil(implicitWidth)
                                    text: modRow.modelData.name
                                    textFormat: Text.PlainText
                                    font.pixelSize: 15
                                    font.bold: true
                                    elide: Text.ElideRight
                                    color: modRow.modelData.enabled ? theme.foreground
                                                                    : theme.readable(theme.secondaryText, modRow.surface)
                                }
                                BadgePill {
                                    visible: modRow.clashes
                                    text: qsTr("Overlaps another mod")
                                    pillColor: theme.colors.yellow
                                }
                                Item { Layout.fillWidth: true }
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

                        AccentButton {
                            flat: true
                            text: qsTr("Remove")
                            onActiveFocusChanged: if (activeFocus) modList.currentIndex = modRow.index
                            onClicked: page.change(modRow.modelData, true)
                        }
                    }
                }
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
    }
}
