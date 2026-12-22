import QtQuick
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui

// Lists the games Modbox has modded and switches each one between its packs.
// Everything shown comes from `modbox status --json`; game titles and pack names
// are other people's text, so they are checked, capped and drawn as plain text.
BarWidget {
  id: root
  moduleName: "auxxed.modbox"
  implicitWidth: button.implicitWidth
  implicitHeight: button.implicitHeight

  readonly property int maxReport: 1048576
  readonly property int maxGames: 8
  readonly property int maxPacks: 12

  property bool popupOpen: false
  property bool loading: false
  property int moddedGames: 0
  property var games: []
  property int hiddenGames: 0
  property string problem: "" // "", "not_installed" or "status_failed"
  // The last switch: what it was and how it went, kept as facts so that the
  // sentence follows a change of language.
  property var lastSwitch: ({ result: "", title: "", pack: "", reason: "" })

  readonly property string message: {
    if (root.problem !== "")
      return strings.t(root.problem)
    const last = root.lastSwitch
    if (last.result === "")
      return ""
    if (last.result === "failed" && last.reason !== "")
      return strings.t("switch_failed_reason").arg(last.title).arg(last.reason)
    return strings.t("switch_" + last.result).arg(last.title).arg(root.packLabel(last.pack))
  }

  function close() {
    popupOpen = false
  }

  // Control and text-direction characters out, length capped.
  function clean(value, limit) {
    if (typeof value !== "string")
      return ""
    const text = value.replace(/[\u0000-\u001f\u007f-\u009f\u200e\u200f\u2028-\u202e\u2066-\u2069]/g, " ").trim()
    return text.length > limit ? text.slice(0, limit - 1) + "\u2026" : text
  }

  function count(value) {
    const number = Number(value)
    return Number.isInteger(number) && number > 0 ? Math.min(number, 99999) : 0
  }

  // A name modbox reads back as the same name, and never as an option.
  function usableName(value) {
    return typeof value === "string" && value.length > 0 && value.length <= 200
        && value[0] !== "-" && !/[\u0000-\u001f]/.test(value)
  }

  // Modbox calls its two built-in packs Vanilla and Default; nobody else does.
  function packLabel(name) {
    if (name === "Vanilla")
      return strings.t("pack_original")
    if (name === "Default")
      return strings.t("pack_modded")
    return root.clean(name, 40)
  }

  // Only games with something to switch: mods added, a pack of their own, or
  // one that Modbox has put in place.
  function readGames(list) {
    const found = []
    for (const game of (Array.isArray(list) ? list.slice(0, 5000) : [])) {
      if (!game || typeof game !== "object" || !root.usableName(game.id))
        continue
      const packs = (Array.isArray(game.profiles) ? game.profiles : []).filter(root.usableName)
      const deployed = typeof game.deployedProfile === "string" ? game.deployedProfile : ""
      if (packs.length === 0 || (deployed === "" && packs.length <= 2 && root.count(game.totalModCount) === 0))
        continue
      const isEmptyPack = game.activeProfile === deployed && root.count(game.enabledModCount) === 0
      const modded = deployed !== "" && deployed !== "Vanilla" && !isEmptyPack
      found.push({
        id: game.id,
        title: root.clean(game.title, 80) || root.clean(game.id, 80),
        packs: packs.slice(0, root.maxPacks),
        deployed: deployed,
        modded: modded,
        mods: modded && game.activeProfile === deployed ? root.count(game.enabledModCount) : 0
      })
    }
    return found.sort((a, b) => a.modded === b.modded ? a.title.localeCompare(b.title) : (a.modded ? -1 : 1))
  }

  function refreshStatus() {
    if (statusProc.running)
      return
    loading = true
    statusProc.report = ""
    statusProc.running = true
    statusDeadline.restart()
  }

  function finishStatus(failure) {
    if (!loading)
      return
    loading = false
    statusDeadline.stop()
    const report = statusProc.report
    statusProc.report = ""
    if (failure === "") {
      try {
        const found = readGames(JSON.parse(report).games)
        games = found.slice(0, maxGames)
        hiddenGames = found.length - games.length
        moddedGames = found.filter(game => game.modded).length
      } catch (e) {
        failure = "status_failed"
      }
    }
    problem = failure
  }

  function switchPack(game, pack) {
    if (actionProc.running)
      return
    lastSwitch = { result: "running", title: game.title, pack: pack, reason: "" }
    actionProc.reason = ""
    actionProc.command = ["modbox", "switch", game.id, pack, "--deploy", "--auto-proton", "--json"]
    actionProc.running = true
  }

  function finishSwitch(ok) {
    if (lastSwitch.result !== "running")
      return
    const lines = actionProc.reason.split("\n").map(line => root.clean(line, 200)).filter(line => line !== "")
    lastSwitch = {
      result: ok ? "done" : "failed",
      title: lastSwitch.title,
      pack: lastSwitch.pack,
      reason: ok || lines.length === 0 ? "" : lines[lines.length - 1]
    }
    refreshStatus()
  }

  function openModbox() {
    popupOpen = false
    Quickshell.execDetached(["modbox"])
  }

  Component.onCompleted: refreshStatus()

  Commons.Translations {
    id: strings
    directory: Qt.resolvedUrl("i18n")
  }

  // A program that isn't there never reports an exit, only that it stopped
  // running. Asked a moment later, so a real exit is handled first.
  function checkStarted() {
    // Asked while the bar was reloading: this widget is already gone.
    if (!root || typeof root.finishStatus !== "function")
      return
    if (!statusProc.running)
      root.finishStatus("not_installed")
    if (!actionProc.running)
      root.finishSwitch(false)
  }

  Process {
    id: statusProc
    property string report: ""
    command: ["modbox", "status", "--json"]
    stdout: SplitParser {
      splitMarker: ""
      onRead: data => {
        statusProc.report += data
        if (statusProc.report.length > root.maxReport) {
          root.finishStatus("status_failed")
          statusProc.signal(15)
        }
      }
    }
    onExited: code => root.finishStatus(code === 0 ? "" : "status_failed")
    onRunningChanged: {
      if (!running)
        Qt.callLater(root.checkStarted)
    }
  }

  Timer {
    id: statusDeadline
    interval: 20000
    onTriggered: {
      root.finishStatus("status_failed")
      statusProc.signal(15)
    }
  }

  // No deadline: stopping this halfway would leave a game half switched.
  Process {
    id: actionProc
    property string reason: ""
    stderr: SplitParser {
      splitMarker: ""
      onRead: data => actionProc.reason = (actionProc.reason + data).slice(-4096)
    }
    onExited: code => root.finishSwitch(code === 0)
    onRunningChanged: {
      if (!running)
        Qt.callLater(root.checkStarted)
    }
  }

  WidgetButton {
    id: button
    anchors.fill: parent
    bar: root.bar
    text: root.moddedGames > 0
          ? ("\u{F03D7} " + Commons.I18n.formatNumber(root.moddedGames))
          : "\u{F03D7}"
    // Only our own words and a number: the shell may read markup in a tooltip.
    tooltipText: root.moddedGames > 0
                 ? strings.tn("tooltip_active", root.moddedGames).arg(Commons.I18n.formatNumber(root.moddedGames))
                 : strings.t("tooltip_idle")
    onPressed: function(mouseButton) {
      if (mouseButton === Qt.RightButton) {
        root.openModbox()
      } else {
        root.popupOpen = !root.popupOpen
        if (root.popupOpen)
          root.refreshStatus()
      }
    }
  }

  PopupCard {
    id: popup
    anchorItem: root
    bar: root.bar
    owner: root
    open: root.popupOpen
    contentWidth: popup.fittedContentWidth(Style.space(340))
    contentHeight: popup.fittedContentHeight(cardColumn.implicitHeight, Style.space(560))

    // Scrolls when many modded games make the list taller than the card.
    Flickable {
      anchors.fill: parent
      contentHeight: cardColumn.implicitHeight
      interactive: contentHeight > height
      boundsBehavior: Flickable.StopAtBounds
      clip: true

      Column {
        id: cardColumn
        width: parent.width
        spacing: Style.space(8)

        Row {
          width: parent.width
          spacing: Style.space(8)

          Text {
            textFormat: Text.PlainText
            text: strings.t("title")
            color: Commons.Color.popups.text
            font.family: Style.font.family
            font.pixelSize: Style.font.subtitle
            font.bold: true
            width: parent.width - openBtn.implicitWidth - Style.space(8)
            elide: Text.ElideRight
            anchors.verticalCenter: parent.verticalCenter
          }

          Rectangle {
            id: openBtn
            implicitWidth: openLabel.implicitWidth + Style.space(14)
            implicitHeight: openLabel.implicitHeight + Style.space(6)
            radius: Style.cornerRadius
            color: Commons.Color.accent

            Text {
              id: openLabel
              anchors.centerIn: parent
              textFormat: Text.PlainText
              text: strings.t("open_app")
              color: Commons.Color.background
              font.family: Style.font.family
              font.pixelSize: Style.font.caption
              font.bold: true
            }

            MouseArea {
              anchors.fill: parent
              cursorShape: Qt.PointingHandCursor
              onClicked: root.openModbox()
            }
          }
        }

        Text {
          visible: root.message !== ""
          width: parent.width
          textFormat: Text.PlainText
          text: root.message
          color: Commons.Color.muted
          font.family: Style.font.family
          font.pixelSize: Style.font.caption
          wrapMode: Text.Wrap
        }

        Text {
          visible: root.games.length === 0 && !root.loading && root.problem === ""
          width: parent.width
          textFormat: Text.PlainText
          text: strings.t("empty")
          color: Commons.Color.muted
          font.family: Style.font.family
          font.pixelSize: Style.font.body
          wrapMode: Text.Wrap
        }

        Repeater {
          model: root.games
          delegate: Rectangle {
            id: gameCard
            required property var modelData
            width: cardColumn.width
            implicitHeight: gameCol.implicitHeight + Style.space(12)
            radius: Style.cornerRadius
            color: Qt.rgba(1, 1, 1, 0.04)

            Column {
              id: gameCol
              anchors.left: parent.left
              anchors.right: parent.right
              anchors.top: parent.top
              anchors.margins: Style.space(6)
              spacing: Style.space(4)

              Row {
                width: parent.width
                spacing: Style.space(6)

                Text {
                  textFormat: Text.PlainText
                  text: gameCard.modelData.title
                  horizontalAlignment: Text.AlignLeft // set, so that it mirrors in Arabic
                  color: Commons.Color.popups.text
                  font.family: Style.font.family
                  font.pixelSize: Style.font.body
                  font.bold: true
                  width: parent.width - modsText.implicitWidth - Style.space(6)
                  elide: Text.ElideRight
                }

                Text {
                  id: modsText
                  textFormat: Text.PlainText
                  text: gameCard.modelData.mods > 0
                        ? strings.tn("mods_on", gameCard.modelData.mods).arg(Commons.I18n.formatNumber(gameCard.modelData.mods))
                        : ""
                  color: Commons.Color.muted
                  font.family: Style.font.family
                  font.pixelSize: Style.font.caption
                }
              }

              Flow {
                width: parent.width
                spacing: Style.space(4)

                Repeater {
                  model: gameCard.modelData.packs
                  delegate: Rectangle {
                    id: packChip
                    required property string modelData
                    readonly property bool inUse: modelData === gameCard.modelData.deployed
                    implicitWidth: Math.min(packText.implicitWidth + Style.space(12), gameCol.width)
                    implicitHeight: packText.implicitHeight + Style.space(4)
                    radius: Style.cornerRadius
                    color: inUse ? Commons.Color.accent : Qt.rgba(1, 1, 1, 0.06)
                    opacity: actionProc.running ? 0.5 : 1

                    Text {
                      id: packText
                      anchors.centerIn: parent
                      width: Math.min(implicitWidth, gameCol.width - Style.space(12))
                      elide: Text.ElideRight
                      textFormat: Text.PlainText
                      text: root.packLabel(packChip.modelData)
                      color: packChip.inUse ? Commons.Color.background : Commons.Color.popups.text
                      font.family: Style.font.family
                      font.pixelSize: Style.font.caption
                      font.bold: packChip.inUse
                    }

                    MouseArea {
                      anchors.fill: parent
                      cursorShape: Qt.PointingHandCursor
                      onClicked: root.switchPack(gameCard.modelData, packChip.modelData)
                    }
                  }
                }
              }
            }
          }
        }

        Text {
          visible: root.hiddenGames > 0
          width: parent.width
          textFormat: Text.PlainText
          text: strings.tn("more", root.hiddenGames).arg(Commons.I18n.formatNumber(root.hiddenGames))
          color: Commons.Color.muted
          font.family: Style.font.family
          font.pixelSize: Style.font.caption
          wrapMode: Text.Wrap
        }
      }
    }
  }
}
