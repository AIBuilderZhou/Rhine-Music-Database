#include "NativeHud.h"
#include "PlatformFeatures.h"
#include <algorithm>

bool NativeHud::shortcutSettingsVisible() const {
    return modal == "settings" && (m_shortcutSettingsOpen || !m_shortcutSettingsMotion.finished());
}

void NativeHud::paintShortcutSettings(double stageWidth) {
    hits = {};
    const auto area =
        desktopSettingsOpen() ? modalBounds(stageWidth) : QRectF(0, 0, stageWidth, desktopPlayerTop());
    const double width = std::clamp(area.width() - 72., 680., 1100.);
    const auto &actions = GlobalShortcuts::actions();
    const auto actionCount = std::count_if(actions.begin(), actions.end(), [this](const auto &action) {
        return action.local == m_archiveShortcutSettings;
    });
    constexpr double top = 104.;
    constexpr double rowHeight = 62.;
    const double rowsTop = top + (m_archiveShortcutSettings ? 0 : 58);
    const double footer = rowsTop + actionCount * rowHeight + 12;
    const double height = footer + 70.;
    const double unit = std::min({1., (area.width() - 32.) / width, (area.height() - 32.) / height});
    if (unit <= 0.) {
        m_shortcutSettingsBounds = {};
        return;
    }
    const auto origin = area.center() - QPointF(width * unit, height * unit) / 2.;
    m_shortcutSettingsBounds = QRectF(origin, QSizeF(width * unit, height * unit));
    const double opacity = m_shortcutSettingsMotion.opacity;
    if (opacity <= 0.) {
        return;
    }
    save();
    alpha(opacity);
    fill(area.x(), area.y(), area.width(), area.height(), {0, 0, 0, dark ? .38 : .23});
    translate(origin.x(), origin.y());
    scale(unit, unit);

    constexpr double left = 38.;
    const double right = width - left;
    const auto line = dark ? QJsonArray{1, 1, 1, 0.18} : QJsonArray{0, 0, 0, 0.18};
    const auto soft = dark ? QJsonArray{1, 1, 1, 0.05} : QJsonArray{0, 0, 0, 0.04};
    const auto muted = dark ? QJsonArray{1, 1, 1, 0.55} : QJsonArray{0, 0, 0, 0.55};
    const QJsonArray gold = glassAccent({0.835, 0.639, 0.282, 1});
    QJsonArray surface = dark ? QJsonArray{.12, .14, .13, 1} : QJsonArray{.96, .95, .92, 1};
    if (m_responsive.compact() && dark && frame["glassCase"].toBool()) {
        surface = {24. / 255., 33. / 255., 50. / 255., 1};
    }
    fill(0, 0, width, height, surface);
    fill(0, 0, width, 2, gold);
    const auto title =
        m_archiveShortcutSettings ? QStringLiteral("资料库快捷键") : QStringLiteral("全局快捷键");
    limited(title, left, 32, 30, right - left - 116, "demibold");
    button("关闭", right - 88, 25, 88, 46, "shortcuts:close", 16, "demibold");
    fill(left, 83, right - left, 1, line);
    if (!m_archiveShortcutSettings) {
        button(shortcuts->enabled() ? "● 已启用全局快捷键" : "○ 启用全局快捷键", left, top, 250, 42,
               "shortcuts:enabled", 16);
        limited("窗口隐藏到托盘后也可响应；退出应用后释放绑定。", left + 270, top + 9, 16,
                right - left - 270);
    }
    const double keyLeft = left + (right - left) * 0.43;
    const double clearLeft = right - 64;
    int index = 0;
    for (const auto &action : actions) {
        if (action.local != m_archiveShortcutSettings) {
            continue;
        }
        const double row = rowsTop + index * rowHeight;
        const bool recording = shortcuts->recording() == action.id;
        const auto binding = shortcuts->binding(action.id);
        const bool opensDetails = action.id == "archive-play" && archiveEnterOpensDetails();
        const auto actionLabel = opensDetails ? QStringLiteral("打开歌曲详情") : action.label;
        ++index;
        text(QString::number(index).rightJustified(2, '0'), left, row + 16, 11, "regular", 0.04, muted);
        text(actionLabel, left + 30, row + 12, 16, "demibold", 0, ink());
        const auto error = shortcuts->error(action.id);
        if (!error.isEmpty()) {
            text(fit(error, 11, keyLeft - left - 40, "regular"), left + 30, row + 35, 11, "regular", 0, gold);
        }
        fill(keyLeft, row + 2, clearLeft - keyLeft - 10, 44, soft);
        fill(keyLeft, row + 2, 3, 44, recording ? gold : line);
        const auto label = recording           ? QStringLiteral("请按下快捷键…")
                           : binding.isEmpty() ? QStringLiteral("未设置 · 点击录入")
                                               : binding;
        text(fit(label, 16, clearLeft - keyLeft - 36, "regular"), keyLeft + 14, row + 15, 16, "regular", 0,
             recording ? gold : ink());
        hit(keyLeft, row + 2, clearLeft - keyLeft - 10, 44, "shortcuts:record:" + action.id,
            actionLabel + "快捷键");
        button("清除", clearLeft, row + 2, 64, 44, "shortcuts:clear:" + action.id, 13);
        fill(left, row + 55, right - left, 1, line);
    }
    button("恢复默认绑定", left, footer, 190, 42, "shortcuts:reset", 14);
    const auto message = shortcuts->message().isEmpty()
                             ? QStringLiteral("点击按键框录入；Esc 取消，Backspace / Delete 清除。")
                             : shortcuts->message();
    text(fit(message, 16, right - left - 210, "regular"), left + 210, footer + 11, 16, "regular", 0,
         shortcuts->message().isEmpty() ? muted : gold);
    restore();

    if (!m_shortcutSettingsOpen) {
        hits = {};
        return;
    }
    for (qsizetype i = 0; i < hits.size(); ++i) {
        auto entry = hits.at(i).toObject();
        entry["x"] = origin.x() + entry["x"].toDouble() * unit;
        entry["y"] = origin.y() + entry["y"].toDouble() * unit;
        entry["width"] = entry["width"].toDouble() * unit;
        entry["height"] = entry["height"].toDouble() * unit;
        entry["fixed"] = true;
        hits.replace(i, entry);
    }
}

void NativeHud::applyShortcutAction(const QString &value) {
    if (!shortcuts) {
        return;
    }
    const auto rest = value.mid(QStringLiteral("shortcuts:").size());
    if ((rest == "open" && PlatformFeatures::GlobalShortcuts) ||
        (rest == "archive" && PlatformFeatures::DesktopWindowControls)) {
        if (modal != "settings" || closing) {
            openModal("settings");
        }
        const bool opening = !m_shortcutSettingsOpen;
        m_archiveShortcutSettings = rest == "archive";
        m_shortcutSettingsOpen = true;
        if (opening) {
            m_shortcutSettingsMotion.set(true, lastTime, reduced, .22, .18);
            playSurfaceSound(true);
        }
    } else if (rest == "close") {
        closeShortcutSettings();
    } else if (!m_shortcutSettingsOpen) {
        return;
    } else if (rest == "enabled" && !m_archiveShortcutSettings) {
        shortcuts->setEnabled(!shortcuts->enabled());
    } else if (rest == "reset") {
        shortcuts->restoreDefaults(m_archiveShortcutSettings);
    } else if (rest.startsWith("record:")) {
        shortcuts->beginRecording(rest.mid(7));
    } else if (rest.startsWith("clear:")) {
        shortcuts->cancelRecording();
        shortcuts->setBinding(rest.mid(6), {});
    }
}

void NativeHud::closeShortcutSettings() {
    if (!m_shortcutSettingsOpen) {
        return;
    }
    m_shortcutSettingsOpen = false;
    shortcuts->cancelRecording();
    m_shortcutSettingsMotion.set(false, lastTime, reduced, .22, .18);
    playSurfaceSound(false);
}
