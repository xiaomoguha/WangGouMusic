#include "listentimereporter.h"
#include "ApiClient.h"
#include "SongInfo.h"
#include "playlistmanager.h"
#include "usermanager.h"

#include <QDateTime>
#include <QDebug>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QSettings>
#include <QStringList>
#include <QUrlQuery>

namespace
{
const char *const kApiRoot        = "https://api.special520.com";
constexpr qint64 kMinEventMs      = 5 * 1000;   // 一首歌听满 5 秒才发 start/end 播放事件
constexpr qint64 kDirectSyncMinMs = 60 * 1000;   // 直接同步一次至少 60 秒
constexpr qint64 kMinIntervalMs   = 2000;        // 两次上报至少间隔 2 秒（播放事件接口有频控）
constexpr qint64 kRetryDelayMs    = 60 * 1000;   // 失败后至少 60 秒再试
constexpr int    kMaxSyncFailures = 3;           // 增量同步连续被拒这么多次，就当这个账号不支持
constexpr int    kTimeoutMs       = 15000;
constexpr int    kExitWaitMs      = 3000;        // 退出时等 end 发出去的时间上限
constexpr qint64 kOpenSaveMs      = 10 * 1000;   // 正在听的这首，每隔这么久把进度记一次到本地
constexpr qint64 kCompleteTailMs  = 5 * 1000;    // 离歌曲末尾不到这么久时被切走（一起听服务器切歌、本地慢几秒），也算完整播放
constexpr qint64 kRecoverMaxAgeMs = 24 * 3600 * 1000; // 上次没结束的播放过了这么久就不再补发
// 酷狗的「登录状态与平台不一致」错误码：标准版登录的账号不能走概念版的增量同步
constexpr int    kErrPlatformMismatch = 20018;

qint64 nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

// JSON 里的数字有时是数值有时是字符串
double jsonDouble(const QJsonValue &value, bool *ok)
{
    if (ok)
        *ok = true;
    if (value.isDouble())
        return value.toDouble();
    if (value.isString())
        return value.toString().trimmed().toDouble(ok);
    if (ok)
        *ok = false;
    return 0.0;
}

bool jsonBool(const QJsonValue &value)
{
    if (value.isBool())
        return value.toBool();
    if (value.isDouble())
        return value.toDouble() != 0.0;
    const QString text = value.toString().trimmed().toLower();
    return text == QLatin1String("true") || text == QLatin1String("1");
}

// /user/grade/info 的响应（查询、上报两种模式同形）：status == 1 且 data 里有 d_sec（服务器累计听歌秒数）
double gradeSeconds(const QJsonObject &root, bool *ok)
{
    bool         statusOk = false;
    const double status   = jsonDouble(root.value("status"), &statusOk);
    const double dSec     = jsonDouble(root.value("data").toObject().value("d_sec"), ok);
    *ok = *ok && statusOk && status == 1.0;
    return dSec;
}

// 顶层 error_code / errcode（数值或字符串）是不是指定的那个
bool hasErrorCode(const QJsonObject &root, int code)
{
    for (const char *key : {"error_code", "errcode"})
    {
        bool          ok    = false;
        const double  value = jsonDouble(root.value(QLatin1String(key)), &ok);
        if (ok && value == double(code))
            return true;
    }
    return false;
}

// 把响应里的状态和错误说明拼成一行，方便看日志
QString describe(const QJsonObject &root)
{
    QStringList parts;
    for (const char *key : {"status", "error_code", "errcode", "msg", "message"})
    {
        const QJsonValue value = root.value(QLatin1String(key));
        if (value.isUndefined() || value.isNull())
            continue;
        parts << QStringLiteral("%1=%2").arg(QLatin1String(key), value.toVariant().toString());
    }
    return parts.join(QLatin1Char(' '));
}
} // namespace

ListenTimeReporter::ListenTimeReporter(PlaylistManager *pm, UserManager *um, QObject *parent)
    : QObject(parent), m_pm(pm), m_um(um)
{
    m_timer.setInterval(1000);
    connect(&m_timer, &QTimer::timeout, this, &ListenTimeReporter::onTick);
    m_pumpTimer.setSingleShot(true);
    connect(&m_pumpTimer, &QTimer::timeout, this, &ListenTimeReporter::pump);

    // 状态一变就结算：暂停/切歌的那一瞬不会多算或少算到下一拍
    connect(m_pm, &PlaylistManager::isPausedChanged, this, &ListenTimeReporter::refreshCounting);
    connect(m_pm, &PlaylistManager::climaxPreviewChanged, this, &ListenTimeReporter::refreshCounting);
    connect(
        m_pm, &PlaylistManager::currentSongChanged, this,
        [this]()
        {
            refreshCounting();
            // mixsongid 常常是异步才补上的：会话开始时没有、现在有了，就补发 start
            if (m_session && m_session->mxid.isEmpty() && m_session->hash == m_pm->currentSongHash())
            {
                m_session->mxid = SongInfo::cachedMxid(m_session->hash);
                if (!m_session->mxid.isEmpty())
                {
                    saveOpenSession(); // 本地记录里现在能写上是哪首歌了
                    m_queuedStart = true;
                    pump();
                }
            }
        }
    );
    // 自然播完：先结算再按「完整播放」结束会话
    connect(m_pm, &PlaylistManager::playbackFinished, this, [this]() {
        settle();
        endSession(true);
    });
    connect(m_um, &UserManager::loginStatusChanged, this, &ListenTimeReporter::refreshCounting);

    m_timer.start();
}

void ListenTimeReporter::flush()
{
    m_timer.stop();
    m_pumpTimer.stop();
    m_exiting = true;
    settle();
    endSession(false);

    if (m_report || m_busy)
    {
        // 正常退出：先把这首的 end 发出去再走。aboutToQuit 发出时主事件循环已经停了，
        // 在这里临时跑一个事件循环等请求回来，最多等 kExitWaitMs。
        // 等超时后：已经发出去的请求多半已记账，下次启动不补发；还没来得及发的，本地记录还在，下次启动补发。
        QEventLoop   loop;
        const auto tryFinish = [this, &loop]() {
            if (m_busy)
                return;
            if (m_report)
                pump(); // 上一条发完了，接着发这条
            if (!m_busy)
                loop.quit(); // 发完了，或者现在发不出去（留到下次启动补发）
        };
        connect(this, &ListenTimeReporter::idle, &loop, tryFinish);
        QTimer::singleShot(kExitWaitMs, &loop, &QEventLoop::quit);
        tryFinish();
        if (m_busy)
            loop.exec();
        if (m_busy)
            qDebug().noquote() << "[ListenTime] 退出时 end 还没发完，不再等（请求已经发出去了，下次启动不补发）";
    }
    savePending();
}

// ── 计时 ──

bool ListenTimeReporter::isPlayingNow() const
{
    // isPaused() 在高潮试听期间返回 false，所以试听要单独排除
    return m_um->isLoggedIn() && !m_pm->isPaused() && !m_pm->climaxPreviewing()
           && !m_pm->currentSongHash().isEmpty();
}

void ListenTimeReporter::onTick()
{
    ensurePendingUser();
    refreshCounting();
    // 正在听的这首定时记一次进度：闪退时最多丢这么久
    if (m_counting && nowMs() - m_lastOpenSave >= kOpenSaveMs)
        saveOpenSession();
    // 记下本地播放位置：一起听是服务器切歌，切过来时播放器的进度已经被重置，只能靠提前采样判断是否其实已经听到末尾
    if (m_counting && m_session)
    {
        m_session->lastPosMs = m_pm->playerPosition();
        m_session->lastDurMs = m_pm->playerDuration();
    }
    pump();
}

void ListenTimeReporter::refreshCounting()
{
    if (!isPlayingNow())
    {
        if (m_counting)
            settle();
        // 退出登录/被踢：没发出去的播放事件作废，未同步的时长留在原账号名下
        if (!m_um->isLoggedIn())
        {
            m_session.reset();
            m_report.reset();
            m_queuedStart = false;
            clearOpenSession();
        }
        return;
    }

    const QString hash = m_pm->currentSongHash();
    if (m_session && m_session->hash == hash)
    {
        // 同一首歌（暂停后继续、切音质重载）：接着用原来的会话
        if (!m_counting)
            startCounting();
        return;
    }

    // 换歌了：上一首按「中断播放」结束
    if (m_counting)
        settle();
    if (m_session)
        endSession(false);
    beginSession(hash);
    startCounting();
}

void ListenTimeReporter::startCounting()
{
    if (m_elapsed.isValid())
        m_elapsed.restart();
    else
        m_elapsed.start();
    m_counting = true;
}

// 把「上次结算到现在」这一段算进未同步时长和当前会话
void ListenTimeReporter::settle()
{
    if (!m_counting)
        return;
    m_counting = false;
    ensurePendingUser();
    const qint64 ms = m_elapsed.isValid() ? m_elapsed.elapsed() : 0;
    if (ms <= 0)
        return;
    if (m_session)
        m_session->playedMs += ms;
    saveOpenSession();
    // 不支持增量同步的账号，累计时长由酷狗按播放事件自己统计，本地不用记
    if (m_syncMode == SyncMode::Unsupported)
        return;
    m_pendingMs += ms;
    savePending();
}

void ListenTimeReporter::beginSession(const QString &hash)
{
    Session session;
    session.hash = hash;
    session.mxid = m_pm->currentSongMxid();
    if (session.mxid.isEmpty())
        session.mxid = SongInfo::cachedMxid(hash);
    m_session = session;

    if (!session.mxid.isEmpty())
    {
        m_queuedStart = true;
        pump();
        return;
    }
    resolveMxid(hash);
}

void ListenTimeReporter::resolveMxid(const QString &hash)
{
    // hash → mixsongid：/privilege/lite 的 data[] 每项 {hash, album_audio_id}
    ApiClient::instance().getJson(
        QStringLiteral("%1/privilege/lite?hash=%2").arg(QString::fromLatin1(kApiRoot), hash),
        [this, hash](QJsonObject root)
        {
            if (!m_session || m_session->hash != hash || !m_session->mxid.isEmpty())
                return;
            const QJsonArray data = root.value("data").toArray();
            for (const QJsonValue &value : data)
            {
                const QJsonObject item = value.toObject();
                if (SongInfo::mxidFromJson(item).isEmpty())
                    continue;
                SongInfo::rememberMxidFromJson(item, hash);
                break;
            }
            m_session->mxid = SongInfo::cachedMxid(hash);
            if (!m_session->mxid.isEmpty())
            {
                saveOpenSession(); // 本地记录里现在能写上是哪首歌了
                m_queuedStart = true;
                pump();
            }
        },
        nullptr
    );
}

void ListenTimeReporter::endSession(bool naturalEnd)
{
    if (!m_session)
        return;
    const Session session = *m_session;
    m_session.reset();
    m_queuedStart = false;

    if (session.playedMs < kMinEventMs || session.mxid.isEmpty() || !m_um->isLoggedIn())
    {
        // 听得太短、没有 mixsongid 或已退出登录：不发播放事件
        clearOpenSession();
        if (session.playedMs > 0)
        {
            QString line = QStringLiteral("[ListenTime] 这首听了 %1 秒，不发播放事件").arg(session.playedMs / 1000);
            if (m_syncMode != SyncMode::Unsupported)
                line += QStringLiteral("，时长留待直接同步");
            qDebug().noquote() << line;
        }
        return;
    }

    PendingReport report;
    report.mxid       = session.mxid;
    report.durationMs = session.playedMs;
    report.unsyncedMs = session.playedMs - session.syncedMs;
    // 本地播到了末尾，或者被切走时离末尾已经不到 kCompleteTailMs：都算完整播放
    const bool heardToEnd = session.lastDurMs > 0 && session.lastDurMs - session.lastPosMs <= kCompleteTailMs;
    report.state      = (naturalEnd || heardToEnd) ? QStringLiteral("完整播放") : QStringLiteral("中断播放");
    if (!naturalEnd && heardToEnd)
        qDebug().noquote() << QStringLiteral("[ListenTime] 切歌时离末尾只剩 %1 毫秒，按完整播放上报")
                                  .arg(session.lastDurMs - session.lastPosMs);
    m_report          = report;
    pump();
}

// ── 上报 ──

// 派发队列：先处理等着同步的已结束会话，再补积压的时长，最后发当前这首歌的 start
void ListenTimeReporter::pump()
{
    if (m_busy || !m_um->isLoggedIn())
        return;

    const qint64 now = nowMs();
    if (now < m_nextRequestAt)
    {
        if (!m_pumpTimer.isActive())
            m_pumpTimer.start(int(m_nextRequestAt - now));
        return;
    }

    if (m_report)
    {
        startSync();
        return;
    }

    // 当前这首歌开始之前积压的时长满 60 秒就直接同步。只在酷狗已经接受过增量的账号上做：
    // 还没试过的账号先靠 end 事件确认它支不支持，免得白报（标准版账号还会返回 20018，
    // 那是酷狗的「登录平台不一致」，但会被当成被踢下线处理）。正在播的歌自己的时长不在这里报：
    // 有 mixsongid 的留给它的 end 事件，没有的等它播完再补
    const qint64 sessionUnsynced = m_session ? (m_session->playedMs - m_session->syncedMs) : 0;
    if (m_syncMode == SyncMode::Supported && m_pendingMs - sessionUnsynced >= kDirectSyncMinMs)
    {
        startSync();
        return;
    }

    if (m_queuedStart)
    {
        m_queuedStart = false;
        sendStart();
    }
}

void ListenTimeReporter::sendStart()
{
    if (!m_session || m_session->mxid.isEmpty())
        return;
    const QString mxid = m_session->mxid;
    m_busy             = true;
    ApiClient::instance().postJson(
        apiUrl("/user/listen/report", {{"event", QStringLiteral("start")}, {"mixsongid", mxid}}), QJsonObject(),
        [this, mxid](QJsonObject root)
        {
            const QJsonObject data = root.value("data").toObject();
            // 不带同步参数时返回的是 CSCC 原始响应（状态在 body 里）；带了则是 {report, grade, ...}
            const QJsonObject report = data.contains(QStringLiteral("report")) ? data.value("report").toObject() : root;
            const QJsonObject body   = report.contains(QStringLiteral("body")) ? report.value("body").toObject() : report;
            m_nextRequestAt = nowMs() + kMinIntervalMs;
            qDebug().noquote() << "[ListenTime] start 已上报，mixsongid =" << mxid << "，响应：" << describe(body);
            requestDone();
        },
        [this, mxid](QString error, int status)
        {
            m_nextRequestAt = nowMs() + kMinIntervalMs;
            qDebug().noquote() << "[ListenTime] start 上报失败（不重试），mixsongid =" << mxid << "，" << error
                               << "，http" << status;
            requestDone();
        },
        kTimeoutMs
    );
}

void ListenTimeReporter::startSync()
{
    if (m_report)
    {
        // 有刚播完的歌：走它的 end 事件
        const PendingReport report = *m_report;
        m_report.reset();
        // 退出时不做等级同步（要先多查一次累计时长），只把播放事件发出去；没同步的时长留给下次启动
        if (m_syncMode == SyncMode::Unsupported || m_exiting)
        {
            sendListenReport(report, false, 0.0);
            return;
        }
        // 支持同步的账号：先查服务器当前累计秒数（d_sec 不能小于它），再在 end 里带上这次新增的秒数
        queryGrade([this, report](double base) { sendListenReport(report, report.unsyncedMs / 1000 > 0, base); });
        return;
    }

    // 没有刚播完的歌：把当前这首歌开始之前积压的时长直接同步掉，它自己的留给 end 事件或等它播完
    queryGrade([this](double base) {
        const qint64 sessionUnsynced = m_session ? (m_session->playedMs - m_session->syncedMs) : 0;
        const int    diffSec         = int((m_pendingMs - sessionUnsynced) / 1000);
        if (diffSec > 0)
        {
            sendDirectSync(base, diffSec);
            return;
        }
        // 没有需要报的，只当刷新了一次累计时长
        m_nextRequestAt = nowMs() + kMinIntervalMs;
        m_um->publishGradeInfo(m_lastGradeData.toVariantMap());
        requestDone();
    });
}

// 查一次服务器当前的累计听歌秒数，成功后把 d_sec 交给 next
void ListenTimeReporter::queryGrade(std::function<void(double)> next)
{
    m_busy = true;
    ApiClient::instance().postJson(
        apiUrl("/user/grade/info", {}), QJsonObject(),
        [this, next](QJsonObject root)
        {
            bool          ok   = false;
            const double base = gradeSeconds(root, &ok);
            if (!ok)
            {
                failSync(QStringLiteral("查询累计听歌时长失败：") + describe(root));
                return;
            }
            m_lastGradeData = root.value("data").toObject();
            next(base);
        },
        [this](QString error, int) { failSync(QStringLiteral("查询累计听歌时长失败：") + error); },
        kTimeoutMs
    );
}

// 发 end 播放事件。withSync 为真时带上等级同步参数：d_sec = 服务器当前累计秒数，diff_sec = 这次新增的秒数
void ListenTimeReporter::sendListenReport(const PendingReport &report, bool withSync, double baseSec)
{
    const int                     diffSec = int(report.unsyncedMs / 1000);
    QList<QPair<QString, QString>> params{
        {"event", QStringLiteral("end")},
        {"mixsongid", report.mxid},
        {"duration", QString::number(report.durationMs)},
        {"state", report.state},
    };
    if (withSync)
    {
        params << QPair<QString, QString>("d_sec", QString::number(qint64(baseSec)))
               << QPair<QString, QString>("diff_sec", QString::number(diffSec));
    }

    m_busy = true;
    // end 一发出去就清掉本地记录：这次请求不管成没成功都不再补发（超时的请求也可能已经记账）
    clearOpenSession();
    ApiClient::instance().postJson(
        apiUrl("/user/listen/report", params), QJsonObject(),
        [this, report, withSync, diffSec](QJsonObject root)
        {
            const QJsonObject data = root.value("data").toObject();
            // 不带同步参数时返回的是 CSCC 原始响应（状态在顶层）；带了则是 {report, grade, playback_accepted, grade_synced}
            const QJsonObject event = data.contains(QStringLiteral("report")) ? data.value("report").toObject() : root;
            const QJsonObject body  = event.contains(QStringLiteral("body")) ? event.value("body").toObject() : event;
            bool         statusOk   = false;
            const double status     = jsonDouble(body.value("status"), &statusOk);
            const bool   accepted   = withSync ? jsonBool(data.value("playback_accepted")) : (statusOk && status == 1.0);
            const QString line      = QStringLiteral("[ListenTime] end 已上报：%1 秒，播放事件%2，%3")
                                     .arg(report.durationMs / 1000)
                                     .arg(accepted ? QStringLiteral("已接受") : QStringLiteral("未接受"))
                                     .arg(describe(body))
                                      + (report.recovered ? QStringLiteral("（上次没正常结束的那首）") : QString());
            if (!withSync)
            {
                qDebug().noquote() << line;
                m_nextRequestAt = nowMs() + kMinIntervalMs;
                requestDone();
                return;
            }

            const QJsonObject grade  = data.value("grade").toObject();
            if (jsonBool(data.value("grade_synced")))
            {
                m_syncMode     = SyncMode::Supported;
                m_syncFailures = 0;
                qDebug().noquote() << line;
                finishSync(true, qint64(diffSec) * 1000, grade.value("data").toObject());
                return;
            }
            onSyncRejected(line, QStringLiteral("酷狗没有接受这次时长同步：") + describe(grade.isEmpty() ? root : grade),
                           grade.isEmpty() ? root : grade);
        },
        [this, withSync, diffSec](QString error, int status)
        {
            if (!withSync)
            {
                qDebug().noquote() << "[ListenTime] end 上报请求失败（不重试），" << error << "，http" << status;
                m_nextRequestAt = nowMs() + kMinIntervalMs;
                requestDone();
                return;
            }
            // 请求没拿到结果（超时/断网）：其实可能已经记账，这部分不再补报，免得重复
            qDebug().noquote() << "[ListenTime] end 上报请求失败，本次" << diffSec << "秒不补报：" << error << "，http"
                               << status;
            finishSync(false, qint64(diffSec) * 1000, QJsonObject());
        },
        kTimeoutMs
    );
}

// 直接走 /user/grade/info 的上报模式：d_sec = 服务器当前累计，diff_sec = 这次新增
void ListenTimeReporter::sendDirectSync(double baseSec, int diffSec)
{
    const qint64 diffMs = qint64(diffSec) * 1000;
    m_busy              = true;
    ApiClient::instance().postJson(
        apiUrl(
            "/user/grade/info",
            {{"d_sec", QString::number(qint64(baseSec))}, {"diff_sec", QString::number(diffSec)}}
        ),
        QJsonObject(),
        [this, diffSec, diffMs](QJsonObject root)
        {
            bool ok = false;
            gradeSeconds(root, &ok);
            if (ok)
            {
                m_syncMode     = SyncMode::Supported;
                m_syncFailures = 0;
                finishSync(true, diffMs, root.value("data").toObject());
            }
            else
            {
                onSyncRejected(QString(), QStringLiteral("酷狗没有接受这次时长同步：") + describe(root), root);
            }
        },
        [this, diffSec, diffMs](QString error, int status)
        {
            qDebug().noquote() << "[ListenTime] 同步请求失败，本次" << diffSec << "秒不补报：" << error << "，http"
                               << status;
            finishSync(false, diffMs, QJsonObject());
        },
        kTimeoutMs
    );
}

// 增量同步被酷狗拒绝了。line 是这次 end 事件自己的结果（没有就传空）
void ListenTimeReporter::onSyncRejected(const QString &line, const QString &reason, const QJsonObject &grade)
{
    if (!line.isEmpty())
        qDebug().noquote() << line;
    if (hasErrorCode(grade, kErrPlatformMismatch))
    {
        setSyncUnsupported(QStringLiteral("标准版登录的账号不能上报增量（酷狗返回 error_code=%1）").arg(kErrPlatformMismatch));
        return;
    }
    if (++m_syncFailures >= kMaxSyncFailures)
    {
        setSyncUnsupported(reason);
        return;
    }
    failSync(reason);
}

void ListenTimeReporter::setSyncUnsupported(const QString &reason)
{
    m_syncMode = SyncMode::Unsupported;
    // 这个账号的累计时长由酷狗按播放事件自己统计，本地不用再记没同步的时长
    m_pendingMs = 0;
    savePending();
    m_nextRequestAt = nowMs() + kMinIntervalMs;
    qDebug().noquote() << "[ListenTime] 之后只上报播放事件，不再直接同步时长：" << reason
                       << "（累计时长由酷狗按真实播放统计，入账有延迟）";
    requestDone();
}

void ListenTimeReporter::finishSync(bool ok, qint64 syncedMs, const QJsonObject &gradeData)
{
    const qint64 pendingBefore = m_pendingMs;
    if (m_session)
    {
        // 先抵扣这次会话之前积压的，剩下的算到当前会话头上（它发 end 事件时就不重复报）
        const qint64 sessionUnsynced = m_session->playedMs - m_session->syncedMs;
        const qint64 leftoverBefore  = pendingBefore - sessionUnsynced;
        m_session->syncedMs += qBound<qint64>(0, syncedMs - leftoverBefore, sessionUnsynced);
    }
    m_pendingMs = qMax<qint64>(0, m_pendingMs - syncedMs);
    savePending();
    m_nextRequestAt = nowMs() + (ok ? kMinIntervalMs : kRetryDelayMs);

    if (ok)
    {
        bool         hasTotal = false;
        const double total    = jsonDouble(gradeData.value("d_sec"), &hasTotal);
        QString      summary  = QStringLiteral("[ListenTime] 已同步 %1 秒").arg(syncedMs / 1000);
        if (hasTotal)
            summary += QStringLiteral("，服务器累计 %1 秒").arg(qint64(total));
        summary += QStringLiteral("，还有 %1 秒没同步").arg(m_pendingMs / 1000);
        qDebug().noquote() << summary;
        if (!gradeData.isEmpty())
            m_um->publishGradeInfo(gradeData.toVariantMap());
    }
    requestDone();
}

void ListenTimeReporter::failSync(const QString &reason)
{
    m_nextRequestAt = nowMs() + kRetryDelayMs;
    qDebug().noquote() << "[ListenTime]" << reason << "（时长留着，60 秒后再试）";
    requestDone();
}

// ── 未同步时长的本地记录 ──

void ListenTimeReporter::ensurePendingUser()
{
    if (!m_um->isLoggedIn())
        return;
    const QString user = m_um->userid();
    if (user == m_pendingUser)
        return;
    savePending();  // 换账号了：先把原账号的落盘
    m_pendingUser = user;
    loadPending();
    recoverOpenSession();
}

void ListenTimeReporter::loadPending()
{
    QSettings settings(QStringLiteral("WangGouMusic"), QStringLiteral("ListenTime"));
    m_pendingMs = settings.value(QStringLiteral("pendingMs/") + m_pendingUser, 0).toLongLong();
    if (m_pendingMs > 0)
        qDebug().noquote() << "[ListenTime] 上次还有" << m_pendingMs / 1000 << "秒没同步，稍后补报";
}

void ListenTimeReporter::savePending() const
{
    if (m_pendingUser.isEmpty())
        return;
    QSettings settings(QStringLiteral("WangGouMusic"), QStringLiteral("ListenTime"));
    settings.setValue(QStringLiteral("pendingMs/") + m_pendingUser, m_pendingMs);
}

void ListenTimeReporter::requestDone()
{
    m_busy = false;
    // 先通知再派发：退出流程在等这个信号，它可能还要接着发下一条
    emit idle();
    pump();
}

// ── 当前会话的本地记录 ──
// 记下「正在听哪首、听了多久」。会话正常结束（end 发出去了，或者按规则不发）时清掉；
// 闪退、被结束进程、关机时记录会留下来，下次启动看到它就知道上次那首没有 end，按「中断播放」补发。

void ListenTimeReporter::saveOpenSession()
{
    if (!m_session || !m_um->isLoggedIn())
        return;
    qint64 playedMs = m_session->playedMs;
    if (m_counting && m_elapsed.isValid())
        playedMs += m_elapsed.elapsed();
    // 听不满 kMinEventMs 本来就不发播放事件，不用记
    if (playedMs < kMinEventMs)
        return;

    const QString user = m_um->userid();
    QSettings settings(QStringLiteral("WangGouMusic"), QStringLiteral("ListenTime"));
    settings.setValue(
        QStringLiteral("open/") + user,
        QStringLiteral("%1|%2|%3").arg(m_session->mxid, QString::number(playedMs), QString::number(nowMs()))
    );
    m_openUser     = user;
    m_lastOpenSave = nowMs();
}

void ListenTimeReporter::clearOpenSession()
{
    // 退出登录时 UserManager 的 userid 已经清空，所以用自己记下的那个账号
    const QString user = !m_openUser.isEmpty() ? m_openUser : m_um->userid();
    if (user.isEmpty())
        return;
    QSettings settings(QStringLiteral("WangGouMusic"), QStringLiteral("ListenTime"));
    settings.remove(QStringLiteral("open/") + user);
    m_openUser.clear();
}

void ListenTimeReporter::recoverOpenSession()
{
    if (m_report)
        return; // 前面还有没发完的，下一拍再看
    QSettings settings(QStringLiteral("WangGouMusic"), QStringLiteral("ListenTime"));
    const QString     key   = QStringLiteral("open/") + m_pendingUser;
    const QStringList parts = settings.value(key).toString().split(QLatin1Char('|'));
    if (parts.size() != 3)
        return;

    bool okMs = false;
    bool okAt = false;
    const qint64 playedMs = parts[1].toLongLong(&okMs);
    const qint64 savedAt  = parts[2].toLongLong(&okAt);
    const qint64 age      = okAt ? nowMs() - savedAt : -1;
    // 听得太短、不知道是哪首、记录已经太旧：按规则不发，直接丢掉
    if (!okMs || !okAt || parts[0].isEmpty() || playedMs < kMinEventMs || age < 0 || age > kRecoverMaxAgeMs)
    {
        settings.remove(key);
        if (okMs && playedMs >= kMinEventMs && !parts[0].isEmpty())
            qDebug().noquote() << "[ListenTime] 上次有" << playedMs / 1000
                               << "秒没报，但已经过了太久，不再补发";
        return;
    }

    PendingReport report;
    report.mxid       = parts[0];
    report.durationMs = playedMs;
    report.unsyncedMs = playedMs;
    report.state      = QStringLiteral("中断播放");
    report.recovered  = true;
    m_report          = report;
    m_pendingMs += playedMs;
    savePending();
    // 记录变成了待发的 end，而 end 发出去的那一刻会清掉它
    m_openUser = m_pendingUser;
    qDebug().noquote() << "[ListenTime] 上次没有正常结束播放：有" << playedMs / 1000
                       << "秒没报，现在补发 end";
    pump();
}

// 参数放在 URL 里（和 UserManager::postForm 一样，body 为空）；nocache + timestamp 绕开服务端 60 秒缓存
QString ListenTimeReporter::apiUrl(
    const QString &path, const QList<QPair<QString, QString>> &params
) const
{
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("nocache"), QStringLiteral("1"));
    query.addQueryItem(QStringLiteral("timestamp"), QString::number(nowMs()));
    query.addQueryItem(QStringLiteral("token"), m_um->token());
    query.addQueryItem(QStringLiteral("userid"), m_um->userid());
    for (const QPair<QString, QString> &param : params)
        query.addQueryItem(param.first, param.second);

    QString url = QString::fromLatin1(kApiRoot) + path + QLatin1Char('?');
    url += query.toString(QUrl::FullyEncoded);
    return url;
}
