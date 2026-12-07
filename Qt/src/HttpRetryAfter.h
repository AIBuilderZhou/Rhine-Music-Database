#pragma once
#include <QDateTime>
#include <QNetworkReply>
#include <algorithm>
#include <limits>

/** Retry-After 可以是秒数或 GMT 日期，只保留播放器需要的等待时间。 */
inline int httpRetryAfterMs(const QNetworkReply &reply) {
    const auto value = reply.rawHeader("Retry-After").trimmed();
    if (value.isEmpty()) {
        return 0;
    }
    constexpr qint64 MaxMs = std::numeric_limits<int>::max();
    bool secondsValid = false;
    const auto seconds = value.toLongLong(&secondsValid);
    if (secondsValid) {
        return int(std::clamp<qint64>(seconds, 0, MaxMs / 1000) * 1000);
    }
    auto date = QString::fromLatin1(value);
    if (date.endsWith(QStringLiteral(" GMT"))) {
        date.chop(3);
        date += QStringLiteral("+0000");
    }
    const auto retryAt = QDateTime::fromString(date, Qt::RFC2822Date);
    return int(std::clamp<qint64>(QDateTime::currentDateTimeUtc().msecsTo(retryAt), 0, MaxMs));
}
