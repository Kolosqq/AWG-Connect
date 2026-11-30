import QtQuick
import QtQuick.Layouts

import "../Controls2"
import "../Config"

SheetType {
    id: root
    objectName: "popularAppsDrawer"

    expandedHeight: choices.implicitHeight + 48 + PageController.safeAreaBottomMargin

    ColumnLayout {
        id: choices
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.margins: 16

        SectionHeaderType {
            Layout.fillWidth: true
            headerText: qsTr("Popular applications")
        }

        ListItemType {
            Layout.fillWidth: true
            enabled: !ConnectionController.isConnectionInProgress
            text: qsTr("ChatGPT and Codex")
            subtitle: qsTr("If ChatGPT was already open when you enabled this option, restart it if needed.")
            onClicked: preset.togglePreset(!preset.checked)

            SwitchType {
                id: preset
                objectName: "chatGptCodexPreset"
                Accessible.name: qsTr("Send ChatGPT and Codex through VPN")
                checked: AppSplitTunnelingController.chatGptCodexPresetEnabled
                onToggled: {
                    const requested = checked
                    checked = Qt.binding(function() { return AppSplitTunnelingController.chatGptCodexPresetEnabled })
                    togglePreset(requested)
                }

                function togglePreset(requested) {
                    const previous = AppSplitTunnelingController.chatGptCodexPresetEnabled
                    root.close()
                    Dialogs.applySplitTunnelingChange(
                        function() { return AppSplitTunnelingController.setChatGptCodexPresetEnabled(requested) },
                        "", "",
                        function() { AppSplitTunnelingController.setChatGptCodexPresetEnabled(previous) })
                }
            }
        }
    }
}
