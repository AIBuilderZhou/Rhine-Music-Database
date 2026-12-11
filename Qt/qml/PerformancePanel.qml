import QtQuick

Item {
    id: panel
    anchors.fill: parent
    property bool expanded: false
    property bool dark: false
    property real bottomInset: 12
    readonly property int inset: 12
    readonly property color surface: dark ? "#131c18" : "#f1f0e7"
    readonly property color ink: dark ? "#f1f0e7" : "#222a25"
    readonly property color secondaryInk: dark ? "#adb9ae" : "#525d53"
    readonly property color rule: dark ? "#536359" : "#aaafa1"
    readonly property color controlRule: dark ? "#68786c" : "#828878"
    readonly property color accent: dark ? "#d5a348" : "#805600"
    readonly property rect cardBounds: card.visible ? Qt.rect(card.x, card.y, card.width, card.height) : Qt.rect(0, 0, 0, 0)

    onExpandedChanged: profiler.detailsEnabled = expanded
    Component.onCompleted: profiler.detailsEnabled = expanded

    component DetailText: Text {
        width: parent.width
        color: panel.ink
        font.family: rhineFontFamily
        font.pixelSize: 12
        lineHeight: 1.35
        wrapMode: Text.Wrap
        textFormat: Text.PlainText
    }

    component ActionButton: Rectangle {
        id: button
        required property string label
        signal activated()

        property bool recording: false
        height: 44
        color: actionMouse.pressed || button.recording ? panel.accent : "transparent"
        border.color: panel.controlRule
        opacity: enabled ? 1 : 0.45

        Text {
            anchors.centerIn: parent
            text: button.label
            color: button.recording || actionMouse.pressed ? panel.surface : panel.ink
            font.family: rhineFontFamily
            font.pixelSize: 12
        }
        Accessible.role: Accessible.Button
        Accessible.name: label
        Accessible.onPressAction: activated()

        MouseArea {
            id: actionMouse
            anchors.fill: parent
            cursorShape: Qt.PointingHandCursor
            onClicked: button.activated()
        }
    }

    Rectangle {
        id: card
        objectName: "performanceCard"
        visible: profiler.visible
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.margins: panel.inset
        width: Math.min(panel.expanded ? 366 : 112, Math.max(0, panel.width - 2 * panel.inset))
        height: content.height + 2 * panel.inset
        color: panel.surface
        border.color: panel.rule

        Rectangle {
            x: 0
            width: panel.expanded ? 3 : 2
            height: panel.expanded ? content.y + header.height + content.spacing : card.height
            color: panel.accent
        }

        // 吸收卡片内未被控件处理的点击和滚轮。
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            onWheel: function (wheel) {
                wheel.accepted = true;
            }
        }

        Column {
            id: content
            x: panel.inset
            y: panel.inset
            width: parent.width - 2 * panel.inset
            spacing: 9

            Item {
                id: header
                width: parent.width
                height: 24
                Accessible.role: Accessible.Button
                Accessible.name: panel.expanded ? "收起性能面板" : "展开性能面板"
                Accessible.onPressAction: panel.expanded = !panel.expanded

                Text {
                    objectName: "performanceHeadline"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    horizontalAlignment: panel.expanded ? Text.AlignLeft : Text.AlignHCenter
                    text: profiler.headline
                    color: panel.ink
                    font.family: rhineFontFamily
                    font.pixelSize: panel.expanded ? 23 : 18
                    font.weight: Font.DemiBold
                    font.features: {"tnum": 1}
                }
                Text {
                    visible: panel.expanded
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    text: "−"
                    color: panel.accent
                    font.pixelSize: 22
                }
                MouseArea {
                    anchors.fill: parent
                    anchors.margins: -panel.inset
                    // 展开后保留标题和详情之间的间隙，滚动从详情区开始。
                    anchors.bottomMargin: panel.expanded ? 0 : -panel.inset
                    cursorShape: Qt.PointingHandCursor
                    onClicked: panel.expanded = !panel.expanded
                }
            }

            Flickable {
                objectName: "performanceDetails"
                visible: panel.expanded
                width: parent.width
                height: Math.min(diagnostics.height,
                                 Math.max(0, panel.height - 3 * panel.inset - panel.bottomInset
                                          - header.height - actions.height - 2 * content.spacing))
                contentWidth: width
                contentHeight: diagnostics.height
                clip: true
                boundsBehavior: Flickable.StopAtBounds

                Column {
                    id: diagnostics
                    width: parent.width
                    spacing: 9

                    Rectangle {
                        width: parent.width
                        height: 1
                        color: panel.rule
                    }
                    Column {
                        width: parent.width

                        Repeater {
                            model: panel.expanded ? [
                                ["渲染后端", profiler.renderDetails.backend],
                                ["GPU", profiler.renderDetails.gpu],
                                ["渲染分辨率", profiler.renderDetails.renderSize],
                                ["输出分辨率", profiler.renderDetails.outputSize],
                                ["插帧", profiler.renderDetails.interpolation]
                            ] : []

                            delegate: Item {
                                id: metric
                                required property var modelData
                                width: parent.width
                                height: Math.max(label.implicitHeight, value.implicitHeight) + 8

                                DetailText {
                                    id: label
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: 86
                                    text: metric.modelData[0]
                                    color: panel.secondaryInk
                                }
                                DetailText {
                                    id: value
                                    anchors.left: label.right
                                    anchors.right: parent.right
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: metric.modelData[1] || "—"
                                    font.features: {"tnum": 1}
                                }
                            }
                        }
                    }
                    Rectangle {
                        width: parent.width
                        height: 1
                        color: panel.rule
                    }
                    DetailText {
                        objectName: "performanceTransitionDetails"
                        visible: text.length > 0
                        text: panel.expanded ? profiler.transitionDetails : ""
                        color: panel.accent
                    }
                    DetailText {
                        text: panel.expanded ? profiler.details : ""
                    }
                    DetailText {
                        visible: text.length > 0
                        text: panel.expanded && profiler.sharesReports ? profiler.status : ""
                    }
                }
            }

            Row {
                id: actions
                visible: panel.expanded
                width: parent.width
                spacing: 6

                ActionButton {
                    objectName: "performanceRecordButton"
                    width: Math.max(0, parent.width - reportAction.width - closeAction.width - parent.spacing * 2)
                    label: profiler.recordingAction
                    recording: profiler.recording
                    onActivated: profiler.toggleRecording()
                }
                ActionButton {
                    id: reportAction
                    width: 82
                    label: profiler.sharesReports ? "分享报告" : "诊断目录"
                    enabled: !profiler.sharesReports || profiler.reportShareEnabled
                    onActivated: {
                        if (profiler.sharesReports) {
                            profiler.shareReport();
                        } else {
                            profiler.openReportFolder();
                        }
                    }
                }
                ActionButton {
                    id: closeAction
                    width: 50
                    label: "关闭"
                    onActivated: profiler.toggleVisible()
                }
            }
        }
    }
}
