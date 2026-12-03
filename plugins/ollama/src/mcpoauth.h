#pragma once
#include <QJsonObject>
#include <QObject>
#include <QUrl>
#include <functional>

class QNetworkAccessManager;
class QTcpServer;
class QTimer;

// Owned by the plugin, so switching focus to the browser does not cancel login.
class McpOAuth : public QObject
{
    Q_OBJECT
public:
    McpOAuth(const QUrl &resource, const QString &credentialFile, QObject *parent = nullptr);
    void prepare(std::function<void(const QByteArray &)>);
    void authenticate(const QUrl &resourceMetadata = {});
    bool busy() const { return busy_; }
    bool hasToken() const;
    QString status() const { return status_; }
    void invalidateToken();
    void browserFailed();

signals:
    void changed();
    void openBrowser(const QUrl &url);

private:
    using JsonCallback = std::function<void(const QJsonObject &, const QString &)>;
    void jsonRequest(const QUrl &, const QByteArray &body, const QByteArray &contentType, JsonCallback);
    void discoverIssuer(const QUrl &);
    void registerClient(const QJsonObject &);
    void authorize();
    void exchange(const QString &code);
    bool acceptTokens(const QJsonObject &);
    void finish(const QString &status);
    void save();
    QUrl resource_;
    QString credentialFile_;
    QNetworkAccessManager *network_;
    QTcpServer *listener_;
    QTimer *deadline_;
    QJsonObject credentials_;
    QString redirect_, state_, verifier_, status_, scope_;
    QUrl authorizationEndpoint_;
    bool busy_ = false;
    quint64 generation_ = 0;
};
