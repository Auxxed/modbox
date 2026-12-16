import QtQuick
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui

BarWidget {
  id: root
  moduleName: "auxxed.modbox"
  implicitWidth: button.implicitWidth
  implicitHeight: button.implicitHeight

  property bool popupOpen: false
  property bool loading: false
  property int activeModdedGames: 0
  property int enabledMods: 0
  property int conflictCount: 0
  property string statusLine: ""
  property var gameItems: []

  function close() {
    popupOpen = false
  }

  function safeText(raw) {
    return String(raw || "").replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
  }

  function refreshStatus() {
    if (statusProc.running)
      return
    loading = true
    statusProc.buffer = ""
    statusProc.running = true
  }

  function switchAndDeploy(gameId, profileName) {
    if (actionProc.running)
      return
    statusLine = strings.t("switching").arg(String(profileName))
    actionProc.command = ["modbox", "switch", String(gameId), String(profileName), "--deploy", "--auto-proton", "--json"]
    actionProc.running = true
  }

  function launchGame(gameId) {
    if (actionProc.running)
      return
    statusLine = strings.t("launching")
    actionProc.command = ["modbox", "launch", String(gameId)]
    actionProc.running = true
  }

  function openModboxApp() {
    popupOpen = false
    root.bar.run("modbox")
  }

  Component.onCompleted: refreshStatus()

  Commons.Translations {
    id: strings
    directory: Qt.resolvedUrl("i18n")
  }

  Process {
    id: statusProc
    property string buffer: ""
    command: ["modbox", "status", "--json"]
    stdout: SplitParser {
      splitMarker: ""
      onRead: data => {
        if (statusProc.buffer.length < 262144)
          statusProc.buffer += data
      }
    }
    onExited: function(code) {
      root.loading = false
      if (code !== 0 || statusProc.buffer.trim() === "") {
        root.statusLine = strings.t("cli_missing")
        return
      }
      try {
        const parsed = JSON.parse(statusProc.buffer)
        root.activeModdedGames = Number(parsed.activeModdedGames || 0)
        root.enabledMods = Number(parsed.enabledMods || 0)
        root.conflictCount = Number(parsed.conflicts || 0)
        const list = Array.isArray(parsed.games) ? parsed.games.slice() : []
        list.sort(function(a, b) {
          const aModded = (Number(a.enabledModCount || 0) > 0 || Number(a.totalModCount || 0) > 0) ? 1 : 0
          const bModded = (Number(b.enabledModCount || 0) > 0 || Number(b.totalModCount || 0) > 0) ? 1 : 0
          if (aModded !== bModded)
            return bModded - aModded
          const aAvail = a.modsAvailable ? 1 : 0
          const bAvail = b.modsAvailable ? 1 : 0
          if (aAvail !== bAvail)
            return bAvail - aAvail
          return String(a.title || "").localeCompare(String(b.title || ""))
        })
        root.gameItems = list.slice(0, 10)
        root.statusLine = ""
      } catch (e) {
        root.statusLine = strings.t("parse_error")
      }
    }
  }

  Process {
    id: actionProc
    onExited: function(code) {
      root.statusLine = code === 0 ? strings.t("done") : strings.t("action_failed")
      root.refreshStatus()
    }
  }

  WidgetButton {
    id: button
    anchors.fill: parent
    bar: root.bar
    active: root.conflictCount > 0
    text: root.activeModdedGames > 0
          ? ("\u{F03D7} " + Commons.I18n.formatNumber(root.activeModdedGames))
          : "\u{F03D7}"
    tooltipText: root.safeText(
      root.activeModdedGames > 0
        ? strings.tn("tooltip_active", root.activeModdedGames)
            .arg(Commons.I18n.formatNumber(root.activeModdedGames))
            .arg(Commons.I18n.formatNumber(root.enabledMods))
        : strings.t("tooltip_idle")
    )
    onPressed: function(mouseButton) {
      if (mouseButton === Qt.RightButton) {
        root.openModboxApp()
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
    contentHeight: popup.fittedContentHeight(cardColumn.implicitHeight)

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
            onClicked: root.openModboxApp()
          }
        }
      }

      Text {
        visible: root.statusLine !== ""
        width: parent.width
        textFormat: Text.PlainText
        text: root.statusLine
        color: Commons.Color.muted
        font.family: Style.font.family
        font.pixelSize: Style.font.caption
        wrapMode: Text.Wrap
      }

      Text {
        visible: root.gameItems.length === 0 && !root.loading
        width: parent.width
        textFormat: Text.PlainText
        text: strings.t("empty")
        color: Commons.Color.muted
        font.family: Style.font.family
        font.pixelSize: Style.font.body
        wrapMode: Text.Wrap
      }

      Repeater {
        model: root.gameItems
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
                text: String(modelData.title || "")
                color: Commons.Color.popups.text
                font.family: Style.font.family
                font.pixelSize: Style.font.body
                font.bold: true
                width: parent.width - loaderText.implicitWidth - Style.space(6)
                elide: Text.ElideRight
              }

              Text {
                id: loaderText
                textFormat: Text.PlainText
                text: String(modelData.loaderType || "")
                color: Commons.Color.muted
                font.family: Style.font.family
                font.pixelSize: Style.font.caption
              }
            }

            Flow {
              width: parent.width
              spacing: Style.space(4)

              Repeater {
                model: Array.isArray(modelData.profiles) ? modelData.profiles : ["Vanilla", "Default"]
                delegate: Rectangle {
                  required property string modelData
                  readonly property bool isDeployed: modelData === String(gameCard.modelData.deployedProfile || "")
                  readonly property bool isActive: modelData === String(gameCard.modelData.activeProfile || "")
                  implicitWidth: profLabel.implicitWidth + Style.space(12)
                  implicitHeight: profLabel.implicitHeight + Style.space(4)
                  radius: Style.cornerRadius
                  color: isDeployed ? Commons.Color.accent : (isActive ? Qt.rgba(1, 1, 1, 0.14) : Qt.rgba(1, 1, 1, 0.06))

                  Text {
                    id: profLabel
                    anchors.centerIn: parent
                    textFormat: Text.PlainText
                    text: modelData
                    color: isDeployed ? Commons.Color.background : Commons.Color.popups.text
                    font.family: Style.font.family
                    font.pixelSize: Style.font.caption
                    font.bold: isDeployed || isActive
                  }

                  MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.switchAndDeploy(gameCard.modelData.id, modelData)
                  }
                }
              }
            }
          }
        }
      }
    }
  }
}
