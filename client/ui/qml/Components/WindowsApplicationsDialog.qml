pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import Style 1.0

import "../Controls2"
import "../Controls2/TextTypes"
import "../Config"

Popup {
    id: root
    objectName: "windowsApplicationsDialog"

    property var applications: []
    property var saved: []
    property var selection: []
    readonly property bool changed: saved.length !== selection.length || saved.some(family => !selection.includes(family))

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(460, parent ? parent.width - 32 : 460)
    height: Math.min(560, parent ? parent.height - 48 : 560)
    padding: 16
    modal: true
    focus: true

    onAboutToShow: {
        search.clear()
        root.saved = Array.from(AppSplitTunnelingController.windowsPackageFamilies())
        root.selection = root.saved.slice()
        root.applications = Array.from(AppSplitTunnelingController.windowsApplications())
    }
    onOpened: search.forceActiveFocus()

    background: Rectangle {
        radius: 16
        color: AmneziaStyle.color.bgSurfaceAlt
        border.color: AmneziaStyle.color.borderSoft
    }

    contentItem: ColumnLayout {
        spacing: 12

        SectionHeaderType {
            Layout.fillWidth: true
            headerText: qsTr("Windows applications")
        }

        SearchFieldType {
            id: search
            Layout.fillWidth: true
            placeholderText: qsTr("Search applications")
        }

        ListViewType {
            id: list
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: {
                const query = search.text.trim().toLowerCase()
                return root.applications.filter(app => app.name.toLowerCase().includes(query))
            }

            delegate: CheckBoxType {
                required property var modelData
                width: list.width
                text: modelData.name
                checked: root.selection.includes(modelData.family)
                onToggled: {
                    const family = modelData.family
                    root.selection = checked ? root.selection.concat(family) : root.selection.filter(item => item !== family)
                }
            }

            BodyTextType {
                anchors.centerIn: parent
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                visible: list.count === 0
                text: search.text.trim() ? qsTr("No matching applications") : qsTr("No packaged Windows applications found")
                color: AmneziaStyle.color.textSecondary
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            ButtonType {
                Layout.fillWidth: true
                text: qsTr("Cancel")
                onClicked: root.close()
            }

            ButtonType {
                Layout.fillWidth: true
                text: qsTr("Save")
                enabled: root.changed && !ConnectionController.isConnectionInProgress
                onClicked: {
                    const previous = root.saved
                    const requested = root.selection
                    root.close()
                    Dialogs.applySplitTunnelingChange(
                        function() { return AppSplitTunnelingController.setWindowsPackageFamilies(requested) },
                        "", "",
                        function() { AppSplitTunnelingController.setWindowsPackageFamilies(previous) })
                }
            }
        }
    }
}
