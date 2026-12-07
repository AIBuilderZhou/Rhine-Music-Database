#pragma once

class QWindow;

/** 无窗口的测试控制器只保留辅助身份，不占据 Dock 或参与被测的调度组。 */
void configureTestControllerAsAccessory();

/** 配置 macOS 主窗口为标准无边框透明顶栏 */
void configureMacImmersiveWindow(QWindow *window);

/** 同步 macOS 主窗口外观与当前明暗主题 */
void updateMacWindowAppearance(QWindow *window, bool dark);
