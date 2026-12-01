#include "taskbarlyrics.h"

#include "lyricparser.h"
#include "lyricsconfigmanager.h"
#include "playlistmanager.h"

#include <QColor>
#include <QTimer>
#include <QVariantList>

#ifdef Q_OS_WIN
#include <algorithm>
#endif

namespace
{
// 已唱歌词的兜底颜色 = 主题色（同 AppTheme.accent）。设置了跟封面取色但封面还没取出来时先用它
constexpr const char *kDefaultSungColor = "#FF6B6B";

constexpr int kMinTaskbarFont = 10;
constexpr int kMaxTaskbarFont = 22;
constexpr int kStatusIntervalMs = 1500;
}

TaskbarLyrics::TaskbarLyrics(PlaylistManager *pm, LyricsConfigManager *config, QObject *parent)
    : QObject(parent), m_pm(pm), m_config(config)
{
    if (!m_pm || !m_config)
    {
        m_pm     = nullptr;
        m_config = nullptr;
        return;
    }
    connect(m_pm, &PlaylistManager::currlyricChanged, this, &TaskbarLyrics::pushLine);
    connect(m_pm, &PlaylistManager::isPausedChanged, this, &TaskbarLyrics::pushLine);
    connect(m_pm, &PlaylistManager::dominantColorChanged, this, &TaskbarLyrics::onCoverColorChanged);
    connect(m_config, &LyricsConfigManager::configChanged, this, &TaskbarLyrics::applyConfig);
#ifdef Q_OS_WIN
    m_statusTimer = new QTimer(this);
    m_statusTimer->setInterval(kStatusIntervalMs);
    connect(m_statusTimer, &QTimer::timeout, this, &TaskbarLyrics::checkStatus);
#endif
    applyConfig();
}

TaskbarLyrics::~TaskbarLyrics()
{
#ifdef Q_OS_WIN
    // 先停线程再放手：线程退出前窗口还挂在任务栏上
    m_worker.reset();
#endif
    if (m_pm)
        m_pm->setTaskbarLyricsActive(false);
}

bool TaskbarLyrics::isSupported() const
{
#ifdef Q_OS_WIN
    return true;
#else
    return false;
#endif
}

bool TaskbarLyrics::isAvailable() const
{
    return isSupported() && !m_unsupported;
}

void TaskbarLyrics::setUnsupported(bool bad)
{
    if (m_unsupported == bad)
        return;
    m_unsupported = bad;
    if (bad && m_pm)
        m_pm->setTaskbarLyricsActive(false); // 显示不了就别让逐字进度白跑 60Hz
    emit availabilityChanged();
}

void TaskbarLyrics::applyConfig()
{
#ifdef Q_OS_WIN
    if (!m_pm || !m_config)
        return;
    if (!m_config->taskbarEnabled())
    {
        m_worker.reset();
        m_statusTimer->stop();
        setUnsupported(false); // 下次打开重新判断
        m_pm->setTaskbarLyricsActive(false);
        return;
    }
    if (!m_worker)
    {
        m_worker = std::make_unique<TaskbarLyricsWorker>();
        m_statusTimer->start();
        setUnsupported(false);
    }

    applyStyle();
    m_worker->setEnabled(true);
    m_forceLine = true; // 工作线程可能刚建好，得把当前这一行重新推一次
    pushLine();
#else
    if (m_pm)
        m_pm->setTaskbarLyricsActive(false);
#endif
}

void TaskbarLyrics::applyStyle()
{
#ifdef Q_OS_WIN
    if (!m_worker || !m_pm || !m_config)
        return;

    TaskbarLyricsStyle style;
    style.fontPx = std::min(kMaxTaskbarFont, std::max(kMinTaskbarFont, m_config->taskbarFontSize()));
    style.align  = std::min(2, std::max(0, m_config->taskbarAlign()));
    // 已唱部分的颜色：设置里填了自定义颜色就用它，否则跟当前歌曲的封面取色（同播放详情页）
    QColor sung(m_config->taskbarColor());
    if (!sung.isValid())
        sung = QColor(m_pm->dominantColor());
    if (!sung.isValid())
        sung = QColor(QLatin1String(kDefaultSungColor));
    // 任务栏底色是深的：封面取出来的颜色太暗就看不清，往亮里提一点
    if (sung.lightnessF() < 0.45)
        sung = sung.lighter(qBound(100, qRound(100.0 * 0.5 / qMax<qreal>(sung.lightnessF(), 0.05)), 600));
    // 0x00BBGGRR
    style.sung = static_cast<unsigned long>((sung.red() << 16) | (sung.green() << 8) | sung.blue());
    m_worker->setStyle(style);
#endif
}

void TaskbarLyrics::onCoverColorChanged()
{
#ifdef Q_OS_WIN
    if (m_config && m_config->taskbarColor().isEmpty())
        applyStyle(); // 只有「跟封面取色」时才跟着换
#endif
}

void TaskbarLyrics::checkStatus()
{
#ifdef Q_OS_WIN
    if (m_worker)
        setUnsupported(m_worker->isUnsupported());
#endif
}

void TaskbarLyrics::pushLine()
{
#ifdef Q_OS_WIN
    if (!m_worker || !m_pm)
        return;
    const QString line = m_pm->getcurrlyric();
    const bool hasLine = !line.isEmpty() && line != QStringLiteral("暂无歌词");

    if (hasLine && (m_forceLine || line != m_lastLine))
    {
        m_forceLine = false;
        m_lastLine  = line;
        // 高亮单位 = 歌词解析器给的每个「字」（中文一个字、英文一个单词），拼起来就是整行。
        // 记下每个单位在行里的起始位置，渲染时按这个位置切「已唱 / 未唱」
        QString text;
        const QVariantList chars = m_pm->lyricCharsget();
        std::vector<unsigned int> starts;
        starts.reserve(chars.size() + 1);
        for (const QVariant &v : chars)
        {
            starts.push_back(static_cast<unsigned int>(text.size()));
            text += v.value<LyricChar>().text;
        }
        if (starts.empty())
        {
            // 没有逐字信息：整行当一个单位，按第一个字的进度整行刷过去
            text = line;
            starts.push_back(0);
        }
        starts.push_back(static_cast<unsigned int>(text.size()));
        m_worker->setLine(text.toStdWString(), starts);
    }
    else if (!hasLine && m_hasLine)
    {
        m_lastLine.clear();
        m_worker->setLine(std::wstring(), std::vector<unsigned int>());
    }
    else if (!hasLine)
    {
        m_lastLine.clear();
    }

    m_hasLine = hasLine;
    // 有歌词可显示（并且这个任务栏确实能显示）时，让逐字进度保持 60Hz 刷新
    m_pm->setTaskbarLyricsActive(hasLine && !m_unsupported);
    m_worker->setProgress(m_pm->lyricCharIndexget(), m_pm->lyricCharProgressget());
    m_worker->setPlaying(hasLine && !m_pm->isPaused());
#else
    return;
#endif
}
