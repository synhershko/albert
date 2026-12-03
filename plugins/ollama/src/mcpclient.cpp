#include "mcpclient.h"
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QRegularExpression>
#include <QTimer>
#include <memory>
#include <utility>

using namespace Qt::StringLiterals;
namespace {
constexpr qsizetype maxMessage = 8 * 1024 * 1024;
QString expandEnvironment(QString value, bool resolve, QString &error)
{
    static const QRegularExpression variable(uR"(\$\{([A-Za-z_][A-Za-z0-9_]*)\})"_s);
    if (!resolve)
        return value;
    int offset = 0;
    while (true)
    {
        const auto match = variable.match(value, offset);
        if (!match.hasMatch())
            break;
        const auto replacement = qEnvironmentVariable(match.captured(1).toUtf8().constData());
        if (replacement.isEmpty())
            error = u"An environment variable referenced by the MCP configuration is unset or empty."_s;
        value.replace(match.capturedStart(), match.capturedLength(), replacement);
        offset = match.capturedStart() + replacement.size();
    }
    return value;
}
bool validHeaderValue(const QByteArray &value)
{
    for (const auto c : value)
        if ((static_cast<unsigned char>(c) < 0x20 && c != '\t') || c == 0x7f)
            return false;
    return true;
}
}

QString parseMcpConfig(const QByteArray &json, QList<McpServerConfig> &configs, bool resolve)
{
    configs.clear();
    if (json.trimmed().isEmpty())
        return {};
    QJsonParseError parseError;
    const auto doc = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()
        || !doc.object().value(u"mcpServers"_s).isObject())
        return u"Expected a JSON object containing a 'mcpServers' object."_s;
    const auto servers = doc.object().value(u"mcpServers"_s).toObject();
    for (auto it = servers.begin(); it != servers.end(); ++it)
    {
        const auto invalid = u"Invalid MCP server '%1': "_s.arg(it.key());
        if (!it.value().isObject())
            return invalid + u"expected an object."_s;
        const auto obj = it.value().toObject();
        if (obj.contains(u"enabled"_s) && !obj[u"enabled"_s].isBool())
            return invalid + u"enabled must be a boolean."_s;
        if (!obj.value(u"enabled"_s).toBool(true))
            continue;
        McpServerConfig config;
        config.name = it.key();
        QString error;
        for (const auto &key : {u"command"_s, u"url"_s, u"cwd"_s, u"bearerToken"_s, u"bearerTokenEnv"_s})
            if (obj.contains(key) && !obj[key].isString())
                return invalid + key + u" must be a string."_s;
        config.command = expandEnvironment(obj[u"command"_s].toString(), resolve, error);
        config.url = QUrl(obj[u"url"_s].toString());
        if (obj[u"command"_s].toString().isEmpty() == obj[u"url"_s].toString().isEmpty())
            return invalid + u"provide exactly one of command or url."_s;
        if (!obj[u"command"_s].toString().isEmpty())
        {
            if ((obj.contains(u"args"_s) && !obj[u"args"_s].isArray())
                || (obj.contains(u"env"_s) && !obj[u"env"_s].isObject()))
                return invalid + u"args must be an array and env must be an object."_s;
            for (const auto &arg : obj[u"args"_s].toArray())
            {
                if (!arg.isString())
                    return invalid + u"arguments must be strings."_s;
                config.arguments << expandEnvironment(arg.toString(), resolve, error);
            }
            config.workingDirectory = expandEnvironment(obj[u"cwd"_s].toString(), resolve, error);
            config.environment = QProcessEnvironment::systemEnvironment();
            const auto env = obj[u"env"_s].toObject();
            for (auto e = env.begin(); e != env.end(); ++e)
            {
                if (!e.value().isString())
                    return invalid + u"environment values must be strings."_s;
                config.environment.insert(e.key(), expandEnvironment(e.value().toString(), resolve, error));
            }
        }
        else
        {
            const auto url = config.url;
            if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasFragment()
                || (url.scheme() != u"https"_s && url.scheme() != u"http"_s))
                return invalid + u"url must be an HTTP(S) endpoint without user info or a fragment."_s;
            if (obj.contains(u"headers"_s) && !obj[u"headers"_s].isObject())
                return invalid + u"headers must be an object."_s;
            const auto headers = obj[u"headers"_s].toObject();
            static const QRegularExpression headerName(uR"(^[!#$%&'*+.^_`|~0-9A-Za-z-]+$)"_s);
            for (auto h = headers.begin(); h != headers.end(); ++h)
            {
                const auto name = h.key().toLower().toLatin1();
                if (!h.value().isString() || !headerName.match(h.key()).hasMatch()
                    || QList<QByteArray>{"host", "content-length", "content-type", "accept", "connection",
                                         "transfer-encoding", "mcp-session-id", "mcp-protocol-version"}.contains(name))
                    return invalid + u"invalid or reserved HTTP header."_s;
                const auto value = expandEnvironment(h.value().toString(), resolve, error).toUtf8();
                if (!validHeaderValue(value))
                    return invalid + u"HTTP headers cannot contain control characters."_s;
                config.headers.insert(name, value);
            }
            auto token = expandEnvironment(obj[u"bearerToken"_s].toString(), resolve, error);
            const auto tokenEnv = obj[u"bearerTokenEnv"_s].toString();
            if (!tokenEnv.isEmpty())
            {
                if (!token.isEmpty() || config.headers.contains("authorization"))
                    return invalid + u"provide only one authentication setting."_s;
                token = resolve ? qEnvironmentVariable(tokenEnv.toUtf8().constData()) : u"environment-token"_s;
                if (token.isEmpty())
                    error = u"The bearer token environment variable is unset or empty."_s;
            }
            if (!token.isEmpty())
            {
                if (config.headers.contains("authorization") || !validHeaderValue(token.toUtf8()))
                    return invalid + u"invalid or duplicate authorization."_s;
                config.headers.insert("authorization", "Bearer " + token.toUtf8());
            }
            if (!config.headers.isEmpty() && url.scheme() == u"http"_s
                && url.host() != u"localhost"_s && url.host() != u"127.0.0.1"_s && url.host() != u"::1"_s)
                return invalid + u"use HTTPS for authenticated remote servers."_s;
        }
        config.configurationError = error;
        configs.append(config);
    }
    return {};
}

McpClient::McpClient(const McpServerConfig &config, QObject *parent, int timeoutMs)
    : QObject(parent), config_(config), network_(new QNetworkAccessManager(this)), timeoutMs_(timeoutMs) {}

McpClient::~McpClient()
{
    if (!process_)
        return;
    process_->disconnect(this);
    process_->setParent(nullptr);
    if (process_->state() == QProcess::NotRunning)
        process_->deleteLater();
    else
    {
        // Reap asynchronously: QProcess's destructor otherwise blocks the UI waiting for exit.
        auto *process = process_;
        connect(process, &QProcess::finished, process, &QObject::deleteLater);
        process->closeWriteChannel();
        QTimer::singleShot(250, process, [process] { process->terminate(); });
        QTimer::singleShot(1250, process, [process] { process->kill(); });
    }
}

void McpClient::start(Callback callback)
{
    if (!config_.configurationError.isEmpty())
        return callback({}, config_.configurationError);
    if (config_.command.isEmpty())
        return initialize(std::move(callback));
    process_ = new QProcess(this);
    process_->setProcessEnvironment(config_.environment);
    process_->setWorkingDirectory(config_.workingDirectory);
    // Discard server diagnostics: they may contain tokens or tool data.
    process_->setStandardErrorFile(QProcess::nullDevice());
    auto startup = std::make_shared<Callback>(std::move(callback));
    auto *timer = new QTimer(this);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [this, startup] {
        fail(u"MCP process startup timed out."_s);
        if (*startup) { auto cb = std::move(*startup); cb({}, failure_); }
    });
    timer->start(timeoutMs_);
    connect(process_, &QProcess::started, this, [this, startup, timer] {
        timer->stop();
        if (*startup) initialize(std::move(*startup));
    });
    connect(process_, &QProcess::errorOccurred, this, [this, startup, timer](QProcess::ProcessError) {
        timer->stop();
        fail(u"MCP process failed. Check the executable, arguments and environment."_s);
        if (*startup) { auto cb = std::move(*startup); cb({}, failure_); }
    });
    connect(process_, &QProcess::finished, this, [this] {
        fail(u"MCP process exited."_s);
    });
    connect(process_, &QProcess::readyReadStandardOutput, this, [this] {
        buffer_ += process_->readAllStandardOutput();
        if (buffer_.size() > maxMessage)
            return fail(u"MCP response exceeded the size limit."_s);
        qsizetype end;
        while ((end = buffer_.indexOf('\n')) >= 0)
        {
            const auto line = buffer_.left(end).trimmed();
            buffer_.remove(0, end + 1);
            if (!line.isEmpty()) receive(line);
        }
    });
    process_->start(config_.command, config_.arguments);
}

void McpClient::initialize(Callback callback)
{
    request(u"initialize"_s, {{u"protocolVersion"_s, u"2025-06-18"_s},
                             {u"capabilities"_s, QJsonObject{}},
                             {u"clientInfo"_s, QJsonObject{{u"name"_s, u"albert-ollama"_s}, {u"version"_s, u"0.1"_s}}}},
            [this, callback = std::move(callback)](const QJsonObject &result, const QString &error) {
        if (!error.isEmpty()) return callback({}, error);
        const auto version = result[u"protocolVersion"_s].toString();
        if (version != u"2025-06-18"_s && version != u"2025-03-26"_s && version != u"2024-11-05"_s)
            return callback({}, u"MCP server negotiated an unsupported protocol version."_s);
        protocol_ = version.toLatin1();
        send({{u"jsonrpc"_s, u"2.0"_s}, {u"method"_s, u"notifications/initialized"_s}},
             [callback, result](const QString &e) { callback(result, e); });
    });
}

void McpClient::request(const QString &method, const QJsonObject &params, Callback callback)
{
    if (!failure_.isEmpty()) return callback({}, failure_);
    const auto id = QString::number(++nextId_);
    auto *timer = new QTimer(this);
    timer->setSingleShot(true);
    pending_.insert(id, {std::move(callback), timer});
    connect(timer, &QTimer::timeout, this, [this] { fail(u"MCP request timed out."_s); });
    timer->start(timeoutMs_);
    send({{u"jsonrpc"_s, u"2.0"_s}, {u"id"_s, id}, {u"method"_s, method}, {u"params"_s, params}});
}

void McpClient::send(const QJsonObject &message, std::function<void(const QString &)> sent)
{
    const auto data = QJsonDocument(message).toJson(QJsonDocument::Compact);
    if (process_)
    {
        if (process_->write(data + '\n') < 0)
            fail(u"Could not write to the MCP process."_s);
        if (sent) sent(failure_);
        return;
    }
    QNetworkRequest request(config_.url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    for (auto h = config_.headers.begin(); h != config_.headers.end(); ++h)
        request.setRawHeader(h.key(), h.value());
    request.setHeader(QNetworkRequest::ContentTypeHeader, u"application/json"_s);
    request.setRawHeader("Accept", "application/json, text/event-stream");
    if (!session_.isEmpty()) request.setRawHeader("Mcp-Session-Id", session_);
    if (!protocol_.isEmpty()) request.setRawHeader("MCP-Protocol-Version", protocol_);
    request.setTransferTimeout(timeoutMs_);
    auto *reply = network_->post(request, data);
    auto *deadline = new QTimer(reply);
    deadline->setSingleShot(true);
    connect(deadline, &QTimer::timeout, reply, &QNetworkReply::abort);
    deadline->start(timeoutMs_);
    struct Stream { QByteArray buffer, event; qsizetype bytes = 0; bool matched = false; };
    auto stream = std::make_shared<Stream>();
    const auto id = message[u"id"_s].toString();
    const bool expectsResponse = message.contains(u"method"_s) && message.contains(u"id"_s);
    const bool initializing = message[u"method"_s] == u"initialize"_s;
    const auto consume = [this, reply, stream, id, expectsResponse, initializing] {
        if (stream->matched) return;
        const auto bytes = reply->isOpen() ? reply->readAll() : QByteArray{};
        stream->bytes += bytes.size();
        if (stream->bytes > maxMessage)
        {
            fail(u"MCP response exceeded the size limit."_s);
            reply->abort();
            return;
        }
        stream->buffer += bytes;
        if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200)
            return;
        if (initializing)
            session_ = reply->rawHeader("Mcp-Session-Id");
        if (!reply->rawHeader("Content-Type").toLower().startsWith("text/event-stream"))
            return;
        qsizetype end;
        while ((end = stream->buffer.indexOf('\n')) >= 0)
        {
            auto line = stream->buffer.left(end);
            stream->buffer.remove(0, end + 1);
            if (line.endsWith('\r')) line.chop(1);
            if (line.isEmpty() && !stream->event.isEmpty())
            {
                auto event = std::exchange(stream->event, {});
                receive(event);
                if (expectsResponse && !pending_.contains(id))
                {
                    stream->matched = true;
                    reply->abort(); // Do not wait for an SSE connection to close after the result.
                    return;
                }
            }
            else if (line.startsWith("data:"))
            {
                auto value = line.mid(5);
                if (value.startsWith(' ')) value.remove(0, 1);
                stream->event += value + '\n';
            }
        }
    };
    connect(reply, &QNetworkReply::readyRead, this, consume);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, stream, id, expectsResponse, consume, sent = std::move(sent)] {
        consume();
        reply->deleteLater();
        if (stream->matched) return;
        const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 401 || status == 403)
        {
            authenticationRequired_ = true;
            static const QRegularExpression metadata(uR"re(resource_metadata\s*=\s*"([^"]+)")re"_s,
                                                    QRegularExpression::CaseInsensitiveOption);
            resourceMetadata_ = QUrl(metadata.match(QString::fromUtf8(reply->rawHeader("WWW-Authenticate")))
                                         .captured(1));
        }
        QString error;
        if (reply->error() != QNetworkReply::NoError || status < 200 || status >= 300)
            error = status == 401 || status == 403 ? u"Authentication required."_s
                  : status == 404 ? u"MCP endpoint or session unavailable. Open a new preview to reconnect."_s
                  : u"MCP HTTP request failed (status %1)."_s.arg(status);
        else if (expectsResponse)
        {
            if (reply->rawHeader("Content-Type").toLower().startsWith("application/json"))
                receive(stream->buffer);
            if (pending_.contains(id))
                error = u"MCP HTTP response did not contain the matching JSON-RPC result."_s;
        }
        if (!error.isEmpty()) fail(error);
        if (sent) sent(error);
    });
}

void McpClient::receive(const QByteArray &data)
{
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(data, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()
        || doc.object()[u"jsonrpc"_s] != u"2.0"_s)
        return fail(u"Invalid MCP JSON-RPC message."_s);
    const auto message = doc.object();
    if (message.contains(u"method"_s))
    {
        if (!message.contains(u"id"_s)) return; // Notifications never consume pending responses.
        QJsonObject response{{u"jsonrpc"_s, u"2.0"_s}, {u"id"_s, message[u"id"_s]}};
        if (message[u"method"_s] == u"ping"_s)
            response.insert(u"result"_s, QJsonObject{});
        else
            response.insert(u"error"_s, QJsonObject{{u"code"_s, -32601}, {u"message"_s, u"Method not supported"_s}});
        return send(response);
    }
    const auto id = message[u"id"_s].toString();
    if (!pending_.contains(id)) return;
    if (message[u"error"_s].isObject())
        return finish(id, {}, u"MCP JSON-RPC error %1."_s.arg(message[u"error"_s].toObject()[u"code"_s].toInt()));
    if (!message[u"result"_s].isObject())
        return finish(id, {}, u"MCP result must be an object."_s);
    finish(id, message[u"result"_s].toObject(), {});
}

void McpClient::finish(const QString &id, const QJsonObject &result, const QString &error)
{
    if (!pending_.contains(id)) return;
    auto pending = pending_.take(id);
    pending.timer->stop();
    pending.timer->deleteLater();
    pending.callback(result, error);
}

void McpClient::fail(const QString &error)
{
    failure_ = error;
    const auto ids = pending_.keys();
    for (const auto &id : ids) finish(id, {}, error);
}

void McpTools::start(const QList<McpServerConfig> &configs, std::function<void(const QString &)> ready)
{
    configs_ = configs;
    ready_ = std::move(ready);
    if (configs_.isEmpty()) return std::exchange(ready_, {})({});
    for (int index = 0; index < configs_.size(); ++index)
        discovering_.insert(index, new McpClient(configs_[index], this));
    discoveryTimer_ = new QTimer(this);
    discoveryTimer_->setSingleShot(true);
    connect(discoveryTimer_, &QTimer::timeout, this, [this] {
        const auto pending = discovering_;
        for (auto it = pending.begin(); it != pending.end(); ++it)
        {
            disconnectServer(it.value(), it.key(), u"MCP connection or tool discovery timed out. Ask again to retry."_s);
            finishDiscovery(it.key());
        }
    });
    discoveryTimer_->start(discoveryTimeoutMs_);
    reportProgress();
    const auto pending = discovering_;
    for (auto it = pending.begin(); it != pending.end(); ++it)
    {
        const auto index = it.key();
        auto *client = it.value();
        client->start([this, client, index](const QJsonObject &result, const QString &error) {
            if (!discovering_.contains(index)) return;
            if (!error.isEmpty())
            {
                disconnectServer(client, index, error);
                return finishDiscovery(index);
            }
            if (!result[u"capabilities"_s].toObject().contains(u"tools"_s)) return finishDiscovery(index);
            listTools(client, index);
        });
    }
}

void McpTools::reportProgress()
{
    QStringList names;
    for (auto it = discovering_.begin(); it != discovering_.end(); ++it)
        names << configs_[it.key()].name;
    emit discoveryProgress(names);
}

void McpTools::finishDiscovery(int index)
{
    if (!discovering_.remove(index)) return;
    cursors_.remove(index);
    reportProgress();
    if (discovering_.isEmpty() && ready_)
    {
        discoveryTimer_->stop();
        std::exchange(ready_, {})({});
    }
}

void McpTools::listTools(McpClient *client, int index, const QString &cursor)
{
    QJsonObject params;
    if (!cursor.isEmpty()) params.insert(u"cursor"_s, cursor);
    client->request(u"tools/list"_s, params, [this, client, index](const QJsonObject &result, const QString &error) {
        if (!discovering_.contains(index)) return;
        const auto prefix = configs_[index].name + u": "_s;
        const auto failed = [this, client, index](const QString &reason) {
            disconnectServer(client, index, reason);
            finishDiscovery(index);
        };
        if (!error.isEmpty()) return failed(error);
        if (!result[u"tools"_s].isArray()) return failed(u"Invalid MCP tool list."_s);
        for (const auto &value : result[u"tools"_s].toArray())
        {
            const auto tool = value.toObject();
            const auto name = tool[u"name"_s].toString();
            if (name.isEmpty() || !tool[u"inputSchema"_s].isObject() || tools_.size() >= 1024)
                return failed(u"Invalid or oversized MCP tool list."_s);
            // Stable within a preview, bounded, and collision-free even for unusual server/tool names.
            const auto alias = u"mcp_%1_%2"_s.arg(index).arg(nextToolId_++);
            routes_.insert(alias, {client, name, index});
            tools_.append(QJsonObject{{u"type"_s, u"function"_s}, {u"function"_s, QJsonObject{
                {u"name"_s, alias}, {u"description"_s, prefix + name + u" — "_s + tool[u"description"_s].toString()},
                {u"parameters"_s, tool[u"inputSchema"_s]}}}});
        }
        const auto next = result[u"nextCursor"_s].toString();
        if (next.isEmpty()) return finishDiscovery(index);
        if (cursors_[index].contains(next) || cursors_[index].size() >= 100)
            return failed(u"MCP tool pagination did not terminate."_s);
        cursors_[index].insert(next);
        listTools(client, index, next);
    });
}

void McpTools::call(const QString &name, const QJsonObject &arguments, McpClient::Callback callback)
{
    const auto route = routes_.constFind(name);
    if (route == routes_.cend()) return callback({}, u"Unknown MCP tool requested by the model."_s);
    const auto target = *route;
    target.client->request(u"tools/call"_s, {{u"name"_s, target.name}, {u"arguments"_s, arguments}},
                          [this, target, callback = std::move(callback)](const QJsonObject &result, const QString &error) {
        if (!error.isEmpty()) disconnectServer(target.client, target.index, error);
        callback(result, error);
    });
}

void McpTools::disconnectServer(McpClient *client, int index, const QString &error)
{
    disconnected_.append({configs_[index], error, client->authenticationRequired(), client->resourceMetadata()});
    for (qsizetype i = tools_.size(); i-- > 0;)
    {
        const auto name = tools_[i].toObject()[u"function"_s].toObject()[u"name"_s].toString();
        if (routes_.value(name).client == client)
        {
            tools_.removeAt(i);
            routes_.remove(name);
        }
    }
    client->deleteLater();
    emit serversChanged();
}

QString McpTools::resultText(const QJsonObject &result)
{
    QStringList parts;
    if (result[u"isError"_s].toBool()) parts << u"Tool error:"_s;
    for (const auto &content : result[u"content"_s].toArray())
    {
        const auto block = content.toObject();
        if (block[u"type"_s] == u"text"_s) parts << block[u"text"_s].toString();
        else if (block[u"type"_s] == u"resource"_s && block[u"resource"_s].toObject()[u"text"_s].isString())
            parts << block[u"resource"_s].toObject()[u"text"_s].toString();
        else parts << u"[Non-text MCP content omitted]"_s;
    }
    if (result[u"structuredContent"_s].isObject())
        parts << QString::fromUtf8(QJsonDocument(result[u"structuredContent"_s].toObject()).toJson(QJsonDocument::Compact));
    return parts.join(u'\n');
}
