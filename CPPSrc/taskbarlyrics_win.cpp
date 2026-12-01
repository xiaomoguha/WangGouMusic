// taskbarlyrics_win.cpp —— 任务栏歌词的 Windows 实现
//
// 做法（同 TrafficMonitor 等任务栏小工具）：
//   1. 建一个 WS_POPUP + WS_EX_LAYERED 的分层窗口，用 SetParent 挂进任务栏（Shell_TrayWnd 下的 ReBarWindow32）；
//   2. 每 250ms 只读地量一遍任务栏里的「占位」——任务按钮用 MSAA 量，其它子窗口和悬在任务栏上的小部件用窗口矩形量——
//      挑最靠右、放得下的空档贴着放；空档不够就缩短，连最短宽度都放不下、任务栏隐藏、前台全屏时不显示；
//   3. 用 D3D11 + D2D1 + DirectWrite 画逐字歌词，回读后 UpdateLayeredWindowIndirect 送到窗口，
//      文字是干净地贴在任务栏上的（没有底框，也没有色键毛边）。
// 实验中踩过的坑：
//   - 挂进去以后本窗口是任务栏真正的子窗口，坐标必须换算成父窗口客户区坐标；任务栏属于别的进程且 DPI 感知方式不同，
//     这时 GetParent 会返回 NULL，要用 GetAncestor(hwnd, GA_PARENT) 判断；
//   - 任务栏属于 explorer.exe：两个线程的窗口结成父子后输入队列会相连，任何一边卡住另一边也收不到输入，
//     所以窗口和渲染都放在独立线程，线程里不做任何阻塞操作；
//   - 资源管理器重启时任务栏窗口（连同挂在上面的本窗口）会被销毁，收到 TaskbarCreated 广播后重建。
// 只支持 Win10 样式的任务栏（有 ReBarWindow32 + MSTaskListWClass）；Win11 的任务栏结构不同，暂不支持。

#include "taskbarlyrics.h"

#include <QDebug>
#include <QString>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <oleacc.h>
#include <dwmapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace
{
using Microsoft::WRL::ComPtr;

void Log(const wchar_t *fmt, ...)
{
    wchar_t buf[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    qDebug().noquote() << "[TaskbarLyrics]" << QString::fromWCharArray(buf);
}

std::wstring HrStr(HRESULT hr)
{
    wchar_t buf[16]{};
    swprintf_s(buf, L"0x%08lX", static_cast<unsigned long>(hr));
    return buf;
}

#define TB_CHECK(hr, what)                                                                                           \
    do                                                                                                               \
    {                                                                                                                \
        const HRESULT _hr = (hr);                                                                                    \
        if (FAILED(_hr))                                                                                             \
        {                                                                                                            \
            Log(L"%s 失败 hr=%s", L"" what, HrStr(_hr).c_str());                                                     \
            return false;                                                                                            \
        }                                                                                                            \
    } while (false)

// 歌词窗口的定位参数
struct Config
{
    int wantWidth = 520; // 歌词窗口宽度（96dpi 像素）
    int minWidth  = 160; // 空档比这还窄就不显示
    int align     = 0;   // 0 靠右 / 1 靠左 / 2 居中
};

HWND FindChildByClass(HWND parent, const wchar_t *cls)
{
    HWND h = nullptr;
    while ((h = FindWindowExW(parent, h, nullptr, nullptr)) != nullptr)
    {
        wchar_t name[128]{};
        GetClassNameW(h, name, 127);
        if (wcscmp(name, cls) == 0)
            return h;
        if (HWND r = FindChildByClass(h, cls); r != nullptr)
            return r;
    }
    return nullptr;
}
} // namespace

// 任务栏上的一段横向区间 [l, r)，屏幕坐标
struct Span
{
    LONG l = 0;
    LONG r = 0;
    LONG len() const { return r - l; }
};

// 任务栏里被别人占着的一块。类名只用来写日志，方便看清让开的是什么
struct Obstacle
{
    Span span;
    std::wstring cls;
};

static std::wstring ClassOf(HWND h)
{
    wchar_t name[128]{};
    GetClassNameW(h, name, 127);
    return name;
}

// 任务按钮区（MSTaskSwWClass / MSTaskListWClass）不是占满的：按钮的位置用 MSAA 单独量
static bool IsTaskListClass(const std::wstring& cls)
{
    return cls == L"MSTaskListWClass" || cls == L"MSTaskSwWClass";
}

// 用 MSAA 读每个任务栏按钮的位置（Win10 上这些按钮只提供 MSAA，UIA 看不到）。返回按钮个数，失败返回 -1
static int QueryTaskbarButtons(HWND taskList, std::vector<Span>& spans)
{
    IAccessible* acc = nullptr;
    HRESULT hr = AccessibleObjectFromWindow(taskList, OBJID_CLIENT, IID_IAccessible, reinterpret_cast<void**>(&acc));
    if (FAILED(hr) || !acc)
    {
        Log(L"MSAA AccessibleObjectFromWindow 失败 hr=%s", HrStr(hr).c_str());
        return -1;
    }
    long count = 0;
    acc->get_accChildCount(&count);
    int n = 0;
    if (count > 0 && count < 512)
    {
        std::vector<VARIANT> kids(static_cast<size_t>(count));
        for (auto& v : kids)
            VariantInit(&v);
        long obtained = 0;
        if (SUCCEEDED(AccessibleChildren(acc, 0, count, kids.data(), &obtained)))
        {
            for (long i = 0; i < obtained; ++i)
            {
                if (kids[i].vt != VT_I4)
                    continue;
                LONG left = 0, top = 0, width = 0, height = 0;
                if (SUCCEEDED(acc->accLocation(&left, &top, &width, &height, kids[i])) && width > 0 && height > 0)
                {
                    spans.push_back({left, left + width});
                    ++n;
                }
            }
        }
        for (auto& v : kids)
            VariantClear(&v);
    }
    acc->Release();
    return n;
}

struct ObstacleScan
{
    HWND self = nullptr;
    RECT rcTask{};
    std::vector<HWND> hwnds;
    std::vector<HWND> parents; // 与 hwnds 一一对应：GetAncestor(GA_PARENT)
    std::vector<bool> visible;
    std::vector<RECT> rects;
};

static BOOL CALLBACK CollectDescendants(HWND h, LPARAM lp)
{
    reinterpret_cast<ObstacleScan*>(lp)->hwnds.push_back(h);
    return TRUE;
}

// 任务栏下面挂着的窗口（开始按钮、搜索、托盘、时钟、TrafficMonitor、别的任务栏歌词……）
static void CollectChildObstacles(HWND taskbar, HWND self, const RECT& rcTask, std::vector<Obstacle>& out)
{
    ObstacleScan s;
    s.self = self;
    s.rcTask = rcTask;
    EnumChildWindows(taskbar, CollectDescendants, reinterpret_cast<LPARAM>(&s)); // 递归列出所有后代
    const size_t n = s.hwnds.size();
    s.parents.resize(n);
    s.visible.assign(n, false);
    s.rects.assign(n, RECT{});
    for (size_t i = 0; i < n; ++i)
    {
        s.parents[i] = GetAncestor(s.hwnds[i], GA_PARENT);
        s.visible[i] = IsWindowVisible(s.hwnds[i]) != FALSE;
        GetWindowRect(s.hwnds[i], &s.rects[i]);
    }
    const LONG barLen = rcTask.right - rcTask.left;
    for (size_t i = 0; i < n; ++i)
    {
        const HWND h = s.hwnds[i];
        if (!h || h == self || s.parents[i] == self)
            continue; // 自己的窗口不算
        if (!s.visible[i])
            continue;
        RECT inter{};
        if (!IntersectRect(&inter, &s.rects[i], &rcTask) || inter.right <= inter.left || inter.bottom <= inter.top)
            continue;
        // 有可见子窗口的，子窗口的区间更准，自己不重复算
        bool hasChild = false;
        for (size_t j = 0; j < n && !hasChild; ++j)
        {
            if (s.parents[j] != h || !s.visible[j])
                continue;
            RECT it{};
            if (IntersectRect(&it, &s.rects[j], &rcTask) && it.right > it.left && it.bottom > it.top)
                hasChild = true;
        }
        if (hasChild)
            continue;
        const std::wstring cls = ClassOf(h);
        if (IsTaskListClass(cls))
            continue;
        if (inter.right - inter.left >= barLen * 9 / 10)
            continue; // 盖住几乎整条任务栏的是背景一类的窗口，不是小部件
        out.push_back({{inter.left, inter.right}, cls});
    }
}

struct TopLevelScan
{
    HWND taskbar = nullptr;
    DWORD selfPid = 0;
    RECT rcTask{};
    std::vector<Obstacle>* out = nullptr;
};

static BOOL CALLBACK CollectTopLevel(HWND h, LPARAM lp)
{
    auto* s = reinterpret_cast<TopLevelScan*>(lp);
    if (h == s->taskbar || !IsWindowVisible(h))
        return TRUE;
    if (GetAncestor(h, GA_ROOT) != h)
        return TRUE; // 挂在别的窗口下面的，上面已经算过
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == s->selfPid)
        return TRUE;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return TRUE; // 被 DWM 藏起来的（别的虚拟桌面上的窗口等）
    const std::wstring cls = ClassOf(h);
    if (cls == L"Progman" || cls == L"WorkerW" || cls == L"Shell_TrayWnd" || cls == L"Shell_SecondaryTrayWnd")
        return TRUE;
    RECT rc{};
    if (!GetWindowRect(h, &rc))
        return TRUE;
    // 只认整块都落在任务栏这一条里的窗口（没挂进任务栏、直接悬在任务栏上的小部件）；
    // 只是和任务栏有一点重叠的大窗口不算，否则一个全屏透明窗口就能把歌词挤没了
    if (rc.top < s->rcTask.top - 4 || rc.bottom > s->rcTask.bottom + 4)
        return TRUE;
    RECT inter{};
    if (!IntersectRect(&inter, &rc, &s->rcTask) || inter.right <= inter.left)
        return TRUE;
    if (inter.right - inter.left >= (s->rcTask.right - s->rcTask.left) * 9 / 10)
        return TRUE;
    s->out->push_back({{inter.left, inter.right}, cls + L"+"});
    return TRUE;
}

static void CollectObstacles(HWND taskbar, HWND self, const RECT& rcTask, std::vector<Obstacle>& out)
{
    CollectChildObstacles(taskbar, self, rcTask, out);
    TopLevelScan t;
    t.taskbar = taskbar;
    t.selfPid = GetCurrentProcessId();
    t.rcTask = rcTask;
    t.out = &out;
    EnumWindows(CollectTopLevel, reinterpret_cast<LPARAM>(&t));
}

// occupied 排序合并后，求它在 [from, to) 里的空档
static std::vector<Span> FreeSpans(LONG from, LONG to, std::vector<Span>& occupied)
{
    std::vector<Span> occ;
    for (Span s : occupied)
    {
        s.l = std::max(s.l, from);
        s.r = std::min(s.r, to);
        if (s.r > s.l)
            occ.push_back(s);
    }
    std::sort(occ.begin(), occ.end(), [](const Span& a, const Span& b) { return a.l < b.l; });
    std::vector<Span> free;
    LONG cur = from;
    for (const Span& s : occ)
    {
        if (s.l > cur)
            free.push_back({cur, s.l});
        cur = std::max(cur, s.r);
    }
    if (cur < to)
        free.push_back({cur, to});
    return free;
}

struct Placement
{
    bool visible = false;
    int x = 0, y = 0, w = 0, h = 0;
    float scale = 1.0f;
    int why = 0; // 0 显示；1 竖向任务栏；2 任务栏隐藏中；3 前台是全屏窗口；4 空白不够
    std::wstring rightNeighbor; // 紧贴在右边的是什么（类名），只用来写日志
    std::wstring sig;           // 这一刻任务栏里有哪些东西，变了才写一次日志
};

// 前台窗口是否盖住了任务栏所在的整块屏幕（全屏游戏/视频时不该显示歌词）
static bool ForegroundCoversRect(const RECT& rc)
{
    const HWND fg = GetForegroundWindow();
    if (!fg)
        return false;
    const HWND root = GetAncestor(fg, GA_ROOT);
    if (!root || root == GetShellWindow())
        return false;
    wchar_t cls[64]{};
    GetClassNameW(root, cls, 63);
    // 桌面和任务栏自己不算
    if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 || wcscmp(cls, L"Shell_TrayWnd") == 0
        || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0)
        return false;
    RECT rcf{};
    if (!GetWindowRect(root, &rcf))
        return false;
    return rcf.left <= rc.left && rcf.top <= rc.top && rcf.right >= rc.right && rcf.bottom >= rc.bottom;
}

// 计算歌词窗口在屏幕上的位置。
// 任务栏里别的窗口（开始按钮、搜索、任务按钮、托盘、时钟、TrafficMonitor、别的任务栏歌词……）全都当作占位，
// 求出剩下的空档：默认挑最靠右、放得下完整宽度的那一格，贴着右边那个东西的左边放；都放不下就取最宽的一格缩短了放；
// 连最短宽度都放不下就先藏起来。每 250ms 重算一次，所以别的东西挪了、变多了，歌词会跟着让。
static Placement ComputePlacement(const Config& cfg, HWND taskbar, HWND parent, HWND taskList, HWND self, int* buttonCount)
{
    (void)parent;
    Placement p;
    RECT rcTask{};
    GetWindowRect(taskbar, &rcTask);
    *buttonCount = -1;
    if (!IsWindowVisible(taskbar) || IsIconic(taskbar))
    {
        p.why = 2;
        return p;
    }
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromWindow(taskbar, MONITOR_DEFAULTTONULL), &mi))
    {
        RECT inter{};
        // 任务栏自动隐藏时，它的窗口大部分在屏幕外
        if (!IntersectRect(&inter, &rcTask, &mi.rcMonitor) || (inter.bottom - inter.top) * 2 < (rcTask.bottom - rcTask.top))
        {
            p.why = 2;
            return p;
        }
        if (ForegroundCoversRect(mi.rcMonitor))
        {
            p.why = 3;
            return p;
        }
    }
    const bool horizontal = (rcTask.right - rcTask.left) >= (rcTask.bottom - rcTask.top);
    const UINT dpi = GetDpiForWindow(taskbar);
    const float s = dpi ? dpi / 96.0f : 1.0f;
    p.scale = s;
    if (!horizontal)
    {
        p.why = 1;
        return p; // 竖向任务栏：原型先不支持
    }

    const int inset = static_cast<int>(std::lround(3.0f * s));
    p.h = (rcTask.bottom - rcTask.top) - inset * 2;
    p.y = rcTask.top + inset;

    std::vector<Span> occupied;
    *buttonCount = taskList ? QueryTaskbarButtons(taskList, occupied) : 0;
    std::vector<Obstacle> obstacles;
    CollectObstacles(taskbar, self, rcTask, obstacles);
    for (const Obstacle& o : obstacles)
        occupied.push_back(o.span);

    std::sort(obstacles.begin(), obstacles.end(), [](const Obstacle& a, const Obstacle& b) { return a.span.l < b.span.l; });
    wchar_t buf[64]{};
    for (const Obstacle& o : obstacles)
    {
        if (!p.sig.empty())
            p.sig += L"  ";
        swprintf_s(buf, L"[%ld-%ld)", o.span.l, o.span.r);
        p.sig += o.cls + buf;
    }

    const LONG pad = static_cast<LONG>(std::lround(8.0f * s));
    const int minW = static_cast<int>(std::lround(cfg.minWidth * s));
    const int wantW = static_cast<int>(std::lround(cfg.wantWidth * s));
    struct Slot
    {
        Span span;
        const Obstacle* rightNeighbor = nullptr;
    };
    std::vector<Slot> gaps;
    for (const Span& f : FreeSpans(rcTask.left, rcTask.right, occupied))
    {
        Slot slot;
        slot.span = {f.l + pad, f.r - pad};
        if (slot.span.len() < minW)
            continue;
        for (const Obstacle& o : obstacles)
            if (o.span.l >= f.r - 1 && (!slot.rightNeighbor || o.span.l < slot.rightNeighbor->span.l))
                slot.rightNeighbor = &o;
        gaps.push_back(slot);
    }
    if (gaps.empty())
    {
        p.why = 4;
        return p; // 空白不够：隐藏
    }

    const Slot* pick = nullptr;
    for (auto it = gaps.rbegin(); it != gaps.rend(); ++it) // 最靠右、放得下完整宽度的
        if (it->span.len() >= wantW)
        {
            pick = &*it;
            break;
        }
    if (!pick) // 都放不下完整宽度：取最宽的一格
        for (const Slot& slot : gaps)
            if (!pick || slot.span.len() > pick->span.len())
                pick = &slot;

    p.w = std::min(wantW, static_cast<int>(pick->span.len()));
    switch (cfg.align)
    {
    case 1:
        p.x = pick->span.l;
        break;
    case 2:
        p.x = pick->span.l + (static_cast<int>(pick->span.len()) - p.w) / 2;
        break;
    default:
        p.x = pick->span.r - p.w;
        break;
    }
    p.visible = true;
    if (pick->rightNeighbor)
        p.rightNeighbor = pick->rightNeighbor->cls;
    return p;
}

// ComputePlacement 给的是屏幕坐标。挂进任务栏后窗口是任务栏的子窗口，要换成父窗口客户区坐标。
// 注意：任务栏属于别的进程、DPI 感知方式也不同，这时 GetParent 会返回 NULL，必须用 GetAncestor(GA_PARENT)。
// 另外 SetParent 之后 WS_CHILD 样式位不是马上就有，不能靠它判断。
static void ToWindowCoords(HWND hwnd, Placement& p)
{
    const HWND parent = GetAncestor(hwnd, GA_PARENT);
    if (!parent || parent == GetDesktopWindow())
    {
        Log(L"坐标换算：是顶层窗口（parent=0x%p），按屏幕坐标", parent);
        return;
    }
    POINT pt{p.x, p.y};
    MapWindowPoints(HWND_DESKTOP, parent, &pt, 1);
    Log(L"坐标换算：屏幕 (%d,%d) -> 父窗口 0x%p 客户区 (%d,%d)", p.x, p.y, parent, pt.x, pt.y);
    p.x = pt.x;
    p.y = pt.y;
}

namespace
{
// ---------------------------------------------------------------- 渲染器

// 一帧要画的内容
struct Frame
{
    const std::wstring *text                = nullptr;
    const std::vector<uint32_t> *unitStarts = nullptr;
    uint64_t serial   = 0; // 行序号，变了才重新排版
    int charIndex     = -1; // 正在唱第几个高亮单位（-1 = 还没开始）
    float charProgress = 0.0f; // 这个单位内唱了多少（0~1）
    int align         = 0;
};

D2D1_COLOR_F ColorOf(DWORD rgb, float alpha)
{
    return D2D1::ColorF(((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f, alpha);
}

// 只走分层窗口这条路：D2D 画到一张能回读的位图上，拷进 DIB，再 UpdateLayeredWindowIndirect。
// 实验里 DComp 对这个子窗口也能用，但它的行为随系统版本和显卡变，分层窗口从 Win8 起对子窗口就有保证。
class Renderer
{
public:
    ~Renderer() { releaseGdi(); }

    bool init(HWND hwnd, float dpi, int w, int h, const TaskbarLyricsStyle &style);
    bool resize(int w, int h);
    void setStyle(const TaskbarLyricsStyle &style);
    void resetScroll()
    {
        m_scroll       = 0.0f;
        m_scrollSettled = true;
    }
    bool scrollSettled() const { return m_scrollSettled; }
    bool render(const Frame &f);
    int width() const { return m_w; }
    int height() const { return m_h; }

private:
    bool createFormat();
    bool createBrushes();
    bool createBitmaps();
    bool createDib(int w, int h);
    void releaseGdi();
    bool ensureLayout(const Frame &f);
    bool draw(const Frame &f);

    HWND m_hwnd = nullptr;
    float m_dpi = 96.0f;
    float m_pxPerDip = 1.0f;
    int m_w = 0;
    int m_h = 0;
    TaskbarLyricsStyle m_style;

    ComPtr<ID3D11Device> m_d3d;
    ComPtr<IDXGIDevice> m_dxgiDevice;
    ComPtr<ID2D1Factory1> m_d2dFactory;
    ComPtr<ID2D1Device> m_d2dDevice;
    ComPtr<ID2D1DeviceContext> m_ctx;
    ComPtr<IDWriteFactory> m_dw;
    ComPtr<IDWriteTextFormat> m_format;
    ComPtr<IDWriteTextLayout> m_layout;
    ComPtr<ID2D1SolidColorBrush> m_brushes[3]; // 0 已唱 1 未唱 2 阴影
    ComPtr<ID2D1Bitmap1> m_tgt;               // D2D 画在这里
    ComPtr<ID2D1Bitmap1> m_stage;             // CPU 可读的回读位图

    // 排版缓存：serial 与当前行一致时不用重新排版
    uint64_t m_layoutSerial = 0;
    std::vector<float> m_unitX; // 每个高亮单位起始处的横坐标（DIP）
    float m_textW = 0.0f;

    float m_scroll = 0.0f;
    bool m_scrollSettled = true;

    HDC m_memDc = nullptr;
    HBITMAP m_dib = nullptr;
    HBITMAP m_oldBmp = nullptr;
    void *m_bits = nullptr;
};

bool Renderer::createFormat()
{
    m_format.Reset();
    TB_CHECK(m_dw->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                    DWRITE_FONT_STRETCH_NORMAL, static_cast<FLOAT>(m_style.fontPx), L"zh-CN", &m_format),
             "CreateTextFormat");
    m_format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    m_format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); // 在窗口高度里垂直居中
    m_layoutSerial = 0;
    return true;
}

bool Renderer::createBrushes()
{
    for (auto &b : m_brushes)
    {
        b.Reset();
        TB_CHECK(m_ctx->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0), &b), "CreateSolidColorBrush");
    }
    m_brushes[0]->SetColor(ColorOf(m_style.sung, 1.0f));
    m_brushes[1]->SetColor(ColorOf(m_style.unsung, 0.45f)); // 未唱压暗一些，和已唱（封面色常常偏浅）拉开差距
    m_brushes[2]->SetColor(D2D1::ColorF(0, 0, 0, 0.65f)); // 文字阴影：任务栏是浅色时也能看清
    return true;
}

bool Renderer::createBitmaps()
{
    D2D1_BITMAP_PROPERTIES1 bp =
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    m_tgt.Reset();
    TB_CHECK(m_ctx->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(m_w), static_cast<UINT32>(m_h)), nullptr, 0, &bp, &m_tgt),
             "CreateBitmap(渲染目标)");
    m_ctx->SetTarget(m_tgt.Get()); // 没有 SetTarget 时 EndDraw 会返回 D2DERR_WRONG_CALL_ORDER
    bp.bitmapOptions = D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
    m_stage.Reset();
    TB_CHECK(m_ctx->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(m_w), static_cast<UINT32>(m_h)), nullptr, 0, &bp, &m_stage),
             "CreateBitmap(回读)");
    return true;
}

bool Renderer::createDib(int w, int h)
{
    releaseGdi();
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h; // 自上而下，和 D2D 位图的行顺序一致
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    m_dib = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &m_bits, nullptr, 0);
    if (!m_dib || !m_bits)
    {
        Log(L"CreateDIBSection 失败 err=%lu", GetLastError());
        releaseGdi();
        return false;
    }
    HDC win = GetDC(m_hwnd);
    m_memDc = win ? CreateCompatibleDC(win) : nullptr;
    if (win)
        ReleaseDC(m_hwnd, win);
    if (!m_memDc)
    {
        Log(L"CreateCompatibleDC 失败 err=%lu", GetLastError());
        releaseGdi();
        return false;
    }
    m_oldBmp = reinterpret_cast<HBITMAP>(SelectObject(m_memDc, m_dib));
    return true;
}

void Renderer::releaseGdi()
{
    if (m_memDc && m_oldBmp)
        SelectObject(m_memDc, m_oldBmp);
    if (m_memDc)
        DeleteDC(m_memDc);
    if (m_dib)
        DeleteObject(m_dib);
    m_memDc = nullptr;
    m_oldBmp = nullptr;
    m_dib = nullptr;
    m_bits = nullptr;
}

bool Renderer::init(HWND hwnd, float dpi, int w, int h, const TaskbarLyricsStyle &style)
{
    m_hwnd = hwnd;
    m_dpi = dpi > 0 ? dpi : 96.0f;
    m_pxPerDip = m_dpi / 96.0f;
    m_w = w;
    m_h = h;
    m_style = style;

    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                   D3D11_SDK_VERSION, &m_d3d, nullptr, nullptr);
    if (FAILED(hr)) // 远程桌面、没有显卡驱动等情况下退到软件渲染
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                               D3D11_SDK_VERSION, &m_d3d, nullptr, nullptr);
    TB_CHECK(hr, "D3D11CreateDevice");
    TB_CHECK(m_d3d.As(&m_dxgiDevice), "QueryInterface(IDXGIDevice)");
    TB_CHECK(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &m_d2dFactory), "D2D1CreateFactory");
    TB_CHECK(m_d2dFactory->CreateDevice(m_dxgiDevice.Get(), &m_d2dDevice), "ID2D1Factory1::CreateDevice");
    TB_CHECK(m_d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &m_ctx), "CreateDeviceContext");
    TB_CHECK(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), &m_dw), "DWriteCreateFactory");
    m_ctx->SetDpi(m_dpi, m_dpi);
    if (!createFormat() || !createBrushes() || !createBitmaps())
        return false;
    return createDib(w, h);
}

bool Renderer::resize(int w, int h)
{
    if (w <= 0 || h <= 0)
        return false;
    m_w = w;
    m_h = h;
    m_layoutSerial = 0;
    resetScroll();
    return createBitmaps() && createDib(w, h);
}

void Renderer::setStyle(const TaskbarLyricsStyle &style)
{
    const bool fontChanged = style.fontPx != m_style.fontPx;
    m_style = style;
    m_brushes[0]->SetColor(ColorOf(m_style.sung, 1.0f));
    m_brushes[1]->SetColor(ColorOf(m_style.unsung, 0.45f)); // 未唱压暗一些，和已唱（封面色常常偏浅）拉开差距
    if (fontChanged)
    {
        createFormat();
        resetScroll();
    }
}

bool Renderer::ensureLayout(const Frame &f)
{
    if (m_layoutSerial == f.serial && m_layout)
        return true;
    const std::wstring &text = *f.text;
    m_layout.Reset();
    m_unitX.clear();
    m_textW = 0.0f;
    TB_CHECK(m_dw->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), m_format.Get(), 8192.0f,
                                    static_cast<FLOAT>(m_h) / m_pxPerDip, &m_layout),
             "CreateTextLayout");
    DWRITE_TEXT_METRICS tm{};
    m_layout->GetMetrics(&tm);
    m_textW = tm.widthIncludingTrailingWhitespace;
    const std::vector<uint32_t> &starts = *f.unitStarts;
    m_unitX.resize(starts.size());
    for (size_t i = 0; i < starts.size(); ++i)
    {
        const UINT32 pos = static_cast<UINT32>(std::min<size_t>(starts[i], text.size()));
        FLOAT x = 0, y = 0;
        DWRITE_HIT_TEST_METRICS m{};
        m_layout->HitTestTextPosition(pos, FALSE, &x, &y, &m);
        m_unitX[i] = x;
    }
    m_layoutSerial = f.serial;
    return true;
}

bool Renderer::draw(const Frame &f)
{
    const float winW = static_cast<FLOAT>(m_w) / m_pxPerDip;
    // 播放点：已唱和未唱的分界（DIP）
    float playX = 0.0f;
    bool started = false;
    const int units = static_cast<int>(m_unitX.size());
    if (f.charIndex >= 0 && units > 0)
    {
        const int idx = std::min(f.charIndex, units - 1);
        const float x0 = m_unitX[idx];
        const float x1 = (idx + 1 < units) ? m_unitX[idx + 1] : m_textW;
        playX = x0 + (x1 - x0) * std::min(std::max(f.charProgress, 0.0f), 1.0f);
        started = true;
    }

    // 文字左边缘相对窗口左边缘的偏移（DIP）
    float shift = 0.0f;
    if (m_textW > winW)
    {
        // 比窗口长：向左滚，让正在唱的字停在窗口 45% 的位置
        float target = playX - winW * 0.45f;
        target = std::min(std::max(target, 0.0f), m_textW - winW);
        m_scroll += (target - m_scroll) * 0.18f;
        if (std::fabs(target - m_scroll) < 0.25f)
            m_scroll = target;
        m_scrollSettled = (m_scroll == target);
        shift = -m_scroll;
    }
    else
    {
        // 比窗口短：不滚，按设置贴边
        m_scroll = 0.0f;
        m_scrollSettled = true;
        const float extra = winW - m_textW;
        shift = f.align == 0 ? extra : (f.align == 2 ? extra / 2.0f : 0.0f);
    }

    const D2D1_POINT_2F shadow = D2D1::Point2F(shift, 1.0f / m_pxPerDip);
    const D2D1_POINT_2F at = D2D1::Point2F(shift, 0.0f);
    m_ctx->BeginDraw();
    m_ctx->Clear(D2D1::ColorF(0, 0, 0, 0)); // 透明底：任务栏自己是深色还是浅色都直接透出来
    m_ctx->DrawTextLayout(shadow, m_layout.Get(), m_brushes[2].Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    m_ctx->DrawTextLayout(at, m_layout.Get(), m_brushes[1].Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    const float clipX = started ? (shift + playX) * m_pxPerDip : 0.0f;
    if (clipX > 0.0f)
    {
        // 已唱部分：只画到播放点为止
        m_ctx->PushAxisAlignedClip(D2D1::RectF(0.0f, 0.0f, clipX, static_cast<FLOAT>(m_h)),
                                    D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        m_ctx->DrawTextLayout(at, m_layout.Get(), m_brushes[0].Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        m_ctx->PopAxisAlignedClip();
    }
    TB_CHECK(m_ctx->EndDraw(), "EndDraw");
    return true;
}

bool Renderer::render(const Frame &f)
{
    if (!ensureLayout(f) || !draw(f))
        return false;
    // 回读：D2D 位图 → CPU 可读位图 → DIB
    TB_CHECK(m_stage->CopyFromBitmap(nullptr, m_tgt.Get(), nullptr), "CopyFromBitmap");
    D2D1_MAPPED_RECT mr{};
    TB_CHECK(m_stage->Map(D2D1_MAP_OPTIONS_READ, &mr), "Map");
    const size_t rowBytes = static_cast<size_t>(m_w) * 4;
    if (mr.pitch == rowBytes)
        memcpy(m_bits, mr.bits, rowBytes * static_cast<size_t>(m_h));
    else
        for (int y = 0; y < m_h; ++y)
            memcpy(static_cast<BYTE *>(m_bits) + rowBytes * static_cast<size_t>(y), mr.bits + static_cast<size_t>(mr.pitch) * y,
                   rowBytes);
    m_stage->Unmap();

    SIZE size{static_cast<LONG>(m_w), static_cast<LONG>(m_h)};
    POINT src{0, 0};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UPDATELAYEREDWINDOWINFO info{};
    info.cbSize = sizeof(info);
    info.psize = &size;
    info.hdcSrc = m_memDc;
    info.pptSrc = &src;
    info.pblend = &blend;
    info.dwFlags = ULW_ALPHA;
    if (!UpdateLayeredWindowIndirect(m_hwnd, &info))
    {
        Log(L"UpdateLayeredWindowIndirect 失败 err=%lu", GetLastError());
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- 线程侧引擎

constexpr UINT kFrameTimer = 1; // 画面刷新（16ms，只在播放且可见时跑）
constexpr UINT kPlaceTimer = 2; // 重新定位（250ms）
constexpr UINT kCtrlTimer  = 3; // 重建检查（500ms）
constexpr const wchar_t *kLyricClass = L"WangGouMusicTaskbarLyrics";
constexpr const wchar_t *kCtrlClass  = L"WangGouMusicTaskbarLyricsCtrl";
// 主线程通知工作线程「状态变了」。不能用固定的 WM_APP 值：线程消息和同线程里窗口收到广播是两回事，
// 注册一个专用的消息号最稳妥
const UINT kMsgWake = RegisterWindowMessageW(L"WangGouMusic.TaskbarLyrics.Wake");

const wchar_t *WhyText(int why)
{
    switch (why)
    {
    case 1:
        return L"竖向任务栏，暂不支持";
    case 2:
        return L"任务栏隐藏中";
    case 3:
        return L"前台是全屏窗口";
    case 4:
        return L"任务栏空白不够";
    default:
        return L"";
    }
}

} // anonymous namespace

struct TaskbarLyricsWorker::Shared
{
    std::mutex mu;
    // 下面这些都在 mu 下面读写
    bool enabled = false;
    bool playing = false;
    TaskbarLyricsStyle style;
    uint64_t styleSerial = 0;
    std::wstring text;
    std::vector<uint32_t> unitStarts;
    uint64_t lineSerial = 0;
    int charIndex = -1;
    float charProgress = 0.0f;

    std::atomic<bool> wakeFlag{false}; // 主线程有新状态：先清再读，重复的唤醒合并成一次
    std::atomic<bool> unsupported{false}; // 当前任务栏样式不支持（如 Win11 的新任务栏），主线程定时来问
    std::atomic<DWORD> threadId{0};
    std::atomic<bool> done{false};
    std::thread thread;
};

namespace
{

// 跑在工作线程上的全部东西：一个隐藏的控制窗口（收 TaskbarCreated 广播、定时检查要不要重建）
// 和一个挂进任务栏的歌词窗口
class Engine
{
public:
    explicit Engine(TaskbarLyricsWorker::Shared &sh) : m_sh(sh) {}
    void run();

private:
    static LRESULT CALLBACK ctrlProc(HWND h, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK lyricProc(HWND h, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT onCtrl(HWND h, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT onLyric(HWND h, UINT msg, WPARAM wp, LPARAM lp);

    bool registerClasses();
    bool createCtrlWindow();
    void onWake();
    void onCtrlTimer();
    void ensureWindow();
    void rebuildNow()
    {
        destroyLyricWindow();
        m_rebuildDelay = 0;
        ensureWindow();
    }
    void destroyLyricWindow();
    bool initRenderer(int w, int h);
    void failLater();
    void onPlace();
    void onFrame();
    bool renderFrame();
    void renderOnce()
    {
        if (m_visible && !m_text.empty())
            renderFrame();
    }
    void setWindowVisible(bool on);
    void updateFrameTimer();

    TaskbarLyricsWorker::Shared &m_sh;
    HINSTANCE m_inst = nullptr;
    UINT m_wmTaskbarCreated = 0;

    HWND m_ctrl = nullptr;
    HWND m_lyric = nullptr;
    HWND m_taskbar = nullptr;
    HWND m_bar = nullptr;      // 歌词窗口的父窗口（ReBarWindow32）
    HWND m_taskList = nullptr; // 任务按钮区（MSTaskListWClass）
    POINT m_winPos{};          // 上一次设给窗口的位置（父窗口客户区坐标）
    float m_dpi = 96.0f;

    std::unique_ptr<Renderer> m_renderer;
    int m_renderFailures = 0;

    // 共享状态在本线程的副本
    bool m_enabled = false;
    bool m_playing = false;
    TaskbarLyricsStyle m_style;
    uint64_t m_styleSerial = 0;
    std::wstring m_text;
    std::vector<uint32_t> m_unitStarts;
    uint64_t m_lineSerial = 0;
    int m_charIndex = -1;
    float m_charProgress = 0.0f;

    // 运行状态
    bool m_visible = false;
    bool m_frameTimer = false;
    bool m_lyricDestroyed = false;
    bool m_unsupported = false; // 这个任务栏不支持，等 TaskbarCreated 再试
    bool m_rebuildPending = false;
    int m_rebuildDelay = 0;     // 还要等几个 500ms 再重建
    int m_failures = 0;         // 连续建窗口失败的次数
    Placement m_lastScreen;     // 上一次的定位（屏幕坐标）
    int m_lastWhy = -1;
    std::wstring m_lastSig;

    const Config m_cfg;
};

bool Engine::registerClasses()
{
    WNDCLASSW wc{};
    wc.lpfnWndProc = &Engine::ctrlProc;
    wc.hInstance = m_inst;
    wc.lpszClassName = kCtrlClass;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return false;
    wc = WNDCLASSW{};
    wc.lpfnWndProc = &Engine::lyricProc;
    wc.hInstance = m_inst;
    wc.lpszClassName = kLyricClass;
    return RegisterClassW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

bool Engine::createCtrlWindow()
{
    // 普通的隐藏顶层窗口（消息专用窗口收不到广播）
    m_ctrl = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kCtrlClass, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, m_inst, this);
    return m_ctrl != nullptr;
}

void Engine::run()
{
    m_inst = GetModuleHandleW(nullptr);
    m_wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    if (registerClasses() && createCtrlWindow())
    {
        // 本程序以管理员身份运行时，资源管理器发来的广播会被系统拦掉，这里放行
        ChangeWindowMessageFilterEx(m_ctrl, m_wmTaskbarCreated, MSGFLT_ALLOW, nullptr);
        SetTimer(m_ctrl, kCtrlTimer, 500, nullptr);
        Log(L"工作线程启动");
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0)
        {
            if (msg.hwnd == nullptr)
            {
                if (msg.message == kMsgWake)
                    onWake();
                continue;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    else
    {
        Log(L"控制窗口创建失败，任务栏歌词不工作 err=%lu", GetLastError());
    }
    destroyLyricWindow();
    if (m_ctrl && IsWindow(m_ctrl))
    {
        KillTimer(m_ctrl, kCtrlTimer);
        DestroyWindow(m_ctrl);
    }
    m_ctrl = nullptr;
    UnregisterClassW(kLyricClass, m_inst);
    UnregisterClassW(kCtrlClass, m_inst);
    Log(L"工作线程退出");
}

void Engine::onWake()
{
    // 先清标志再读状态：读的过程中又来的变化会再投递一条唤醒消息
    m_sh.wakeFlag.store(false, std::memory_order_relaxed);
    bool lineChanged = false;
    bool styleChanged = false;
    {
        std::lock_guard<std::mutex> lock(m_sh.mu);
        m_enabled = m_sh.enabled;
        m_playing = m_sh.playing;
        m_charIndex = m_sh.charIndex;
        m_charProgress = m_sh.charProgress;
        lineChanged = (m_sh.lineSerial != m_lineSerial);
        styleChanged = (m_sh.styleSerial != m_styleSerial);
        if (lineChanged)
        {
            m_lineSerial = m_sh.lineSerial;
            m_text = m_sh.text;
            m_unitStarts = m_sh.unitStarts;
        }
        if (styleChanged)
        {
            m_styleSerial = m_sh.styleSerial;
            m_style = m_sh.style;
        }
    }
    if (!m_enabled)
    {
        if (m_lyric)
        {
            Log(L"任务栏歌词已关闭");
            destroyLyricWindow();
        }
        m_unsupported = false;
        m_rebuildDelay = 0;
        m_failures = 0;
        m_rebuildPending = false;
        return;
    }
    if (m_unsupported)
        return;
    if (!m_lyric)
    {
        if (m_rebuildDelay == 0)
            ensureWindow();
        return;
    }
    if (styleChanged && !initRenderer(m_renderer ? m_renderer->width() : 0, m_renderer ? m_renderer->height() : 0))
        return;
    if (lineChanged && m_renderer)
        m_renderer->resetScroll();
    updateFrameTimer();
    if (!m_playing)
        renderOnce(); // 暂停中换了行、改了字号：静止画面也要跟着变
}

void Engine::onCtrlTimer()
{
    if (m_rebuildPending)
    {
        m_rebuildPending = false;
        m_unsupported = false;
        m_failures = 0;
        rebuildNow();
        return;
    }
    if (!m_enabled || m_unsupported)
        return;
    if (m_lyric)
    {
        if (!m_lyricDestroyed)
            return;
        // 资源管理器重启时，挂在任务栏上的歌词窗口会跟着被销毁
        Log(L"歌词窗口被销毁了，稍后重建");
        m_lyric = nullptr;
        m_frameTimer = false;
        m_rebuildDelay = 2;
        return;
    }
    if (m_rebuildDelay > 0)
    {
        --m_rebuildDelay;
        return;
    }
    if (FindWindowW(L"Shell_TrayWnd", nullptr) != m_taskbar)
    {
        Log(L"任务栏窗口变了，重建歌词窗口");
        rebuildNow();
        return;
    }
    ensureWindow();
}

bool Engine::initRenderer(int w, int h)
{
    if (!m_lyric)
        return false;
    const float s = m_dpi / 96.0f;
    if (w <= 0 || h <= 0)
    {
        w = static_cast<int>(std::lround(m_cfg.wantWidth * s));
        h = static_cast<int>(std::lround(34.0f * s));
    }
    auto r = std::make_unique<Renderer>();
    if (!r->init(m_lyric, m_dpi, w, h, m_style))
    {
        Log(L"渲染器初始化失败，重建歌词窗口再试");
        destroyLyricWindow();
        failLater();
        return false;
    }
    m_renderer = std::move(r);
    m_renderFailures = 0;
    return true;
}

void Engine::failLater()
{
    if (++m_failures >= 5)
    {
        m_unsupported = true;
        Log(L"连续 5 次建不出歌词窗口，先不试了（任务栏重建时再试）");
    }
    else
    {
        m_rebuildDelay = 4;
    }
}

void Engine::ensureWindow()
{
    if (m_lyric || !m_enabled || m_unsupported)
        return;
    HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!taskbar)
    {
        Log(L"没找到任务栏窗口（Shell_TrayWnd）");
        failLater();
        return;
    }
    HWND bar = FindWindowExW(taskbar, nullptr, L"ReBarWindow32", nullptr);
    HWND taskList = bar ? FindChildByClass(bar, L"MSTaskListWClass") : nullptr;
    if (!bar || !taskList)
    {
        Log(L"这个任务栏不是 Win10 样式（没有 ReBarWindow32 / MSTaskListWClass），任务栏歌词暂不支持");
        m_unsupported = true;
        m_sh.unsupported.store(true); // 告诉主线程：界面上别再显示这个开关
        return;
    }

    // 不带 WS_VISIBLE：先定位好再显示。WS_EX_TRANSPARENT：鼠标点穿，任务栏照常能点
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT, kLyricClass, L"", WS_POPUP,
                                0, 0, m_cfg.wantWidth, 40, nullptr, nullptr, m_inst, this);
    if (!hwnd)
    {
        Log(L"创建歌词窗口失败 err=%lu", GetLastError());
        failLater();
        return;
    }
    m_lyric = hwnd;
    m_lyricDestroyed = false;
    m_taskbar = taskbar;
    m_bar = bar;
    m_taskList = taskList;
    SetParent(hwnd, bar); // 挂进任务栏：从此它是任务栏的子窗口，随任务栏显示、隐藏、移动

    const UINT d = GetDpiForWindow(taskbar);
    m_dpi = d ? static_cast<float>(d) : 96.0f;
    int buttons = 0;
    Placement p = ComputePlacement(m_cfg, taskbar, bar, taskList, hwnd, &buttons);
    m_lastSig = p.sig;
    m_lastWhy = p.why;
    m_lastScreen = p;
    Log(L"已挂进任务栏：任务栏=0x%p 容器=0x%p", taskbar, bar);
    Log(L"任务栏里别的东西：%s", p.sig.empty() ? L"(无)" : p.sig.c_str());

    const float s = m_dpi / 96.0f;
    const int w = p.visible ? p.w : static_cast<int>(std::lround(m_cfg.wantWidth * s));
    const int h = p.visible ? p.h : static_cast<int>(std::lround(34.0f * s));
    if (!initRenderer(w, h))
        return;
    SetTimer(hwnd, kPlaceTimer, 250, nullptr);

    if (!p.visible)
    {
        m_visible = false;
        Log(L"暂时不显示：%s（按钮 %d 个）", WhyText(p.why), buttons);
    }
    else
    {
        ToWindowCoords(hwnd, p);
        m_winPos = POINT{p.x, p.y};
        SetWindowPos(hwnd, HWND_TOP, p.x, p.y, w, h, SWP_NOACTIVATE | SWP_NOSENDCHANGING | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
        m_visible = true;
        Log(L"定位：屏幕(%d,%d) %dx%d，右边是 %s，按钮 %d 个", m_lastScreen.x, m_lastScreen.y, w, h,
            p.rightNeighbor.empty() ? L"(任务栏右端)" : p.rightNeighbor.c_str(), buttons);
    }
    updateFrameTimer();
    renderOnce();
}

void Engine::destroyLyricWindow()
{
    if (m_lyric && IsWindow(m_lyric))
    {
        KillTimer(m_lyric, kFrameTimer);
        KillTimer(m_lyric, kPlaceTimer);
        DestroyWindow(m_lyric); // WM_NCDESTROY 里会把 m_lyric、m_renderer 清掉
    }
    m_lyric = nullptr;
    m_lyricDestroyed = false;
    m_frameTimer = false;
    m_visible = false;
    m_renderer.reset();
    m_renderFailures = 0;
}

void Engine::onPlace()
{
    if (!m_lyric)
        return;
    HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!taskbar || taskbar != m_taskbar || !IsWindow(m_bar) || !IsWindow(m_taskList))
    {
        Log(L"任务栏结构变了，重建歌词窗口");
        destroyLyricWindow();
        m_rebuildDelay = 2;
        return;
    }
    int buttons = 0;
    Placement p = ComputePlacement(m_cfg, taskbar, m_bar, m_taskList, m_lyric, &buttons);
    if (p.sig != m_lastSig)
    {
        m_lastSig = p.sig;
        Log(L"任务栏里别的东西：%s", p.sig.empty() ? L"(无)" : p.sig.c_str());
    }
    if (p.why != m_lastWhy)
    {
        m_lastWhy = p.why;
        if (p.why != 0)
            Log(L"暂时不显示：%s（按钮 %d 个）", WhyText(p.why), buttons);
    }
    const bool changed = p.visible != m_lastScreen.visible || p.x != m_lastScreen.x || p.y != m_lastScreen.y || p.w != m_lastScreen.w
                         || p.h != m_lastScreen.h;
    if (!changed && p.visible)
        return; // 位置没变就不用动窗口
    m_lastScreen = p;
    if (!p.visible)
    {
        setWindowVisible(false);
        return;
    }

    const UINT d = GetDpiForWindow(taskbar);
    const float dpi = d ? static_cast<float>(d) : 96.0f;
    if ((dpi != m_dpi || !m_renderer) && !initRenderer(0, 0))
        return;
    if (p.w != m_renderer->width() || p.h != m_renderer->height())
    {
        if (!m_renderer->resize(p.w, p.h))
        {
            Log(L"渲染器改尺寸失败，重建歌词窗口");
            destroyLyricWindow();
            failLater();
            return;
        }
    }
    ToWindowCoords(m_lyric, p);
    m_winPos = POINT{p.x, p.y};
    RECT rc{};
    GetWindowRect(m_lyric, &rc);
    const bool same = rc.left == m_lastScreen.x && rc.top == m_lastScreen.y && rc.right - rc.left == p.w && rc.bottom - rc.top == p.h;
    if (!same)
        SetWindowPos(m_lyric, HWND_TOP, m_winPos.x, m_winPos.y, p.w, p.h, SWP_NOACTIVATE | SWP_NOSENDCHANGING | SWP_NOOWNERZORDER);
    Log(L"重新定位：屏幕(%d,%d) %dx%d，右边是 %s，按钮 %d 个", m_lastScreen.x, m_lastScreen.y, p.w, p.h,
        p.rightNeighbor.empty() ? L"(任务栏右端)" : p.rightNeighbor.c_str(), buttons);
    setWindowVisible(true);
    if (!m_playing)
        renderOnce();
}

void Engine::onFrame()
{
    if (!m_renderer || !m_visible)
    {
        updateFrameTimer();
        return;
    }
    if (!m_playing && m_renderer->scrollSettled())
    {
        updateFrameTimer(); // 暂停后多画几帧，等滚动停稳就停
        return;
    }
    {
        // 进度是主线程随时写的，每帧读一次最新的
        std::lock_guard<std::mutex> lock(m_sh.mu);
        m_charIndex = m_sh.charIndex;
        m_charProgress = m_sh.charProgress;
    }
    renderFrame();
}

bool Engine::renderFrame()
{
    if (!m_renderer || m_text.empty())
        return true;
    Frame f;
    f.text = &m_text;
    f.unitStarts = &m_unitStarts;
    f.serial = m_lineSerial;
    f.charIndex = m_charIndex;
    f.charProgress = m_charProgress;
    f.align = m_style.align;
    if (m_renderer->render(f))
    {
        m_renderFailures = 0;
        return true;
    }
    ++m_renderFailures;
    if (m_renderFailures == 3)
    {
        Log(L"连续 3 帧画不出来，重建渲染器");
        if (!initRenderer(m_renderer->width(), m_renderer->height()))
            return false;
    }
    else if (m_renderFailures >= 6)
    {
        // 重建了还画不出来：多半是这一行文字本身的问题，跳过它，别一直重试
        Log(L"这一行歌词画不出来，先跳过");
        m_text.clear();
        m_renderFailures = 0;
        updateFrameTimer();
    }
    return false;
}

void Engine::setWindowVisible(bool on)
{
    if (!m_lyric || on == m_visible)
        return;
    ShowWindow(m_lyric, on ? SW_SHOWNOACTIVATE : SW_HIDE);
    m_visible = on;
    updateFrameTimer();
}

void Engine::updateFrameTimer()
{
    const bool need = m_lyric && m_visible && m_playing && !m_text.empty();
    if (need && !m_frameTimer)
        m_frameTimer = SetTimer(m_lyric, kFrameTimer, 16, nullptr) != 0;
    else if (!need && m_frameTimer)
    {
        KillTimer(m_lyric, kFrameTimer);
        m_frameTimer = false;
    }
}

LRESULT CALLBACK Engine::ctrlProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    Engine *self = nullptr;
    if (msg == WM_NCCREATE)
    {
        self = static_cast<Engine *>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    else
    {
        self = reinterpret_cast<Engine *>(GetWindowLongPtrW(h, GWLP_USERDATA));
    }
    return self ? self->onCtrl(h, msg, wp, lp) : DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK Engine::lyricProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    Engine *self = nullptr;
    if (msg == WM_NCCREATE)
    {
        self = static_cast<Engine *>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    else
    {
        self = reinterpret_cast<Engine *>(GetWindowLongPtrW(h, GWLP_USERDATA));
    }
    return self ? self->onLyric(h, msg, wp, lp) : DefWindowProcW(h, msg, wp, lp);
}

LRESULT Engine::onCtrl(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == m_wmTaskbarCreated)
    {
        Log(L"收到 TaskbarCreated（资源管理器重启了），重建歌词窗口");
        m_rebuildPending = true; // 这一刻任务栏往往还没建完，等下一拍定时器再重建
        return 0;
    }
    switch (msg)
    {
    case WM_NCCREATE:
        return TRUE;
    case WM_TIMER:
        if (wp == kCtrlTimer)
            onCtrlTimer();
        return 0;
    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
    case WM_DWMCOMPOSITIONCHANGED:
        onPlace(); // 分辨率、缩放、任务栏设置变了
        return 0;
    default:
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT Engine::onLyric(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_NCCREATE:
        return TRUE;
    case WM_TIMER:
        if (wp == kFrameTimer)
            onFrame();
        else if (wp == kPlaceTimer)
            onPlace();
        return 0;
    case WM_PAINT:
    {
        // 画面全靠 UpdateLayeredWindowIndirect，这里只需要确认掉无效区域
        PAINTSTRUCT ps{};
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_NCHITTEST:
        return HTCLIENT; // 带着 WS_EX_TRANSPARENT 的分层窗口不参与鼠标命中，到不了这里
    case WM_NCDESTROY:
        // 父窗口（任务栏）被销毁时会走到这里
        Log(L"歌词窗口被销毁了");
        m_lyric = nullptr;
        m_lyricDestroyed = true;
        m_visible = false;
        m_frameTimer = false;
        m_renderer.reset();
        return 0;
    default:
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
} // namespace

// ---------------------------------------------------------------- 工作线程的对外接口

TaskbarLyricsWorker::TaskbarLyricsWorker() : m_shared(new Shared)
{
    m_shared->thread = std::thread([this]() {
        Shared &sh = *m_shared;
        const HRESULT coInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); // MSAA 要用
        MSG msg;
        PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE); // 先建好消息队列，主线程才能往这里投递消息
        sh.threadId.store(GetCurrentThreadId(), std::memory_order_release);
        {
            Engine engine(sh);
            engine.run();
        }
        sh.done.store(true, std::memory_order_release);
        if (SUCCEEDED(coInit))
            CoUninitialize();
    });
}

TaskbarLyricsWorker::~TaskbarLyricsWorker()
{
    Shared &sh = *m_shared;
    if (sh.thread.joinable())
    {
        for (int i = 0; i < 400 && !sh.done.load() && sh.threadId.load() == 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const DWORD id = sh.threadId.load();
        if (id)
            PostThreadMessageW(id, WM_QUIT, 0, 0);
        sh.thread.join();
    }
    delete m_shared;
}

void TaskbarLyricsWorker::wake()
{
    Shared &sh = *m_shared;
    sh.wakeFlag.store(true, std::memory_order_release);
    const DWORD id = sh.threadId.load(std::memory_order_acquire);
    if (id)
        PostThreadMessageW(id, kMsgWake, 0, 0);
}

void TaskbarLyricsWorker::setEnabled(bool on)
{
    Shared &sh = *m_shared;
    {
        std::lock_guard<std::mutex> lock(sh.mu);
        sh.enabled = on;
    }
    wake();
}

bool TaskbarLyricsWorker::isUnsupported() const
{
    return m_shared && m_shared->unsupported.load();
}

void TaskbarLyricsWorker::setStyle(const TaskbarLyricsStyle &style)
{
    Shared &sh = *m_shared;
    {
        std::lock_guard<std::mutex> lock(sh.mu);
        sh.style = style;
        ++sh.styleSerial;
    }
    wake();
}

void TaskbarLyricsWorker::setLine(const std::wstring &text, const std::vector<unsigned int> &unitStarts)
{
    Shared &sh = *m_shared;
    {
        std::lock_guard<std::mutex> lock(sh.mu);
        sh.text = text;
        sh.unitStarts = unitStarts;
        ++sh.lineSerial;
    }
    wake();
}

void TaskbarLyricsWorker::setProgress(int charIndex, float progress)
{
    Shared &sh = *m_shared;
    bool idle = false;
    {
        std::lock_guard<std::mutex> lock(sh.mu);
        sh.charIndex = charIndex;
        sh.charProgress = progress;
        idle = !sh.playing; // 播放中每帧都会来读进度，不用唤醒；暂停时改了进度（拖动）才要重画一次
    }
    if (idle)
        wake();
}

void TaskbarLyricsWorker::setPlaying(bool playing)
{
    Shared &sh = *m_shared;
    {
        std::lock_guard<std::mutex> lock(sh.mu);
        if (sh.playing == playing)
            return;
        sh.playing = playing;
    }
    wake();
}
