import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// A question or a small form. When the action doesn't work, it stays open with what was typed
// and says why.
Dialog {
    id: dialog
    default property alias fields: column.data
    property string body: ""
    property string acceptText: qsTr("OK")
    property bool canAccept: true
    // Takes something away, so Enter doesn't say yes by itself.
    property bool dangerous: false
    property Item firstFocus: dangerous ? cancelButton : acceptButton
    // Returns false when it didn't work; the status message then has the reason.
    property var action: function() { return true }
    property bool failed: false

    function submit() {
        if (!canAccept)
            return
        failed = action() === false
        if (!failed)
            accept()
    }

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(440, (parent ? parent.width : 440) - 32)
    height: Math.min(implicitHeight, (parent ? parent.height : 600) - 24)
    padding: 20
    topPadding: 12
    modal: true
    Material.roundedScale: theme.radius
    onAboutToShow: failed = false
    onOpened: firstFocus.forceActiveFocus(Qt.TabFocusReason) // So that a button shows it has the keys

    background: Rectangle {
        color: theme.background
        border.color: theme.outline
        radius: theme.radius
    }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }

    header: Item {
        implicitHeight: titleLabel.implicitHeight + 20
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        Label {
            id: titleLabel
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.leftMargin: 20
            anchors.rightMargin: 20
            horizontalAlignment: Text.AlignLeft
            text: dialog.title
            textFormat: Text.PlainText
            font.pixelSize: 18
            font.bold: true
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
        }
    }

    contentItem: Flickable {
        implicitHeight: column.implicitHeight
        contentWidth: width
        contentHeight: column.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            id: column
            width: parent.width
            spacing: 10

            Label {
                Layout.fillWidth: true
                visible: dialog.body !== ""
                horizontalAlignment: Text.AlignLeft
                text: dialog.body
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: theme.secondaryText
            }
        }
    }

    footer: ColumnLayout {
        spacing: 10
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        Label {
            objectName: "dialogError"
            Layout.fillWidth: true
            Layout.leftMargin: 20
            Layout.rightMargin: 20
            visible: dialog.failed
            horizontalAlignment: Text.AlignLeft
            text: backend.statusMessage
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            maximumLineCount: 5
            elide: Text.ElideRight
            color: theme.readable(theme.colors.red, theme.background)
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 20
            Layout.rightMargin: 20
            Layout.bottomMargin: 16
            spacing: 8
            Item { Layout.fillWidth: true }
            AccentButton {
                id: cancelButton
                objectName: "dialogCancel"
                flat: true
                text: qsTr("Cancel")
                onClicked: dialog.reject()
            }
            AccentButton {
                id: acceptButton
                objectName: "dialogAccept"
                highlighted: true
                enabled: dialog.canAccept
                text: dialog.acceptText
                onClicked: dialog.submit()
            }
        }
    }
}
