import QtQuick
import QtQuick.Window

// Windows 无边框模式
Item {
    id: chrome
    required property Window window
    // Windows 呈现使用原生 QWindow
    property var nativeWindow: null
    readonly property var chromeWindow: {
        if (Qt.platform.os === "windows" && nativeWindow !== null) {
            return nativeWindow;
        }
        return window;
    }
    property bool dark: false
    readonly property color ink: dark ? "#ebebeb" : "#141613"
    readonly property bool maximized: chromeWindow.visibility === Window.Maximized
    readonly property bool fullscreen: chromeWindow.visibility === Window.FullScreen
    property bool showScreenButton: false
    anchors.fill: parent
    signal minimizeRequested
    signal exitFullscreenRequested
    signal dragFullscreenRequested
    signal nextScreenRequested

    function toggleMaximized() {
        if (fullscreen) {
            exitFullscreenRequested();
        } else if (maximized) {
            chromeWindow.showNormal();
        } else {
            chromeWindow.showMaximized();
        }
    }

    Item {
        id: titleBar
        objectName: "windowTitleBar"
        width: parent.width
        height: 32

        HoverHandler {
            id: titleHover
            enabled: chrome.fullscreen
        }
        MouseArea {
            width: parent.width - windowButtons.width
            height: parent.height
            // 全屏时没有原生 HTCAPTION，先接住按下事件，避免拖动标题栏同时操作下方的页面。
            acceptedButtons: chrome.fullscreen ? Qt.LeftButton : Qt.NoButton
            TapHandler {
                acceptedButtons: Qt.LeftButton
                onDoubleTapped: chrome.toggleMaximized()
            }
            DragHandler {
                target: null
                acceptedButtons: Qt.LeftButton
                onActiveChanged: {
                    if (active && chrome.fullscreen) {
                        chrome.dragFullscreenRequested();
                    } else if (active) {
                        chrome.chromeWindow.startSystemMove();
                    }
                }
            }
        }
        Row {
            id: windowButtons
            anchors.right: parent.right
            height: parent.height
            // 竖屏顶部留有安全区，常驻退出入口。横屏全屏时移到顶部再显示。
            visible: !chrome.fullscreen || chrome.width < chrome.height || titleHover.hovered
            Repeater {
                model: ["nextScreen", "minimize", "maximize", "close", "exitFullscreen"]
                delegate: Rectangle {
                    id: button
                    required property string modelData
                    readonly property bool closing: modelData === "close"
                    readonly property bool nextScreen: modelData === "nextScreen"
                    readonly property bool exitFullscreen: modelData === "exitFullscreen"
                    readonly property string label: {
                        if (nextScreen) {
                            return "移到下一台显示器";
                        }
                        if (exitFullscreen) {
                            return "退出全屏";
                        }
                        if (closing) {
                            return "关闭";
                        }
                        if (modelData === "minimize") {
                            return "最小化";
                        }
                        return chrome.maximized ? "还原" : "最大化";
                    }
                    readonly property color glyph: {
                        if (!buttonMouse.containsMouse) {
                            return chrome.ink;
                        }
                        return closing ? "#a25f55" : "#777b60";
                    }
                    objectName: "windowButton_" + modelData
                    visible: nextScreen ? chrome.showScreenButton : exitFullscreen === chrome.fullscreen
                    width: exitFullscreen ? 88 : 44
                    height: titleBar.height
                    color: chrome.fullscreen ? (chrome.dark ? "#df202420" : "#dff0efe5") : "transparent"
                    Accessible.role: Accessible.Button
                    Accessible.name: label
                    Accessible.onPressAction: activate()

                    function activate() {
                        if (nextScreen) {
                            chrome.nextScreenRequested();
                        } else if (exitFullscreen) {
                            chrome.exitFullscreenRequested();
                        } else if (modelData === "minimize") {
                            chrome.minimizeRequested();
                        } else if (modelData === "maximize") {
                            chrome.toggleMaximized();
                        } else {
                            chrome.chromeWindow.close();
                        }
                    }

                    Text {
                        anchors.centerIn: parent
                        visible: button.nextScreen || button.exitFullscreen
                        text: button.nextScreen ? "换屏" : button.label
                        color: button.glyph
                        font.pixelSize: 13
                    }
                    // 图标由细线构成，避免依赖系统符号字体和不同 Windows 版本的字形。
                    Rectangle {
                        anchors.centerIn: parent
                        width: 10
                        height: 1
                        color: button.glyph
                        visible: button.modelData === "minimize"
                    }
                    Rectangle {
                        x: 19
                        y: 10
                        width: 9
                        height: 9
                        color: "transparent"
                        border.color: button.glyph
                        visible: button.modelData === "maximize" && chrome.maximized
                    }
                    Rectangle {
                        x: chrome.maximized ? 16 : 17
                        y: chrome.maximized ? 13 : 11
                        width: 10
                        height: 10
                        color: button.color
                        border.color: button.glyph
                        visible: button.modelData === "maximize"
                    }
                    Repeater {
                        model: [-45, 45]
                        delegate: Rectangle {
                            required property int modelData
                            anchors.centerIn: parent
                            width: 13
                            height: 1
                            rotation: modelData
                            color: button.glyph
                            visible: button.closing
                        }
                    }
                    MouseArea {
                        id: buttonMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        onClicked: button.activate()
                    }
                }
            }
        }
    }

    Repeater {
        model: [Qt.TopEdge | Qt.LeftEdge, Qt.TopEdge, Qt.TopEdge | Qt.RightEdge, Qt.LeftEdge, Qt.RightEdge, Qt.BottomEdge | Qt.LeftEdge, Qt.BottomEdge, Qt.BottomEdge | Qt.RightEdge]
        delegate: MouseArea {
            required property int modelData
            readonly property bool leftEdge: (modelData & Qt.LeftEdge) !== 0
            readonly property bool rightEdge: (modelData & Qt.RightEdge) !== 0
            readonly property bool topEdge: (modelData & Qt.TopEdge) !== 0
            readonly property bool bottomEdge: (modelData & Qt.BottomEdge) !== 0
            readonly property bool corner: (leftEdge || rightEdge) && (topEdge || bottomEdge)
            enabled: !chrome.maximized && !chrome.fullscreen
            x: {
                if (leftEdge) {
                    return 0;
                }
                return rightEdge ? chrome.width - 5 : 5;
            }
            y: {
                if (topEdge) {
                    return 0;
                }
                return bottomEdge ? chrome.height - 5 : 5;
            }
            width: leftEdge || rightEdge ? 5 : chrome.width - 10
            height: topEdge || bottomEdge ? 5 : chrome.height - 10
            cursorShape: {
                if (corner) {
                    return leftEdge === topEdge ? Qt.SizeFDiagCursor : Qt.SizeBDiagCursor;
                }
                return leftEdge || rightEdge ? Qt.SizeHorCursor : Qt.SizeVerCursor;
            }
            onPressed: chrome.chromeWindow.startSystemResize(modelData)
        }
    }
}
