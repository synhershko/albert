#include "mcpoauth.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrlQuery>
#include <memory>

using namespace Qt::StringLiterals;
namespace {
bool safeUrl(const QUrl &url)
{
    return url.isValid() && !url.host().isEmpty() && url.userInfo().isEmpty() && !url.hasFragment()
        && (url.scheme() == u"https" || (url.scheme() == u"http"
            && (url.host() == u"127.0.0.1" || url.host() == u"localhost" || url.host() == u"::1")));
}
QString nonce()
{
    QByteArray bytes;
    for (int i = 0; i < 8; ++i)
    {
        const auto n = QRandomGenerator::system()->generate();
        bytes.append(reinterpret_cast<const char *>(&n), sizeof(n));
    }
    return QString::fromLatin1(bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}
QByteArray form(const QList<QPair<QString, QString>> &items)
{
    QByteArray result;
    for (const auto &[key, value] : items)
    {
        if (!result.isEmpty()) result += '&';
        result += QUrl::toPercentEncoding(key) + '=' + QUrl::toPercentEncoding(value);
    }
    return result;
}
}

McpOAuth::McpOAuth(const QUrl &resource, const QString &credentialFile, QObject *parent)
    : QObject(parent), resource_(resource), credentialFile_(credentialFile),
      network_(new QNetworkAccessManager(this)), listener_(new QTcpServer(this)), deadline_(new QTimer(this))
{
    QFile file(credentialFile_);
    if (file.open(QIODevice::ReadOnly))
    {
        const auto saved = QJsonDocument::fromJson(file.readAll()).object();
        if (saved[u"resource"_s].toString() == resource_.toString(QUrl::FullyEncoded))
            credentials_ = saved;
    }
    deadline_->setSingleShot(true);
    connect(deadline_, &QTimer::timeout, this, [this] { finish(tr("Authentication timed out. Try again.")); });
    connect(listener_, &QTcpServer::newConnection, this, [this] {
        while (listener_->hasPendingConnections())
        {
            auto *socket = listener_->nextPendingConnection();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            QTimer::singleShot(10000, socket, &QTcpSocket::disconnectFromHost);
            connect(socket, &QTcpSocket::readyRead, this, [this, socket, bytes = QByteArray()]() mutable {
                bytes += socket->readAll();
                if (bytes.size() > 16384) { socket->disconnectFromHost(); return; }
                if (!bytes.contains("\r\n\r\n")) return;
                const auto line = bytes.left(bytes.indexOf("\r\n")).split(' ');
                const QUrl callback = line.size() == 3 ? QUrl::fromEncoded(line[1]) : QUrl();
                const QUrlQuery query(callback);
                const bool valid = busy_ && line.value(0) == "GET" && callback.path() == u"/callback"
                    && !state_.isEmpty() && query.allQueryItemValues(u"state"_s).size() == 1
                    && query.queryItemValue(u"state"_s, QUrl::FullyDecoded) == state_;
                const QByteArray body = valid ? "Authentication received. You can return to Albert."
                                              : "Invalid authentication callback.";
                socket->write(QByteArray(valid ? "HTTP/1.1 200 OK\r\n" : "HTTP/1.1 400 Bad Request\r\n")
                    + "Content-Type: text/plain\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: "
                    + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                socket->disconnectFromHost();
                if (!valid) return;
                state_.clear();
                listener_->close();
                if (query.hasQueryItem(u"error"_s)) return finish(tr("Authentication was denied. Try again."));
                const auto code = query.queryItemValue(u"code"_s, QUrl::FullyDecoded);
                if (code.isEmpty()) return finish(tr("Authentication did not return a code."));
                if (query.hasQueryItem(u"iss"_s)
                    && query.queryItemValue(u"iss"_s, QUrl::FullyDecoded) != credentials_[u"issuer"_s].toString())
                    return finish(tr("Authentication issuer did not match."));
                exchange(code);
            });
        }
    });
}

bool McpOAuth::hasToken() const
{
    return !credentials_[u"access_token"_s].toString().isEmpty()
        && credentials_[u"expires_at"_s].toDouble() > QDateTime::currentSecsSinceEpoch() + 60;
}

void McpOAuth::invalidateToken()
{
    credentials_.remove(u"access_token"_s);
    status_.clear();
    save();
}

void McpOAuth::browserFailed()
{
    finish(tr("Could not open your browser. Try again."));
}

void McpOAuth::jsonRequest(const QUrl &url, const QByteArray &body, const QByteArray &contentType, JsonCallback callback)
{
    if (!safeUrl(url)) return callback({}, tr("OAuth requires HTTPS (or a local loopback server)."));
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setTransferTimeout(30000);
    request.setRawHeader("Accept", "application/json");
    if (!contentType.isEmpty()) request.setRawHeader("Content-Type", contentType);
    auto *reply = body.isEmpty() ? network_->get(request) : network_->post(request, body);
    auto *timer = new QTimer(reply);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, reply, &QNetworkReply::abort);
    timer->start(30000);
    auto bytes = std::make_shared<QByteArray>();
    connect(reply, &QNetworkReply::readyRead, this, [reply, bytes] {
        *bytes += reply->readAll();
        if (bytes->size() > 1024 * 1024) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, bytes, generation = generation_, callback = std::move(callback)] {
        reply->deleteLater();
        if (generation != generation_) return;
        const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError || status < 200 || status >= 300)
            return callback({}, tr("OAuth request failed (status %1).").arg(status));
        QJsonParseError error;
        const auto document = QJsonDocument::fromJson(*bytes, &error);
        if (error.error != QJsonParseError::NoError || !document.isObject())
            return callback({}, tr("Invalid OAuth response."));
        callback(document.object(), {});
    });
}

void McpOAuth::prepare(std::function<void(const QByteArray &)> callback)
{
    if (hasToken()) return callback(credentials_[u"access_token"_s].toString().toUtf8());
    if (busy_ || credentials_[u"refresh_token"_s].toString().isEmpty()) return callback({});
    busy_ = true;
    jsonRequest(QUrl(credentials_[u"token_endpoint"_s].toString()),
                form({{u"grant_type"_s, u"refresh_token"_s},
                      {u"refresh_token"_s, credentials_[u"refresh_token"_s].toString()},
                      {u"client_id"_s, credentials_[u"client_id"_s].toString()},
                      {u"resource"_s, resource_.toString(QUrl::FullyEncoded)}}),
                "application/x-www-form-urlencoded", [this, callback](const QJsonObject &tokens, const QString &error) {
        const bool ok = error.isEmpty() && acceptTokens(tokens);
        finish(ok ? tr("Authenticated. Available on the next question.") : tr("Session expired. Authenticate again."));
        callback(ok ? credentials_[u"access_token"_s].toString().toUtf8() : QByteArray());
    });
}

void McpOAuth::authenticate(const QUrl &resourceMetadata)
{
    if (busy_) return;
    busy_ = true;
    status_ = tr("Connecting for authentication…");
    emit changed();
    deadline_->start(180000);
    // Never reuse an old token after the resource server has rejected it.
    credentials_.remove(u"access_token"_s);
    scope_.clear();
    auto metadata = resourceMetadata;
    if (metadata.isEmpty())
    {
        metadata = resource_;
        metadata.setPath(u"/.well-known/oauth-protected-resource"_s + resource_.path());
        metadata.setQuery(QString());
    }
    jsonRequest(metadata, {}, {}, [this, resourceMetadata](const QJsonObject &result, const QString &error) {
        if (!busy_) return;
        if (!error.isEmpty())
        {
            // Older MCP servers publish only authorization-server metadata at their origin.
            if (!resourceMetadata.isEmpty()) return finish(error);
            auto issuer = resource_;
            issuer.setPath(QString());
            issuer.setQuery(QString());
            return discoverIssuer(issuer);
        }
        if (QUrl(result[u"resource"_s].toString()) != resource_)
            return finish(tr("OAuth metadata does not match this MCP server."));
        QStringList scopes;
        for (const auto &scope : result[u"scopes_supported"_s].toArray())
            if (scope.isString()) scopes << scope.toString();
        scope_ = scopes.join(u' ');
        const auto servers = result[u"authorization_servers"_s].toArray();
        if (servers.isEmpty()) return finish(tr("This MCP server does not advertise browser authentication."));
        discoverIssuer(QUrl(servers.first().toString()));
    });
}

void McpOAuth::discoverIssuer(const QUrl &issuer)
{
    if (!safeUrl(issuer) || issuer.hasQuery()) return finish(tr("Invalid OAuth issuer."));
    auto url = issuer;
    const auto path = issuer.path() == u"/" ? QString() : issuer.path();
    url.setPath(u"/.well-known/oauth-authorization-server"_s + path);
    jsonRequest(url, {}, {}, [this, issuer](const QJsonObject &metadata, const QString &error) {
        if (!busy_) return;
        if (!error.isEmpty()) return finish(error);
        if (QUrl(metadata[u"issuer"_s].toString()) != issuer
            || !metadata[u"code_challenge_methods_supported"_s].toArray().contains(u"S256"_s))
            return finish(tr("OAuth server metadata is invalid or does not support PKCE."));
        registerClient(metadata);
    });
}

void McpOAuth::registerClient(const QJsonObject &metadata)
{
    authorizationEndpoint_ = QUrl(metadata[u"authorization_endpoint"_s].toString());
    const QUrl tokenEndpoint(metadata[u"token_endpoint"_s].toString());
    const QUrl registrationEndpoint(metadata[u"registration_endpoint"_s].toString());
    if (!safeUrl(authorizationEndpoint_) || !safeUrl(tokenEndpoint) || !safeUrl(registrationEndpoint))
        return finish(tr("This server does not support automatic OAuth client registration."));
    if (!listener_->listen(QHostAddress::LocalHost)) return finish(tr("Could not open the authentication callback."));
    redirect_ = u"http://127.0.0.1:%1/callback"_s.arg(listener_->serverPort());
    credentials_ = {{u"resource"_s, resource_.toString(QUrl::FullyEncoded)},
                    {u"issuer"_s, metadata[u"issuer"_s]}, {u"token_endpoint"_s, tokenEndpoint.toString()}};
    const QJsonObject registration{{u"client_name"_s, u"Albert Ollama"_s},
        {u"redirect_uris"_s, QJsonArray{redirect_}}, {u"token_endpoint_auth_method"_s, u"none"_s},
        {u"grant_types"_s, QJsonArray{u"authorization_code"_s, u"refresh_token"_s}},
        {u"response_types"_s, QJsonArray{u"code"_s}}};
    jsonRequest(registrationEndpoint, QJsonDocument(registration).toJson(QJsonDocument::Compact), "application/json",
                [this](const QJsonObject &result, const QString &error) {
        if (!busy_) return;
        if (!error.isEmpty()) return finish(error);
        const auto client = result[u"client_id"_s].toString();
        if (client.isEmpty() || result[u"token_endpoint_auth_method"_s].toString(u"none"_s) != u"none")
            return finish(tr("OAuth server did not register a public client."));
        credentials_.insert(u"client_id"_s, client);
        authorize();
    });
}

void McpOAuth::authorize()
{
    state_ = nonce();
    verifier_ = nonce();
    const auto challenge = QCryptographicHash::hash(verifier_.toLatin1(), QCryptographicHash::Sha256)
        .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    auto url = authorizationEndpoint_;
    QUrlQuery query(url);
    query.addQueryItem(u"response_type"_s, u"code"_s);
    query.addQueryItem(u"client_id"_s, credentials_[u"client_id"_s].toString());
    query.addQueryItem(u"redirect_uri"_s, redirect_);
    query.addQueryItem(u"state"_s, state_);
    query.addQueryItem(u"code_challenge"_s, QString::fromLatin1(challenge));
    query.addQueryItem(u"code_challenge_method"_s, u"S256"_s);
    query.addQueryItem(u"resource"_s, resource_.toString(QUrl::FullyEncoded));
    if (!scope_.isEmpty()) query.addQueryItem(u"scope"_s, scope_);
    url.setQuery(query);
    status_ = tr("Finish authentication in your browser…");
    emit changed();
    emit openBrowser(url);
}

void McpOAuth::exchange(const QString &code)
{
    jsonRequest(QUrl(credentials_[u"token_endpoint"_s].toString()),
                form({{u"grant_type"_s, u"authorization_code"_s}, {u"code"_s, code},
                      {u"redirect_uri"_s, redirect_}, {u"client_id"_s, credentials_[u"client_id"_s].toString()},
                      {u"code_verifier"_s, verifier_}, {u"resource"_s, resource_.toString(QUrl::FullyEncoded)}}),
                "application/x-www-form-urlencoded", [this](const QJsonObject &result, const QString &error) {
        if (!busy_) return;
        if (!error.isEmpty()) return finish(error);
        if (!acceptTokens(result)) return finish(tr("OAuth server returned an invalid bearer token."));
        finish(tr("Authenticated. Available on the next question."));
    });
}

bool McpOAuth::acceptTokens(const QJsonObject &tokens)
{
    const auto token = tokens[u"access_token"_s].toString();
    if (token.isEmpty() || tokens[u"token_type"_s].toString().compare(u"Bearer"_s, Qt::CaseInsensitive) != 0)
        return false;
    for (const auto c : token)
        if (c.unicode() <= 0x20 || c.unicode() >= 0x7f) return false;
    credentials_.insert(u"access_token"_s, token);
    if (tokens.contains(u"refresh_token"_s)) credentials_.insert(u"refresh_token"_s, tokens[u"refresh_token"_s]);
    credentials_.insert(u"expires_at"_s, QDateTime::currentSecsSinceEpoch() + tokens[u"expires_in"_s].toDouble(3600));
    save();
    return true;
}

void McpOAuth::save()
{
    QDir().mkpath(QFileInfo(credentialFile_).absolutePath());
    QSaveFile file(credentialFile_);
    if (file.open(QIODevice::WriteOnly))
    {
        file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        file.write(QJsonDocument(credentials_).toJson(QJsonDocument::Compact));
        file.commit();
    }
}

void McpOAuth::finish(const QString &status)
{
    ++generation_; // Ignore late replies from a timed-out or cancelled login attempt.
    busy_ = false;
    deadline_->stop();
    listener_->close();
    state_.clear();
    verifier_.clear();
    status_ = status;
    emit changed();
}
