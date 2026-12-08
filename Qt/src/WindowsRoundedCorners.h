#pragma once

class QWindow;

/** 请求 Windows 11 的 DWM 为无边框窗口绘制圆角；旧版系统忽略该请求。 */
void applyWindowsRoundedCorners(QWindow *window);

/** 切换 DWM 圆角：全屏时必须关掉，否则四角会被裁剪出缺口。 */
void setWindowsRoundedCorners(QWindow *window, bool rounded);
