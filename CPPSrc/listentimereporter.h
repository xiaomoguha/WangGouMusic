#ifndef LISTENTIMEREPORTER_H
#define LISTENTIMEREPORTER_H

#include <QElapsedTimer>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPair>
#include <QString>
#include <QTimer>

#include <functional>
#include <optional>

class PlaylistManager;
class UserManager;

// 听歌时长上报：把真实播放的时长同步到酷狗账号的「累计听歌时长」（听歌等级）。
//
// 每首歌一个播放会话：开始播放报 start，切歌或播完报 end（duration = 实际播放毫秒，暂停不计），
// 与正版客户端、MoeKoe Music 的做法一致。「完整播放」= 本地播放器播到了末尾，或者被切走时离末尾已经不到 5 秒
// （一起听是服务器切歌，本地进度允许落后房间 3 秒，不这么判的话整首听完也全是「中断播放」）。另外酷狗的账号分两种：
//   - 概念版（lite）登录的账号：累计时长靠客户端上报增量，所以 end 里顺带带上
//     d_sec（服务器当前累计秒数，先查一次）和 diff_sec（本次新增秒数）；
//   - 标准版登录的账号：增量上报不记账（酷狗返回 20018），累计时长由酷狗根据播放事件自己统计，有延迟。
// 客户端分不清账号是哪一种，所以第一次报 end 时都带上增量：酷狗不接受就记为「不支持」，之后只发播放事件。
// 支持增量同步的账号，发不了播放事件的时长（没有 mixsongid、听得太短）直接调 /user/grade/info 的上报模式补同步。
// 只统计真实播放：本地与一起听的整首播放计入；高潮试听、个人FM 30 秒片段、暂停和缓冲不计。
// 请求串行且至少间隔 2 秒；失败不马上重试；未同步的毫秒数按账号存本地，下次启动接着补。
// 正常退出时先把当前这首的 end 发出去再走；闪退、被结束进程、关机时发不了的，下次启动按「中断播放」补发。
class ListenTimeReporter : public QObject
{
    Q_OBJECT
public:
    ListenTimeReporter(PlaylistManager *pm, UserManager *um, QObject *parent = nullptr);

    // 退出前调用：结算当前歌曲，尽量把这首的 end 播放事件发出去再返回（最多等 3 秒），
    // 并把没同步的时长落盘
    void flush();

Q_SIGNALS:
    // 一个请求（或一串请求）处理完了，没有请求在途
    void idle();

private:
    struct Session
    {
        QString hash;
        QString mxid;       // 空 = 还不知道 mixsongid，发不了播放事件
        qint64  playedMs  = 0;   // 本会话真实播放的毫秒数
        qint64  syncedMs  = 0;   // 其中已经通过直接同步报掉的部分
        qint64  lastPosMs = 0;   // 最近一次采样的播放位置 / 总时长：被切走时判断是不是其实已经听到末尾
        qint64  lastDurMs = 0;
    };
    // 已经播完、等着发 end 事件并同步时长的会话
    struct PendingReport
    {
        QString mxid;
        qint64  durationMs  = 0;
        qint64  unsyncedMs  = 0;
        QString state;
        bool    recovered   = false; // 上次没正常结束的那首，启动时补发的
    };

    // ── 计时 ──
    void onTick();
    void refreshCounting();
    void startCounting();
    void settle();
    bool isPlayingNow() const;
    void beginSession(const QString &hash);
    void endSession(bool naturalEnd);
    void resolveMxid(const QString &hash);

    // ── 上报（串行，一次只有一个请求在途）──
    void pump();
    void sendStart();
    void startSync();
    void queryGrade(std::function<void(double)> next);
    void sendListenReport(const PendingReport &report, bool withSync, double baseSec);
    void sendDirectSync(double baseSec, int diffSec);
    void onSyncRejected(const QString &line, const QString &reason, const QJsonObject &grade);
    void setSyncUnsupported(const QString &reason);
    void finishSync(bool ok, qint64 syncedMs, const QJsonObject &gradeData);
    void failSync(const QString &reason);
    void requestDone(); // 请求结束：解除「请求在途」，通知等着的退出流程，再接着派发

    // ── 当前会话的本地记录（按账号）：闪退后下次启动补发 end 用 ──
    void saveOpenSession();
    void clearOpenSession();
    void recoverOpenSession();

    // ── 未同步时长的本地记录（按账号）──
    void ensurePendingUser();
    void loadPending();
    void savePending() const;

    QString apiUrl(const QString &path, const QList<QPair<QString, QString>> &params) const;

    // 这个账号能不能直接上报累计时长的增量（每次启动重新判断）
    enum class SyncMode
    {
        Unknown,     // 还没试过
        Supported,   // 酷狗接受过增量
        Unsupported, // 酷狗不认：只发播放事件
    };

    PlaylistManager *m_pm = nullptr;
    UserManager     *m_um = nullptr;
    QTimer           m_timer;        // 1 秒一拍：结算播放时间 + 检查有没有要发的请求
    QTimer           m_pumpTimer;    // 到了允许发请求的时间再派发一次
    QElapsedTimer    m_elapsed;      // 距上次结算过去了多久（只在播放中计时）
    bool             m_counting = false;

    std::optional<Session>       m_session;
    std::optional<PendingReport> m_report;

    qint64  m_pendingMs     = 0;  // 还没同步的真实播放毫秒数，属于 m_pendingUser
    QString m_pendingUser;
    bool    m_busy         = false;  // 有请求在途
    bool    m_queuedStart  = false;  // 当前这首歌的 start 还没发出去
    bool    m_exiting      = false;  // 正在退出：只发播放事件，不做等级同步
    qint64  m_nextRequestAt = 0;     // 下一次允许发请求的时间戳

    QString m_openUser;                    // 当前会话记录存在哪个账号名下
    qint64  m_lastOpenSave = 0;            // 当前会话记录上次落盘的时间
    SyncMode    m_syncMode     = SyncMode::Unknown;
    int         m_syncFailures = 0;                // 增量同步连续被拒的次数（网络失败不算）
    QJsonObject m_lastGradeData;                   // 最近一次查到的听歌等级信息，同步成功后刷新界面用
};

#endif // LISTENTIMEREPORTER_H
