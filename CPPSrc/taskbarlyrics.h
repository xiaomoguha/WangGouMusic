#ifndef TASKBARLYRICS_H
#define TASKBARLYRICS_H

#include <QObject>
#include <QString>
#include <memory>

// 任务栏歌词有原生实现的平台：Windows 挂进任务栏（taskbarlyrics_win.cpp），macOS 放进系统菜单栏（taskbarlyrics_mac.mm）。
// 两边的后端类对外接口一致，TaskbarLyrics 里统一用这个宏判断；其它平台 supported 为 false，什么都不做
#if defined(Q_OS_WIN) || defined(Q_OS_MAC)
#define WGM_TASKBAR_LYRICS 1
#else
#define WGM_TASKBAR_LYRICS 0
#endif

#if WGM_TASKBAR_LYRICS
#include <functional>
#include <string>
#include <vector>
#endif

class PlaylistManager;
class LyricsConfigManager;
class WebSocketClient;
class QTimer;

#if WGM_TASKBAR_LYRICS
// 任务栏歌词上的按钮（鼠标悬停时歌词换成这三个按钮）。数值就是按钮的序号（0 左边）
enum class TaskbarLyricsCommand
{
    Previous        = 0,
    TogglePlayPause = 1,
    Next            = 2,
};
#endif

#ifdef Q_OS_WIN
// 歌词最左边的应用图标显示成多大的正方形（DIP；100% 缩放下就是像素）。appLogo() 按它决定做多大的图
constexpr float kTaskbarLogoDip = 18.0f;
#endif

#if WGM_TASKBAR_LYRICS
// 后端：Windows 是跑在独立线程里的 TaskbarLyricsWorker（见下），macOS 是主线程上的 TaskbarLyricsMac（见 taskbarlyrics_mac.mm）。
// 两边的方法签名一样（setLine 的文本类型除外），TaskbarLyrics 用同一个 unique_ptr 调
#ifdef Q_OS_WIN
using TaskbarLyricsBackend = class TaskbarLyricsWorker;
#else
using TaskbarLyricsBackend = class TaskbarLyricsMac;
#endif
#endif

// 任务栏歌词（Windows：任务栏空白处；macOS：系统菜单栏；其它平台 supported 为 false，什么都不做）
// Windows 的做法同 TrafficMonitor —— 把一个小窗口挂进任务栏，定期量任务栏里别的东西（任务按钮、托盘、时钟、网速显示、
// 别的任务栏歌词……）的位置，挑最靠右、放得下的空档贴着放。
// macOS 是菜单栏上一个固定宽度的状态项，自己画歌词（逐字扫过、长句滚动），鼠标放上去换成三个按钮（同酷狗 mac 版的状态栏歌词）。
// 设置在「设置 → 桌面歌词 → 任务栏歌词」（mac 上叫菜单栏歌词），底栏歌词按钮的小菜单里也能开关。
class TaskbarLyrics : public QObject
{
    Q_OBJECT
    // 当前平台是否支持任务栏歌词
    Q_PROPERTY(bool supported READ isSupported CONSTANT)
    // supported 且当前任务栏样式能显示（Win11 的新任务栏不支持，此时为 false，界面上不显示相关开关）。macOS 上恒为 supported
    Q_PROPERTY(bool available READ isAvailable NOTIFY availabilityChanged)

public:
    // ws：一起听模式下「下一曲」要发给房间（同底栏的下一曲按钮），可以为空
    TaskbarLyrics(PlaylistManager *pm, LyricsConfigManager *config, WebSocketClient *ws = nullptr, QObject *parent = nullptr);
    ~TaskbarLyrics() override;

    bool isSupported() const;
    bool isAvailable() const;

signals:
    void availabilityChanged();

private:
    // 歌词行或逐字进度变了 → 推给后端
    void pushLine();
    // 设置变了（开关 / 位置 / 字号 / 颜色）
    void applyConfig();
    // 只把外观（字号 / 位置 / 颜色）推给后端
    void applyStyle();
    // 当前歌曲的封面取色变了（设置为跟封面取色时跟着换颜色）
    void onCoverColorChanged();
    // 定时问工作线程：这个任务栏样式到底能不能显示（Windows）
    void checkStatus();
    void setUnsupported(bool bad);
#if WGM_TASKBAR_LYRICS
    // 后端建好后把按钮回调接上（Windows 还要接图标）
    void setupWorker();
    // 歌词上的三个按钮被点了（已经回到主线程）：行为同底栏的上一曲 / 播放暂停 / 下一曲
    void runCommand(TaskbarLyricsCommand cmd);
    // 本地播放 <-> 一起听切换了：一起听没有上一曲，通知后端把那个按钮画灰
    void onModeChanged();
#endif

private:
    PlaylistManager *m_pm         = nullptr;
    LyricsConfigManager *m_config = nullptr;
    WebSocketClient *m_ws         = nullptr;
    bool m_hasLine   = false; // 当前有歌词可显示
    QString m_lastLine;       // 已经推给后端的那一行
    bool m_forceLine  = false; // 下次 pushLine 必须重推行文本（刚打开开关、后端重建过）
    bool m_unsupported = false; // 工作线程报告：当前任务栏样式不支持
    QTimer *m_statusTimer = nullptr;

#if WGM_TASKBAR_LYRICS
    std::unique_ptr<TaskbarLyricsBackend> m_backend;
#endif
};

#if WGM_TASKBAR_LYRICS
// 任务栏歌词的外观：fontPx 字号（像素）；align 0 靠右 / 1 靠左 / 2 居中；
// sung / unsung = 已唱、未唱的颜色（0x00RRGGBB；macOS 上只用 sung，未唱跟系统文字色）
struct TaskbarLyricsStyle
{
    int fontPx = 14;
    int align  = 0;
    unsigned long sung   = 0xFF6B6B; // #FF6B6B（主题色）
    unsigned long unsung = 0xCCCCCC; // #CCCCCC（浅灰）
};
#endif

#ifdef Q_OS_WIN
// 任务栏歌词的工作线程。歌词窗口是任务栏（explorer.exe）的子窗口，两边线程的输入队列会相连，
// 任何一边卡住另一边也收不到输入，所以窗口和渲染都放在这个线程里；线程内不做任何阻塞操作。
// 开关打开时才创建线程，析构时停掉。实现见 taskbarlyrics_win.cpp。
class TaskbarLyricsWorker
{
public:
    TaskbarLyricsWorker();
    ~TaskbarLyricsWorker();

    void setEnabled(bool on);
    void setStyle(const TaskbarLyricsStyle &style);
    // unitStarts = 每个高亮单位（一个字或一个英文单词）在 text 里的起始位置（UTF-16 码元），
    // 末尾再追加一个 text 的总长度
    void setLine(const std::wstring &text, const std::vector<unsigned int> &unitStarts);
    void setProgress(int charIndex, float progress);
    void setPlaying(bool playing);
    // 播放器是否处于暂停状态：只决定悬停时中间那个按钮画「播放」还是「暂停」
    void setPaused(bool paused);
    // 工作线程是否已经判定「这个任务栏样式不支持」
    bool isUnsupported() const;
    // 鼠标悬停时歌词换成三个按钮；点了按钮就在工作线程里回调 handler（只做转发，别在里面干重活）
    void setCommandHandler(const std::function<void(TaskbarLyricsCommand)> &handler);
    // 歌词最左边的应用图标：bgra = 预乘的 BGRA 像素，每行 w*4 字节，自上而下；传空指针 = 不显示。
    // 像素尺寸要等于显示时的屏幕像素数（100% 缩放下 18×18，见 appLogo）：显示时不再缩放，才是清晰的
    void setLogo(const unsigned char *bgra, int w, int h);
    // 「上一曲」能不能用（一起听没有上一曲）：不能用时按钮画成灰色、点了没反应
    void setPrevEnabled(bool on);

    struct Shared; // 跨线程共享状态（实现细节，只有 taskbarlyrics_win.cpp 用）
    Shared *m_shared = nullptr; // new 出来的，里面带互斥量和工作线程

private:
    void wake(); // 通知工作线程：有新状态
};
#endif

#ifdef Q_OS_MAC
// 菜单栏歌词（macOS）：在系统菜单栏放一个固定宽度的状态项，里面是自绘的歌词视图（逐字扫过、长句滚动、悬停时换成三个按钮）。
// AppKit 必须在主线程，所以没有线程：TaskbarLyrics 在主线程上直接调，进度由 pushLine 以 60Hz 推过来。
// 方法同 TaskbarLyricsWorker（setLine 的文本是 QString）。实现见 taskbarlyrics_mac.mm。
class TaskbarLyricsMac
{
public:
    TaskbarLyricsMac();
    ~TaskbarLyricsMac();

    void setEnabled(bool on);
    void setStyle(const TaskbarLyricsStyle &style);
    // unitStarts 的含义同 TaskbarLyricsWorker::setLine（UTF-16 码元）
    void setLine(const QString &text, const std::vector<unsigned int> &unitStarts);
    void setProgress(int charIndex, float progress);
    void setPlaying(bool playing);
    void setPaused(bool paused);
    void setPrevEnabled(bool on);
    void setCommandHandler(const std::function<void(TaskbarLyricsCommand)> &handler);
    // 菜单栏总是能放，没有 Windows 那种「任务栏样式不支持」
    bool isUnsupported() const { return false; }

private:
    void *m_impl = nullptr; // WGMMenubarLyrics *（ObjC 对象，按 ARC 持有）
};
#endif

#endif // TASKBARLYRICS_H
