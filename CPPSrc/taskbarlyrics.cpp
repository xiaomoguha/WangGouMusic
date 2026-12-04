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

#if WGM_TASKBAR_LYRICS
#include <algorithm>
#endif
#ifdef Q_OS_WIN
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
#endif
#if WGM_TASKBAR_LYRICS
    connect(m_pm, &PlaylistManager::playlist_typeChanged, this, &TaskbarLyrics::onModeChanged);
#endif
    applyConfig();
}

TaskbarLyrics::~TaskbarLyrics()
{
#if WGM_TASKBAR_LYRICS
    // Windows 先停线程再放手：线程退出前窗口还挂在任务栏上；macOS 在析构里把状态项从菜单栏移除
    m_backend.reset();
#endif
    if (m_pm)
        m_pm->setTaskbarLyricsActive(false);
}

bool TaskbarLyrics::isSupported() const
{
#if WGM_TASKBAR_LYRICS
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
#if WGM_TASKBAR_LYRICS
    if (!m_pm || !m_config)
        return;
    if (!m_config->taskbarEnabled())
    {
        m_backend.reset();
#ifdef Q_OS_WIN
        m_statusTimer->stop();
#endif
        setUnsupported(false); // 下次打开重新判断
        m_pm->setTaskbarLyricsActive(false);
        return;
    }
    if (!m_backend)
    {
        m_backend = std::make_unique<TaskbarLyricsBackend>();
        setupWorker();
#ifdef Q_OS_WIN
        m_statusTimer->start();
#endif
        setUnsupported(false);
    }

    applyStyle();
    m_backend->setEnabled(true);
    m_forceLine = true; // 后端可能刚建好，得把当前这一行重新推一次
    pushLine();
#else
    if (m_pm)
        m_pm->setTaskbarLyricsActive(false);
#endif
}

void TaskbarLyrics::applyStyle()
{
#if WGM_TASKBAR_LYRICS
    if (!m_backend || !m_pm || !m_config)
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
    // 0x00RRGGBB（Windows 的 ColorOf 和 macOS 的 ColorOfRgb 都按这个解）
    style.sung = static_cast<unsigned long>((sung.red() << 16) | (sung.green() << 8) | sung.blue());
    m_backend->setStyle(style);
#endif
}

void TaskbarLyrics::onCoverColorChanged()
{
#if WGM_TASKBAR_LYRICS
    if (m_config && m_config->taskbarColor().isEmpty())
        applyStyle(); // 只有「跟封面取色」时才跟着换
#endif
}

void TaskbarLyrics::checkStatus()
{
#if WGM_TASKBAR_LYRICS
    if (m_backend)
        setUnsupported(m_backend->isUnsupported());
#endif
}

// 下面三个函数只在有原生实现的平台上有声明（头文件里在 WGM_TASKBAR_LYRICS 里），定义也要包起来，否则其它平台编译不过
#if WGM_TASKBAR_LYRICS
void TaskbarLyrics::setupWorker()
{
    if (!m_backend)
        return;
    m_backend->setCommandHandler([this](TaskbarLyricsCommand cmd) {
        // Windows 上这是在工作线程里被调用的：播放器只能在主线程碰，转回主线程再执行（macOS 本来就在主线程，转一次也无妨）
        QMetaObject::invokeMethod(this, [this, cmd]() { runCommand(cmd); }, Qt::QueuedConnection);
    });
#ifdef Q_OS_WIN
    const LogoPixels &logo = appLogo();
    if (logo.w > 0 && logo.h > 0)
        m_backend->setLogo(logo.bgra.data(), logo.w, logo.h);
#endif
    // 刚建好的后端还不知道现在是什么模式
    m_backend->setPrevEnabled(m_pm && m_pm->property("type").toInt() != 1);
}

void TaskbarLyrics::onModeChanged()
{
    // 和底栏一致：一起听（type == 1）没有上一曲
    if (m_backend && m_pm)
        m_backend->setPrevEnabled(m_pm->property("type").toInt() != 1);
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
#endif // WGM_TASKBAR_LYRICS

void TaskbarLyrics::pushLine()
{
#if WGM_TASKBAR_LYRICS
    if (!m_backend || !m_pm)
        return;
    const QString line = m_pm->getcurrlyric();
    const bool hasLine = !line.isEmpty() && line != QStringLiteral("暂无歌词");

    // Windows 的后端收 wstring（DirectWrite），macOS 收 QString（转 NSString 给 CoreText）；高亮单位的位置两边都是 UTF-16 码元
    const auto pushText = [this](const QString &t, const std::vector<unsigned int> &s) {
#ifdef Q_OS_WIN
        m_backend->setLine(t.toStdWString(), s);
#else
        m_backend->setLine(t, s);
#endif
    };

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
        pushText(text, starts);
    }
    else if (!hasLine && m_hasLine)
    {
        m_lastLine.clear();
        pushText(QString(), std::vector<unsigned int>());
    }
    else if (!hasLine)
    {
        m_lastLine.clear();
    }

    m_hasLine = hasLine;
    // 有歌词可显示（并且这个任务栏确实能显示）时，让逐字进度保持 60Hz 刷新
    m_pm->setTaskbarLyricsActive(hasLine && !m_unsupported);
    m_backend->setProgress(m_pm->lyricCharIndexget(), m_pm->lyricCharProgressget());
    m_backend->setPlaying(hasLine && !m_pm->isPaused());
    // 播放暂停按钮画的是「暂停」还是「播放」，只看播放器本身，和有没有歌词无关
    m_backend->setPaused(m_pm->isPaused());
#else
    return;
#endif
}
