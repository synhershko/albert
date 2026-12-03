#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QSet>
#include <QProcessEnvironment>
#include <QUrl>
#include <functional>

class QNetworkAccessManager;
class QProcess;
class QTimer;

struct McpServerConfig
{
    QString name;
    QString command;
    QStringList arguments;
    QString workingDirectory;
    QProcessEnvironment environment;
    QUrl url;
    QMap<QByteArray, QByteArray> headers;
    QString configurationError;
};

// Validation does not resolve secrets; resolution happens when a preview starts.
QString parseMcpConfig(const QByteArray &, QList<McpServerConfig> &, bool resolveEnvironment = true);

class McpClient : public QObject
{
public:
    using Callback = std::function<void(const QJsonObject &, const QString &)>;
    explicit McpClient(const McpServerConfig &, QObject *parent = nullptr, int timeoutMs = 120000);
    ~McpClient() override;
    void start(Callback);
    void request(const QString &method, const QJsonObject &params, Callback);
    bool authenticationRequired() const { return authenticationRequired_; }
    const QUrl &resourceMetadata() const { return resourceMetadata_; }

private:
    void initialize(Callback);
    void send(const QJsonObject &, std::function<void(const QString &)> sent = {});
    void receive(const QByteArray &);
    void finish(const QString &id, const QJsonObject &, const QString &error);
    void fail(const QString &error);

    struct Pending { Callback callback; QTimer *timer; };
    McpServerConfig config_;
    QProcess *process_ = nullptr;
    QNetworkAccessManager *network_;
    QMap<QString, Pending> pending_;
    QByteArray buffer_, session_, protocol_;
    QString failure_;
    int nextId_ = 0;
    int timeoutMs_;
    bool authenticationRequired_ = false;
    QUrl resourceMetadata_;
};

// A preview owns a bridge: closing it cancels network work and stops local servers.
class McpTools : public QObject
{
    Q_OBJECT
public:
    struct DisconnectedServer {
        McpServerConfig config;
        QString error;
        bool authenticationRequired;
        QUrl resourceMetadata;
    };
    explicit McpTools(QObject *parent = nullptr, int discoveryTimeoutMs = 5000)
        : QObject(parent), discoveryTimeoutMs_(discoveryTimeoutMs) {}
    void start(const QList<McpServerConfig> &, std::function<void(const QString &)>);
    const QJsonArray &tools() const { return tools_; }
    void call(const QString &name, const QJsonObject &arguments, McpClient::Callback);
    static QString resultText(const QJsonObject &);
    const QList<DisconnectedServer> &disconnectedServers() const { return disconnected_; }

signals:
    void serversChanged();
    void discoveryProgress(const QStringList &pendingServers);

private:
    void finishDiscovery(int index);
    void reportProgress();
    void listTools(McpClient *, int index, const QString &cursor = {});
    void disconnectServer(McpClient *, int index, const QString &error);
    struct Route { McpClient *client; QString name; int index; };
    QList<McpServerConfig> configs_;
    QMap<QString, Route> routes_;
    QJsonArray tools_;
    QMap<int, QSet<QString>> cursors_;
    QMap<int, McpClient *> discovering_;
    QTimer *discoveryTimer_ = nullptr;
    int discoveryTimeoutMs_;
    int nextToolId_ = 0;
    std::function<void(const QString &)> ready_;
    QList<DisconnectedServer> disconnected_;
};
