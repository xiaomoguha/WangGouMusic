#ifndef TASKBARLYRICS_H
#define TASKBARLYRICS_H

#include <QObject>
#include <QString>
#include <memory>

#ifdef Q_OS_WIN
#include <functional>
#include <string>
#include <vector>
#endif

class PlaylistManager;
class LyricsConfigManager;
class WebSocketClient;
class QTimer;

#ifdef Q_OS_WIN
// 歌词最左边的应用图标显示成多大的正方形（DIP；100% 缩放下就是像素）。appLogo() 按它决定做多大的图
constexpr float kTaskbarLogoDip = 18.0f;

// 任务栏歌词窗口上的按钮（鼠标悬停时歌词换成这三个按钮）。数值就是按钮的序号（0 左边）
enum class TaskbarLyricsCommand
{
    Previous        = 0,
    TogglePlayPause = 1,
    Next            = 2,
};
#endif

// 任务栏歌词（仅 Windows；其它平台 supported 为 false，什么都不做）
// 在任务栏（Win10 样式）的空白处显示逐字歌词：做法同 TrafficMonitor —— 把一个小窗口挂进任务栏，
// 定期量任务栏里别的东西（任务按钮、托盘、时钟、网速显示、别的任务栏歌词……）的位置，
// 挑最靠右、放得下的空档贴着放。设置在「设置 → 桌面歌词 → 任务栏歌词」，底栏歌词按钮的小菜单里也能开关。
class TaskbarLyrics : public QObject
{
    Q_OBJECT
    // 当前平台是否支持任务栏歌词
    Q_PROPERTY(bool supported READ isSupported CONSTANT)
    // supported 且当前任务栏样式能显示（Win11 的新任务栏不支持，此时为 false，界面上不显示相关开关）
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
    // 歌词行或逐字进度变了 → 推给工作线程
    void pushLine();
    // 设置变了（开关 / 位置 / 字号 / 颜色）
    void applyConfig();
    // 只把外观（字号 / 位置 / 颜色）推给工作线程
    void applyStyle();
    // 当前歌曲的封面取色变了（设置为跟封面取色时跟着换颜色）
    void onCoverColorChanged();
    // 定时问工作线程：这个任务栏样式到底能不能显示
    void checkStatus();
    void setUnsupported(bool bad);
#ifdef Q_OS_WIN
    // 工作线程建好后把图标和按钮回调接上
    void setupWorker();
    // 任务栏上的三个按钮被点了（已经回到主线程）：行为同底栏的上一曲 / 播放暂停 / 下一曲
    void runCommand(TaskbarLyricsCommand cmd);
    // 本地播放 <-> 一起听切换了：一起听没有上一曲，通知工作线程把那个按钮画灰
    void onModeChanged();
#endif

private:
    PlaylistManager *m_pm         = nullptr;
    LyricsConfigManager *m_config = nullptr;
    WebSocketClient *m_ws         = nullptr;
    bool m_hasLine   = false; // 当前有歌词可显示
    QString m_lastLine;       // 已经推给工作线程的那一行
    bool m_forceLine  = false; // 下次 pushLine 必须重推行文本（刚打开开关、工作线程重建过）
    bool m_unsupported = false; // 工作线程报告：当前任务栏样式不支持
    QTimer *m_statusTimer = nullptr;

#ifdef Q_OS_WIN
    std::unique_ptr<class TaskbarLyricsWorker> m_worker;
#endif
};

#ifdef Q_OS_WIN
// 任务栏歌词的外观：fontPx 字号（像素）；align 0 靠右 / 1 靠左 / 2 居中；
// sung / unsung = 已唱、未唱的颜色（COLORREF，0x00BBGGRR）
struct TaskbarLyricsStyle
{
    int fontPx = 14;
    int align  = 0;
    unsigned long sung   = 0x006B6BFF; // #FF6B6B（主题色）
    unsigned long unsung = 0x00CCCCCC; // #CCCCCC（浅灰）
};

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

#endif // TASKBARLYRICS_H
