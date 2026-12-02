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
};

// A preview owns a bridge: closing it cancels network work and stops local servers.
class McpTools : public QObject
{
public:
    explicit McpTools(QObject *parent = nullptr) : QObject(parent) {}
    void start(const QList<McpServerConfig> &, std::function<void(const QString &)>);
    const QJsonArray &tools() const { return tools_; }
    void call(const QString &name, const QJsonObject &arguments, McpClient::Callback);
    static QString resultText(const QJsonObject &);

private:
    void startNext(int index);
    void listTools(McpClient *, int index, const QString &cursor = {});
    struct Route { McpClient *client; QString name; };
    QList<McpServerConfig> configs_;
    QMap<QString, Route> routes_;
    QJsonArray tools_;
    QSet<QString> cursors_;
    std::function<void(const QString &)> ready_;
};
