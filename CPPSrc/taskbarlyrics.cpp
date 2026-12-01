#include "taskbarlyrics.h"

#include "lyricparser.h"
#include "lyricsconfigmanager.h"
#include "playlistmanager.h"
#include "WebSocketClient.h"

#include <QColor>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QMetaObject>
#include <QScreen>
#include <QTimer>
#include <QVariantList>
#include <QVector>

#ifdef Q_OS_WIN
#include <algorithm>
#include <cstring>
#endif

namespace
{
// 已唱歌词的兜底颜色 = 主题色（同 AppTheme.accent）。设置了跟封面取色但封面还没取出来时先用它
constexpr const char *kDefaultSungColor = "#FF6B6B";

constexpr int kMinTaskbarFont = 10;
constexpr int kMaxTaskbarFont = 22;
constexpr int kStatusIntervalMs = 1500;

#ifdef Q_OS_WIN
// 歌词最左边的应用图标：从资源里读出来，做成「显示时多少像素、图就是多少像素」的预乘 BGRA，只做一次。
// 注意 QImageReader 读 .ico 默认只拿第一张（这里是 16×16 的那张），再 setScaledSize 只是把它放大，是糊的；
// 所以要自己挑一张够大的，再用 Qt 缩到目标像素尺寸（显示时不再缩放）。
struct LogoPixels
{
    std::vector<unsigned char> bgra;
    int w = 0;
    int h = 0;
};

const LogoPixels &appLogo()
{
    static const LogoPixels logo = [] {
        LogoPixels out;
        // 任务栏歌词贴在主屏的任务栏上：图标按主屏的缩放比例定像素尺寸，一个图像素对一个屏幕像素
        qreal ratio = 1.0;
        if (QScreen *screen = QGuiApplication::primaryScreen())
            ratio = screen->devicePixelRatio();
        const int px = qBound(8, qRound(kTaskbarLogoDip * ratio), 256);

        QImage img;
        QImageReader reader(QStringLiteral(":/image/wyymusic.ico"));
        if (reader.canRead())
        {
            // .ico 里从 16 到 256 有好几档：挑「不小于 2 倍目标尺寸」里最小的那一张；没有这么大的就挑最大的
            const int count = reader.imageCount();
            QVector<QSize> sizes;
            for (int i = 0; i < count; ++i)
            {
                reader.jumpToImage(i);
                sizes.push_back(reader.size());
            }
            const auto narrower = [&sizes](int a, int b) { return sizes[a].width() < sizes[b].width(); };
            int best = -1;
            for (int i = 0; i < count; ++i)
                if (sizes[i].width() >= px * 2 && (best < 0 || narrower(i, best)))
                    best = i;
            if (best < 0)
                for (int i = 0; i < count; ++i)
                    if (sizes[i].width() >= px && (best < 0 || narrower(i, best)))
                        best = i;
            if (best < 0)
                for (int i = 0; i < count; ++i)
                    if (best < 0 || narrower(best, i))
                        best = i;
            if (best >= 0)
            {
                reader.jumpToImage(best);
                img = reader.read();
            }
        }
        if (img.isNull())
            img = QImage(QStringLiteral(":/image/wyyicon.png"));
        if (img.isNull())
            return out;
        img = img.scaled(px, px, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                  .convertToFormat(QImage::Format_ARGB32_Premultiplied);
        out.w = img.width();
        out.h = img.height();
        out.bgra.resize(static_cast<size_t>(out.w) * out.h * 4);
        for (int y = 0; y < out.h; ++y)
            std::memcpy(out.bgra.data() + static_cast<size_t>(y) * out.w * 4, img.constScanLine(y), static_cast<size_t>(out.w) * 4);
        return out;
    }();
    return logo;
}
#endif
}

TaskbarLyrics::TaskbarLyrics(PlaylistManager *pm, LyricsConfigManager *config, WebSocketClient *ws, QObject *parent)
    : QObject(parent), m_pm(pm), m_config(config), m_ws(ws)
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
    connect(m_pm, &PlaylistManager::playlist_typeChanged, this, &TaskbarLyrics::onModeChanged);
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
        setupWorker();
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

// 下面三个函数只在 Windows 上有声明（头文件里在 Q_OS_WIN 里），定义也要包起来，否则 macOS 编译不过
#ifdef Q_OS_WIN
void TaskbarLyrics::setupWorker()
{
    if (!m_worker)
        return;
    m_worker->setCommandHandler([this](TaskbarLyricsCommand cmd) {
        // 这是在工作线程里被调用的：播放器只能在主线程碰，转回主线程再执行
        QMetaObject::invokeMethod(this, [this, cmd]() { runCommand(cmd); }, Qt::QueuedConnection);
    });
    const LogoPixels &logo = appLogo();
    if (logo.w > 0 && logo.h > 0)
        m_worker->setLogo(logo.bgra.data(), logo.w, logo.h);
    // 刚建好的线程还不知道现在是什么模式
    m_worker->setPrevEnabled(m_pm && m_pm->property("type").toInt() != 1);
}

void TaskbarLyrics::onModeChanged()
{
    // 和底栏一致：一起听（type == 1）没有上一曲
    if (m_worker && m_pm)
        m_worker->setPrevEnabled(m_pm->property("type").toInt() != 1);
}

void TaskbarLyrics::runCommand(TaskbarLyricsCommand cmd)
{
    if (!m_pm)
        return;
    // 和底栏的三个按钮保持一致：一起听没有上一曲；一起听的下一曲发给房间；播放暂停只影响本机
    const bool together = m_pm->property("type").toInt() == 1; // PlaylistManager::TOGETHER
    switch (cmd)
    {
    case TaskbarLyricsCommand::Previous:
        if (together)
            return;
        m_pm->playPrevious();
        break;
    case TaskbarLyricsCommand::TogglePlayPause:
        if (together && m_pm->property("currentIndex").toInt() < 0)
            return;
        m_pm->playstop();
        break;
    case TaskbarLyricsCommand::Next:
        if (together)
        {
            if (m_ws)
                m_ws->playNextTogether();
        }
        else
        {
            m_pm->playNext();
        }
        break;
    }
}
#endif // Q_OS_WIN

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
    // 播放暂停按钮画的是「暂停」还是「播放」，只看播放器本身，和有没有歌词无关
    m_worker->setPaused(m_pm->isPaused());
#else
    return;
#endif
}
