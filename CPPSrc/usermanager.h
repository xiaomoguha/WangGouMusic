#ifndef USERMANAGER_H
#define USERMANAGER_H

#include <QObject>
#include <QJsonObject>
#include <QString>
#include <QSettings>
#include <QVariantMap>
#include <functional>

// 用户登录 / Token 管理 / 歌单获取
// 内部已迁移到 ApiClient 单例。Q_INVOKABLE 与信号保持不变。
class UserManager : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool isLoggedIn READ isLoggedIn NOTIFY loginStatusChanged)
    Q_PROPERTY(QString nickname READ nickname NOTIFY userInfoUpdated)
    Q_PROPERTY(QString avatarUrl READ avatarUrl NOTIFY userInfoUpdated)
    Q_PROPERTY(QString userid READ userid NOTIFY userInfoUpdated)
    Q_PROPERTY(QString token READ token NOTIFY userInfoUpdated)  // 设置页「同步到服务器」推送给 serverAdmin 用
    Q_PROPERTY(bool isVip READ isVip NOTIFY userInfoUpdated)
    Q_PROPERTY(bool isLoading READ isLoading NOTIFY isLoadingChanged)
    // 最近一次退出是否用户主动（false = 被服务端踢下线，UI 弹登录窗引导重登）
    Q_PROPERTY(bool manualLogout READ manualLogout NOTIFY loginStatusChanged)

public:
    explicit UserManager(QObject *parent = nullptr);

    bool isLoggedIn() const;
    bool manualLogout() const { return m_manualLogout; }
    QString nickname() const;
    QString avatarUrl() const;
    QString userid() const;
    QString token() const;
    bool isVip() const;
    bool isLoading() const;

    Q_INVOKABLE void login(const QString &username, const QString &password);
    Q_INVOKABLE void sendCaptcha(const QString &mobile);
    Q_INVOKABLE void loginByPhone(const QString &mobile, const QString &code);
    // 二维码登录：获取二维码 key + base64 图片（imgBase64 不含 data: 前缀）
    Q_INVOKABLE void fetchQrKey();
    // 轮询扫码状态：status 0过期/1等待/2待确认/4授权成功（成功时自动完成登录并发 loginSuccess）
    Q_INVOKABLE void checkQrStatus(const QString &key);
    Q_INVOKABLE void refreshToken();
    Q_INVOKABLE void logout();
    Q_INVOKABLE void fetchUserDetail();
    Q_INVOKABLE void fetchUserPlaylist(int page = 1, int pagesize = 30);
    Q_INVOKABLE void fetchPlaylistDetail(const QString &globalCollectionId, int page = 1, int pagesize = 30);

    // 缓存
    Q_INVOKABLE QVariantMap loadCachedPlaylists();
    Q_INVOKABLE QVariantMap loadCachedPlaylistDetail(const QString &globalCollectionId);
    Q_INVOKABLE void cacheUserDetail(const QVariantMap &data);
    Q_INVOKABLE QVariantMap loadCachedUserDetail();
    // 听歌等级/累计时长查询（只读展示；时长同步由 ListenTimeReporter 负责，同步成功后用它刷新界面）
    Q_INVOKABLE void fetchGradeInfo();
    void publishGradeInfo(const QVariantMap &data);
    // 登录设备列表（= 正版 App 的「账号与设备管理」），只读查询，踢下线暂不做
    Q_INVOKABLE void fetchLoginDevices();

signals:
    void loginStatusChanged();
    void userInfoUpdated();
    void isLoadingChanged();
    void loginSuccess();
    void loginFailed(const QString &error);
    void captchaSent(bool success, const QString &msg);
    void qrKeyReady(const QString &key, const QString &imgBase64);
    void qrStatusReady(int status);  // 0过期/1等待/2待确认/4授权成功
    void qrKeyFailed(const QString &error);
    void tokenRefreshResult(bool success);
    void userDetailReceived(const QVariantMap &data);
    void gradeInfoReceived(const QVariantMap &data);
    void loginDevicesReceived(const QVariantList &devices);  // data.li[]：app/dev/loc/t/mid
    void loginDevicesFailed(const QString &error);
    void userPlaylistReceived(const QVariantMap &data);
    void playlistDetailReceived(const QVariantMap &data);

private slots:
    // ApiClient 检测到 20018（登录态被吊销）：清登录态并通知 UI 引导重新登录
    void onTokenKicked();

private:
    void setIsLoading(bool loading);
    void saveToSettings();
    void loadFromSettings();
    void clearSettings();
    void syncTokenToApiClient() const;

    QString getCacheDir() const;
    void ensureCacheDir() const;
    void writeCacheFile(const QString &fileName, const QJsonDocument &doc) const;
    QJsonDocument readCacheFile(const QString &fileName) const;

    // 内部：POST 一组 form 参数，响应作为 QJsonObject 回调
    void postForm(
        const QString &path, const QList<QPair<QString, QString>> &params, std::function<void(QJsonObject)> onSuccess,
        std::function<void(QString, int)> onError, int timeoutMs = 10000
    );

    QSettings m_settings{"WangGouMusic", "UserConfig"};

    QString m_token;
    QString m_userid;
    QString m_nickname;
    QString m_avatarUrl;
    bool m_isVip     = false;
    bool m_isLoading = false;
    // true = 用户主动退出登录（UI 不弹登录窗）；被踢（20018）时为 false，UI 引导重登
    bool m_manualLogout = false;
};

#endif // USERMANAGER_H
