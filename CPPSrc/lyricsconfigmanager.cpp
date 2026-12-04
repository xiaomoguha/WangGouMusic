#include "lyricsconfigmanager.h"
#include "PlaylistCacheStore.h"
#include <QGuiApplication>
#include <QScreen>

LyricsConfigManager::LyricsConfigManager(QObject *parent) : QObject(parent)
{
    // 获取屏幕尺寸
    QScreen *screen = QGuiApplication::primaryScreen();
    if (screen)
    {
        QRect screenGeometry = screen->availableGeometry();
        m_screenWidth        = screenGeometry.width();
        m_screenHeight       = screenGeometry.height();
    }

    // 设置默认位置
    // 横向模式：屏幕下方居中，离底部有一定距离
    m_horizontalX = (m_screenWidth - m_horizontalWidth) / 2;
    m_horizontalY = m_screenHeight - m_horizontalHeight - 50;

    // 竖向模式：屏幕右侧居中，离右边有一定距离
    m_verticalX = m_screenWidth - m_verticalWidth - 20;
    m_verticalY = (m_screenHeight - m_verticalHeight) / 2;

    // 启动时自动加载配置
    loadConfig();
}

LyricsConfigManager::~LyricsConfigManager()
{
    // 析构时自动保存配置
    saveConfig();
}

QString LyricsConfigManager::getConfigFilePath()
{
    return PlaylistCacheStore::configPath("lyrics_config.json");
}

void LyricsConfigManager::ensureConfigDirExists()
{
    PlaylistCacheStore::ensureCacheDir();
}

void LyricsConfigManager::saveConfig()
{
    ensureConfigDirExists();

    QJsonObject config;
    // 横向模式
    QJsonObject horizontal;
    horizontal["x"]      = m_horizontalX;
    horizontal["y"]      = m_horizontalY;
    horizontal["width"]  = m_horizontalWidth;
    horizontal["height"] = m_horizontalHeight;
    config["horizontal"] = horizontal;

    // 竖向模式
    QJsonObject vertical;
    vertical["x"]      = m_verticalX;
    vertical["y"]      = m_verticalY;
    vertical["width"]  = m_verticalWidth;
    vertical["height"] = m_verticalHeight;
    config["vertical"] = vertical;

    // 通用配置
    config["locked"]      = m_locked;
    config["isVertical"]  = m_isVertical;
    config["scale"]       = m_scale;
    config["fontSize"]    = m_fontSize;
    config["enabled"]     = m_enabled;
    config["lyricsColor"] = m_lyricsColor;
    config["starColor"]   = m_starColor;
    config["jumpEnabled"] = m_jumpEnabled;
    config["taskbarEnabled"]  = m_taskbarEnabled;
    config["taskbarAlign"]    = m_taskbarAlign;
    config["taskbarAlignMigrated"] = true; // 见 loadConfig 里的一次性迁移
    config["taskbarFontSize"] = m_taskbarFontSize;
    config["taskbarColor"]    = m_taskbarColor;

    // 写入文件
    QString filePath = getConfigFilePath();
    QFile file(filePath);
    if (file.open(QIODevice::WriteOnly))
    {
        QJsonDocument doc(config);
        file.write(doc.toJson(QJsonDocument::Indented));
        file.close();
        qDebug() << "歌词配置已保存到:" << filePath;
    }
    else
    {
        qWarning() << "无法保存歌词配置到:" << filePath;
    }
}

void LyricsConfigManager::loadConfig()
{
    QString filePath = getConfigFilePath();
    QFile file(filePath);

    if (!file.exists())
    {
        qDebug() << "歌词配置文件不存在，使用默认值";
        return;
    }

    if (file.open(QIODevice::ReadOnly))
    {
        QByteArray data = file.readAll();
        file.close();

        QJsonDocument doc = QJsonDocument::fromJson(data);
        if (doc.isNull())
        {
            qWarning() << "歌词配置文件格式错误";
            return;
        }

        QJsonObject config = doc.object();

        // 读取横向模式配置
        if (config.contains("horizontal"))
        {
            QJsonObject horizontal = config["horizontal"].toObject();
            m_horizontalX          = horizontal["x"].toInt(m_horizontalX);
            m_horizontalY          = horizontal["y"].toInt(m_horizontalY);
            m_horizontalWidth      = horizontal["width"].toInt(m_horizontalWidth);
            m_horizontalHeight     = horizontal["height"].toInt(m_horizontalHeight);
        }

        // 读取竖向模式配置
        if (config.contains("vertical"))
        {
            QJsonObject vertical = config["vertical"].toObject();
            m_verticalX          = vertical["x"].toInt(m_verticalX);
            m_verticalY          = vertical["y"].toInt(m_verticalY);
            m_verticalWidth      = vertical["width"].toInt(m_verticalWidth);
            m_verticalHeight     = vertical["height"].toInt(m_verticalHeight);
        }

        // 读取通用配置
        m_locked      = config["locked"].toBool(m_locked);
        m_isVertical  = config["isVertical"].toBool(m_isVertical);
        m_scale       = config["scale"].toDouble(m_scale);
        m_fontSize    = config["fontSize"].toInt(m_fontSize);
        m_enabled     = config["enabled"].toBool(m_enabled);
        m_lyricsColor = config["lyricsColor"].toString(m_lyricsColor);
        m_starColor   = config["starColor"].toString(m_starColor);
        m_jumpEnabled = config["jumpEnabled"].toBool(m_jumpEnabled);
        m_taskbarEnabled  = config["taskbarEnabled"].toBool(m_taskbarEnabled);
        m_taskbarAlign    = config["taskbarAlign"].toInt(m_taskbarAlign);
        m_taskbarFontSize = config["taskbarFontSize"].toInt(m_taskbarFontSize);
        m_taskbarColor    = config["taskbarColor"].toString(m_taskbarColor);

#ifdef Q_OS_MAC
        // macOS 上菜单栏歌词贴着左边的托盘图标，默认靠左。旧配置里存的 0 是 Windows 的默认值被自动保存下来的，不是用户选的：
        // 第一次在 mac 上读到时换成 mac 的默认值（打上标记），之后用户在设置里选什么就尊重什么
        if (!config.contains("taskbarAlignMigrated"))
            m_taskbarAlign = defaultTaskbarAlign();
#endif

        qDebug() << "歌词配置已加载:" << filePath;
        emit configChanged();
    }
}

void LyricsConfigManager::resetToDefaults()
{
    // 横向模式：屏幕下方居中
    m_horizontalX      = (m_screenWidth - 600) / 2;
    m_horizontalY      = m_screenHeight - 150 - 50;
    m_horizontalWidth  = 600;
    m_horizontalHeight = 150;

    // 竖向模式：屏幕右侧居中
    m_verticalX      = m_screenWidth - 180 - 20;
    m_verticalY      = (m_screenHeight - 300) / 2;
    m_verticalWidth  = 180;
    m_verticalHeight = 300;

    // 通用
    m_locked     = false;
    m_isVertical = false;
    m_scale      = 1.0;
    m_fontSize   = 22;
    m_enabled    = true;
    m_lyricsColor.clear();
    m_starColor.clear();
    m_jumpEnabled = true;
    m_taskbarEnabled  = true; // 任务栏歌词开关（和桌面歌词一样默认打开）
    m_taskbarAlign    = defaultTaskbarAlign();
    m_taskbarFontSize = 14;
    m_taskbarColor.clear(); // 空 = 跟随封面取色

    emit configChanged();
}

// 横向模式 setters
void LyricsConfigManager::setHorizontalX(int value)
{
    if (m_horizontalX != value)
    {
        m_horizontalX = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setHorizontalY(int value)
{
    if (m_horizontalY != value)
    {
        m_horizontalY = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setHorizontalWidth(int value)
{
    if (m_horizontalWidth != value)
    {
        m_horizontalWidth = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setHorizontalHeight(int value)
{
    if (m_horizontalHeight != value)
    {
        m_horizontalHeight = value;
        emit configChanged();
    }
}

// 竖向模式 setters
void LyricsConfigManager::setVerticalX(int value)
{
    if (m_verticalX != value)
    {
        m_verticalX = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setVerticalY(int value)
{
    if (m_verticalY != value)
    {
        m_verticalY = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setVerticalWidth(int value)
{
    if (m_verticalWidth != value)
    {
        m_verticalWidth = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setVerticalHeight(int value)
{
    if (m_verticalHeight != value)
    {
        m_verticalHeight = value;
        emit configChanged();
    }
}

// 通用 setters
void LyricsConfigManager::setLocked(bool value)
{
    if (m_locked != value)
    {
        m_locked = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setIsVertical(bool value)
{
    if (m_isVertical != value)
    {
        m_isVertical = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setScale(qreal value)
{
    if (!qFuzzyCompare(m_scale, value))
    {
        m_scale = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setFontSize(int value)
{
    if (m_fontSize != value)
    {
        m_fontSize = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setEnabled(bool value)
{
    if (m_enabled != value)
    {
        m_enabled = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setLyricsColor(const QString &value)
{
    if (m_lyricsColor != value)
    {
        m_lyricsColor = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setStarColor(const QString &value)
{
    if (m_starColor != value)
    {
        m_starColor = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setJumpEnabled(bool value)
{
    if (m_jumpEnabled != value)
    {
        m_jumpEnabled = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setTaskbarEnabled(bool value)
{
    if (m_taskbarEnabled != value)
    {
        m_taskbarEnabled = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setTaskbarAlign(int value)
{
    value = qBound(0, value, 2);
    if (m_taskbarAlign != value)
    {
        m_taskbarAlign = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setTaskbarFontSize(int value)
{
    value = qBound(10, value, 22);
    if (m_taskbarFontSize != value)
    {
        m_taskbarFontSize = value;
        emit configChanged();
    }
}
void LyricsConfigManager::setTaskbarColor(const QString &value)
{
    if (m_taskbarColor != value)
    {
        m_taskbarColor = value;
        emit configChanged();
    }
}
