#include "../src/AppleTransitionPlan.h"
#include "TransitionTestTrack.h"
using TransitionTestTrack::writePulseTrack;

#include <QCoreApplication>
#include <QDebug>
#include <QTemporaryDir>
#include <cmath>
#include <utility>

bool checkAppleTransitionAudio(const QUrl &url);

namespace {

bool check(bool success, const char *message) {
    if (!success) {
        qCritical("%s", message);
    }
    return success;
}
}

int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    const std::atomic_bool cancelled = false;
    QTemporaryDir directory;
    const auto aPath = directory.filePath("a.wav");
    const auto bPath = directory.filePath("b.wav");
    const auto cPath = directory.filePath("c.wav");
    const auto fastPath = directory.filePath("fast.wav");
    if (!check(writePulseTrack(aPath, 120) && writePulseTrack(bPath, 124) && writePulseTrack(cPath, 160) &&
                   writePulseTrack(fastPath, 147),
               "无法写入合成音轨")) {
        return 1;
    }
    const auto aUrl = QUrl::fromLocalFile(aPath);
    const auto fade = AppleTransitionPlan::analyze(aUrl, QUrl::fromLocalFile(cPath), cancelled);
    if (!check(fade.kind == AppleTransitionPlan::Kind::Fade && fade.overlapMs >= 800 &&
                   fade.incomingRate == 1.0,
               "拍速相差过大且有可听首尾时应选择原速叠播")) {
        return 1;
    }
    const auto fastUrl = QUrl::fromLocalFile(fastPath);
    for (const auto &[outgoing, incoming] : {std::pair{aUrl, fastUrl}, std::pair{fastUrl, aUrl}}) {
        const auto plan = AppleTransitionPlan::analyze(outgoing, incoming, cancelled);
        if (!check(plan.kind == AppleTransitionPlan::Kind::Fade &&
                       plan.alignment == AppleTransitionPlan::Alignment::None && plan.overlapMs >= 800 &&
                       plan.incomingRate == 1.0,
                   "120 和 147 BPM 的稳定节拍应在两个方向都使用原速淡化")) {
            return 1;
        }
    }
    const auto slowPath = directory.filePath("75-bpm.wav");
    const auto limitPath = directory.filePath("81-bpm.wav");
    const auto aboveLimitPath = directory.filePath("81.2-bpm.wav");
    if (!check(writePulseTrack(slowPath, 75) && writePulseTrack(limitPath, 81) &&
                   writePulseTrack(aboveLimitPath, 81.2),
               "无法写入 8% 边界测试音轨")) {
        return 1;
    }
    const auto slowUrl = QUrl::fromLocalFile(slowPath);
    const auto limitUrl = QUrl::fromLocalFile(limitPath);
    const auto aboveLimitUrl = QUrl::fromLocalFile(aboveLimitPath);
    for (const bool reverse : {false, true}) {
        const auto atLimit = AppleTransitionPlan::analyze(reverse ? limitUrl : slowUrl,
                                                          reverse ? slowUrl : limitUrl, cancelled);
        const double expectedRate = reverse ? 81.0 / 75 : 75.0 / 81;
        if (!check(atLimit.kind == AppleTransitionPlan::Kind::BeatMatch &&
                       std::abs(atLimit.incomingRate - expectedRate) < 0.002,
                   reverse ? "81 到 75 BPM 应在 8% 边界对拍" : "75 到 81 BPM 应在 8% 边界对拍")) {
            return 1;
        }
        const auto aboveLimit = AppleTransitionPlan::analyze(reverse ? aboveLimitUrl : slowUrl,
                                                             reverse ? slowUrl : aboveLimitUrl, cancelled);
        if (!check(aboveLimit.kind == AppleTransitionPlan::Kind::Fade && aboveLimit.incomingRate == 1.0,
                   reverse ? "81.2 到 75 BPM 超过 8%，应原速淡化" : "75 到 81.2 BPM 超过 8%，应原速淡化")) {
            return 1;
        }
    }
    const auto plan = AppleTransitionPlan::analyze(aUrl, QUrl::fromLocalFile(bPath), cancelled);
    qInfo("mode=%d outgoing=%lldms incoming=%lldms overlap=%lldms rate=%.5f", int(plan.kind), plan.outgoingMs,
          plan.incomingMs, plan.overlapMs, plan.incomingRate);
    if (!check(plan.kind == AppleTransitionPlan::Kind::BeatMatch &&
                   std::abs(plan.incomingRate - 120.0 / 124) < 0.008 && plan.overlapMs >= 3800 &&
                   plan.overlapMs <= 4200,
               "已知拍点未得到正确的保音高对拍方案")) {
        return 1;
    }
    if (!check(checkAppleTransitionAudio(QUrl::fromLocalFile(directory.filePath("continuous-tone.caf"))),
               "预渲染音频出现静音、跳点、移调或回速接缝异常")) {
        return 1;
    }
    return 0;
}
