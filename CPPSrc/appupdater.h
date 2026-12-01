#ifndef APPUPDATER_H
#define APPUPDATER_H

#include <QObject>
#include <QString>
#include <QNetworkReply>
#include <functional>

class QNetworkAccessManager;
class QFile;

// 应用自动更新
// 检查更新通过 ApiClient 完成；下载与安装保留独立的 QNetworkAccessManager
class AppUpdater : public QObject
{
    Q_OBJECT

    // QML 可读属性
    Q_PROPERTY(QString currentVersion READ currentVersion CONSTANT)
    Q_PROPERTY(QString latestVersion READ latestVersion NOTIFY updateInfoChanged)
    Q_PROPERTY(QString releaseNotes READ releaseNotes NOTIFY updateInfoChanged)
    Q_PROPERTY(bool updateAvailable READ updateAvailable NOTIFY updateInfoChanged)
    Q_PROPERTY(double downloadProgress READ downloadProgress NOTIFY downloadProgressChanged)
    Q_PROPERTY(bool downloading READ downloading NOTIFY downloadingChanged)
    // 正在检查更新（请求在途）
    Q_PROPERTY(bool checking READ checking NOTIFY checkingChanged)

public:
    explicit AppUpdater(QObject *parent = nullptr);
    ~AppUpdater();

    QString currentVersion() const;
    QString latestVersion() const;
    QString releaseNotes() const;
    bool updateAvailable() const;
    double downloadProgress() const;
    bool downloading() const;
    bool checking() const { return m_checking; }

    // QML 可调用方法
    Q_INVOKABLE void checkForUpdate();
    Q_INVOKABLE void downloadUpdate();
    Q_INVOKABLE void installUpdate();
    Q_INVOKABLE void cancelDownload();

signals:
    void updateInfoChanged();
    void downloadProgressChanged();
    void downloadingChanged();
    void checkingChanged();
    void checkFinished(bool hasUpdate);
    void checkFailed(const QString &error);
    void downloadFinished();
    void downloadFailed(const QString &error);
    void installStarted();

private slots:
    void onDownloadProgress(qint64 bytesReceived, qint64 bytesTotal);
    void onDownloadFinished();

private:
    static int compareVersions(const QString &v1, const QString &v2);

    // 仅用于文件下载（流式 + 进度）
    QNetworkAccessManager *m_downloadManager;
    QNetworkReply *m_downloadReply = nullptr;
    QFile *m_downloadFile          = nullptr;
    QString m_downloadedFilePath;

    // 版本信息
    QString m_currentVersion;
    QString m_latestVersion;
    QString m_releaseNotes;
    QString m_downloadUrl;
    QString m_fileMd5;
    bool m_updateAvailable = false;

    double m_downloadProgress = 0.0;
    bool m_downloading        = false;

    bool m_checking = false;

    QString m_checkUrl;
};

#endif // APPUPDATER_H
