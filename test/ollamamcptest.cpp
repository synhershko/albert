#include "mcpclient.h"
#include "mcpoauth.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QTimer>
#include <QTemporaryDir>
#include <QUrlQuery>
#include <iostream>
#include <memory>

// This executable is also a deterministic stdio server: no npm/Python/network dependencies.
static int serve(const QString &mode)
{
    std::string line;
    bool initialized = false;
    QJsonValue deferred;
    while (std::getline(std::cin, line))
    {
        const auto request = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
        const auto method = request["method"].toString();
        if (method == "notifications/initialized") { initialized = true; continue; }
        if (!request.contains("method")) continue;
        QJsonObject result;
        if (method == "initialize")
        {
            if (mode == "stall") continue;
            if (mode == "exit") return 1;
            result = {{"protocolVersion", mode == "version" ? "2099-01-01" : "2025-06-18"},
                      {"capabilities", QJsonObject{{"tools", QJsonObject{}}}}};
        }
        else if (method == "tools/list")
        {
            if (!initialized) return 2;
            if (mode == "list-stall" && request["params"].toObject().contains("cursor")) continue;
            result = {{"tools", QJsonArray{QJsonObject{{"name", "duplicate.name"}, {"description", "Echo"},
                       {"inputSchema", QJsonObject{{"type", "object"}}}}}}};
            if (!request["params"].toObject().contains("cursor") || mode == "pagination-loop")
                result.insert("nextCursor", "page2");
        }
        else if (method == "tools/call")
        {
            if (request["params"].toObject()["name"] != "duplicate.name") return 3;
            result = {{"content", QJsonArray{QJsonObject{{"type", "text"},
                       {"text", request["params"].toObject()["arguments"].toObject()["text"]}}}}};
        }
        else if (method == "bad")
        {
            std::cout << "broken JSON\n" << std::flush;
            continue;
        }
        else if (method == "defer")
        {
            deferred = request["id"];
            continue;
        }
        else if (method == "release")
            result = {{"order", 1}};
        else if (method == "rpc-error")
        {
            std::cout << QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", request["id"]},
                {"error", QJsonObject{{"code", -32602}, {"message", "secret must not be logged"}}}})
                .toJson(QJsonDocument::Compact).constData() << '\n' << std::flush;
            continue;
        }
        // Notifications, unrelated IDs and server-initiated requests must not steal the result.
        std::cerr << "private stderr diagnostics\n";
        std::cout << "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/message\"}\n"
                     "{\"jsonrpc\":\"2.0\",\"id\":\"unrelated\",\"result\":{}}\n"
                     "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"ping\"}\n"
                     "{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"sampling/createMessage\"}\n";
        const auto data = QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", request["id"]}, {"result", result}})
                              .toJson(QJsonDocument::Compact);
        std::cout << data.left(data.size()/2).constData() << std::flush;
        std::cout << data.mid(data.size()/2).constData() << '\n' << std::flush;
        if (method == "release")
            std::cout << QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", deferred},
                {"result", QJsonObject{{"order", 2}}}}).toJson(QJsonDocument::Compact).constData() << '\n' << std::flush;
    }
    return 0;
}

static McpServerConfig local(const QString &mode = {})
{
    McpServerConfig config;
    config.name = "fixture";
    config.command = QCoreApplication::applicationFilePath();
    config.arguments = {"--mcp-server", mode};
    config.environment = QProcessEnvironment::systemEnvironment();
    return config;
}

class McpTest : public QObject
{
    Q_OBJECT
private slots:
    void configuration()
    {
        QList<McpServerConfig> configs;
        QVERIFY(parseMcpConfig("", configs).isEmpty());
        QVERIFY(!parseMcpConfig("{}", configs).isEmpty());
        const QList<QByteArray> invalidConfigs{
            R"({"mcpServers":{"bad":{"url":"file:///tmp"}}})",
            R"({"mcpServers":{"bad":{"command":"x","args":[1]}}})",
            R"({"mcpServers":{"bad":{"command":"x","url":"https://example.com"}}})",
            R"({"mcpServers":{"bad":{"url":"http://example.com","bearerToken":"secret"}}})",
            R"({"mcpServers":{"bad":{"url":"https://example.com","bearerToken":"x\r\ny"}}})",
            R"({"mcpServers":{"bad":{"url":"https://example.com","headers":{"Host":"x"}}}})"
        };
        for (const auto &invalid : invalidConfigs)
            QVERIFY(!parseMcpConfig(invalid, configs).isEmpty());
        qunsetenv("ALBERT_TEST_MCP_TOKEN");
        const auto config = R"({"mcpServers":{"linear":{"url":"https://mcp.linear.app/mcp","bearerTokenEnv":"ALBERT_TEST_MCP_TOKEN"},"disabled":{"enabled":false}}})";
        QVERIFY(parseMcpConfig(config, configs, false).isEmpty());
        QVERIFY(parseMcpConfig(config, configs).isEmpty());
        QVERIFY(!configs[0].configurationError.isEmpty());
        qputenv("ALBERT_TEST_MCP_TOKEN", "jwt.test.token");
        QVERIFY(parseMcpConfig(config, configs).isEmpty());
        QCOMPARE(configs.size(), 1);
        QCOMPARE(configs[0].headers["authorization"], "Bearer jwt.test.token");
        const auto publicAndLocal = R"({"mcpServers":{"public":{"url":"https://example.com/mcp"},"local":{"command":"test","env":{"TOKEN":"${ALBERT_TEST_MCP_TOKEN}"}}}})";
        QVERIFY(parseMcpConfig(publicAndLocal, configs).isEmpty());
        QCOMPARE(configs[0].environment.value("TOKEN"), "jwt.test.token");
        qunsetenv("ALBERT_TEST_MCP_TOKEN");
        const auto missingCommand = R"({"mcpServers":{"local":{"command":"${ALBERT_TEST_MCP_TOKEN}"},"public":{"url":"https://example.com/mcp"}}})";
        QVERIFY(parseMcpConfig(missingCommand, configs).isEmpty());
        QCOMPARE(configs.size(), 2);
        QVERIFY(!configs[0].configurationError.isEmpty());
        QVERIFY(configs[1].configurationError.isEmpty());
    }

    void stdioDiscoveryAndRouting()
    {
        McpTools tools;
        bool done = false;
        QString error;
        tools.start({local(), local()}, [&](const QString &e) { error = e; done = true; });
        QTRY_VERIFY(done);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(tools.tools().size(), 4); // Two pages from each server, same original tool names.
        const auto first = tools.tools()[0].toObject()["function"].toObject()["name"].toString();
        const auto last = tools.tools()[3].toObject()["function"].toObject()["name"].toString();
        QVERIFY(first != last);
        done = false;
        tools.call(last, {{"text", "echo value"}}, [&](const QJsonObject &r, const QString &e) {
            error = e; QCOMPARE(McpTools::resultText(r), "echo value"); done = true;
        });
        QTRY_VERIFY(done);
        QVERIFY(error.isEmpty());
        tools.call("unknown", {}, [&](const QJsonObject &, const QString &e) { error = e; });
        QVERIFY(!error.isEmpty());
    }

    void failures_data()
    {
        QTest::addColumn<QString>("mode");
        for (const auto &mode : {"stall", "exit", "version", "missing"})
            QTest::newRow(mode) << QString(mode);
    }
    void failures()
    {
        QFETCH(QString, mode);
        auto config = local(mode);
        if (mode == "missing") config.command = "/nonexistent/albert-mcp-test";
        McpClient client(config, nullptr, 150);
        bool done = false;
        QString error;
        client.start([&](const QJsonObject &, const QString &e) { error = e; done = true; });
        QTRY_VERIFY(done);
        QVERIFY(!error.isEmpty());
    }

    void malformedAndRpcErrors()
    {
        McpClient client(local());
        bool done = false;
        client.start([&](const QJsonObject &, const QString &) { done = true; });
        QTRY_VERIFY(done);
        done = false;
        QString error;
        client.request("rpc-error", {}, [&](const QJsonObject &, const QString &e) { error = e; done = true; });
        QTRY_VERIFY(done);
        QVERIFY(error.contains("-32602"));
        QVERIFY(!error.contains("secret"));
        done = false;
        client.request("bad", {}, [&](const QJsonObject &, const QString &e) { error = e; done = true; });
        QTRY_VERIFY(done);
        QVERIFY(error.contains("Invalid MCP"));
    }

    void paginationLoop()
    {
        McpTools tools;
        bool done = false;
        QString error;
        tools.start({local("pagination-loop")}, [&](const QString &e) { error = e; done = true; });
        QTRY_VERIFY(done);
        QVERIFY(error.isEmpty());
        QCOMPARE(tools.disconnectedServers().size(), 1);
        QVERIFY(tools.disconnectedServers()[0].error.contains("pagination"));
        QVERIFY(tools.tools().isEmpty()); // Do not advertise tools from incomplete discovery.
    }

    void isolatedFailures()
    {
        auto missing = local();
        missing.command = "/nonexistent/albert-mcp-test";
        auto noToken = local();
        noToken.configurationError = "The bearer token environment variable is unset or empty.";
        McpTools tools;
        bool ready = false;
        tools.start({missing, local(), local("pagination-loop"), noToken, local()}, [&](const QString &error) {
            QVERIFY(error.isEmpty()); ready = true;
        });
        QTRY_VERIFY(ready);
        QCOMPARE(tools.disconnectedServers().size(), 3);
        QCOMPARE(tools.tools().size(), 4);
        bool called = false;
        const auto name = tools.tools().last().toObject()["function"].toObject()["name"].toString();
        tools.call(name, {{"text", "still available"}}, [&](const QJsonObject &result, const QString &error) {
            QVERIFY(error.isEmpty()); QCOMPARE(McpTools::resultText(result), "still available"); called = true;
        });
        QTRY_VERIFY(called);
    }

    void discoveryDeadline()
    {
        McpTools tools(nullptr, 800);
        int ready = 0;
        QElapsedTimer elapsed;
        elapsed.start();
        auto stalled = local("stall");
        stalled.name = "slow initialization";
        auto partial = local("list-stall");
        partial.name = "slow tool pagination";
        QStringList pending;
        connect(&tools, &McpTools::discoveryProgress, &tools, [&](const QStringList &names) { pending = names; });
        tools.start({stalled, partial, local(), stalled}, [&](const QString &error) {
            QVERIFY(error.isEmpty()); ++ready;
        });
        QTRY_VERIFY(tools.tools().size() >= 2); // Healthy servers connect while others are stalled.
        QCOMPARE(ready, 0);
        QVERIFY(pending.contains("slow initialization"));
        QTRY_COMPARE_WITH_TIMEOUT(ready, 1, 2000);
        QVERIFY(elapsed.elapsed() < 2000); // One budget, not one timeout for every server/page.
        QVERIFY(pending.isEmpty());
        QCOMPARE(tools.disconnectedServers().size(), 3);
        QCOMPARE(tools.tools().size(), 2); // Discard the incomplete server's first page.
        for (const auto &server : tools.disconnectedServers()) QVERIFY(server.error.contains("timed out"));
        bool called = false;
        tools.call(tools.tools().first().toObject()["function"].toObject()["name"].toString(),
                   {{"text", "healthy"}}, [&](const QJsonObject &result, const QString &error) {
            QVERIFY(error.isEmpty()); QCOMPARE(McpTools::resultText(result), "healthy"); called = true;
        });
        QTRY_VERIFY(called);
        QTest::qWait(100);
        QCOMPARE(ready, 1);
    }

    void allServersStalled()
    {
        McpTools tools(nullptr, 150);
        int ready = 0;
        tools.start({local("stall"), local("list-stall")}, [&](const QString &error) {
            QVERIFY(error.isEmpty()); ++ready;
        });
        QTRY_COMPARE_WITH_TIMEOUT(ready, 1, 1000);
        QVERIFY(tools.tools().isEmpty());
        QCOMPARE(tools.disconnectedServers().size(), 2);
    }

    void oauth_data()
    {
        QTest::addColumn<QString>("mode");
        for (const auto &mode : {"success", "denied", "wrong-resource", "wrong-issuer", "no-pkce", "bad-token"})
            QTest::newRow(mode) << QString(mode);
    }

    void oauth()
    {
        QFETCH(QString, mode);
        QTemporaryDir dir;
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QString origin = QString("http://127.0.0.1:%1").arg(server.serverPort());
        const QUrl resource(origin + "/mcp");
        QString redirect, challenge;
        int registrations = 0, exchanges = 0, refreshes = 0;
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            auto *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket, bytes = QByteArray()]() mutable {
                bytes += socket->readAll();
                const auto end = bytes.indexOf("\r\n\r\n");
                if (end < 0) return;
                int length = 0;
                for (auto line : bytes.left(end).split('\n'))
                    if (line.toLower().startsWith("content-length:")) length = line.mid(15).trimmed().toInt();
                if (bytes.size() < end + 4 + length) return;
                const auto path = bytes.split(' ').value(1);
                const auto body = bytes.mid(end + 4, length);
                QJsonObject result;
                if (path == "/.well-known/oauth-protected-resource/mcp")
                    result = {{"resource", mode == "wrong-resource" ? origin + "/other" : resource.toString()},
                              {"authorization_servers", QJsonArray{origin}}, {"scopes_supported", QJsonArray{"read", "write"}}};
                else if (path == "/.well-known/oauth-authorization-server")
                    result = {{"issuer", mode == "wrong-issuer" ? "https://wrong.example" : origin},
                        {"authorization_endpoint", origin + "/authorize"}, {"token_endpoint", origin + "/token"},
                        {"registration_endpoint", origin + "/register"},
                        {"code_challenge_methods_supported", QJsonArray{mode == "no-pkce" ? "plain" : "S256"}}};
                else if (path == "/register")
                {
                    ++registrations;
                    const auto registration = QJsonDocument::fromJson(body).object();
                    QCOMPARE(registration["token_endpoint_auth_method"].toString(), "none");
                    redirect = registration["redirect_uris"].toArray().first().toString();
                    QCOMPARE(QUrl(redirect).host(), "127.0.0.1");
                    result = {{"client_id", "fixture-client"}, {"token_endpoint_auth_method", "none"}};
                }
                else if (path == "/token")
                {
                    const QUrlQuery query(QString::fromUtf8(body));
                    QCOMPARE(query.queryItemValue("client_id"), "fixture-client");
                    QCOMPARE(query.queryItemValue("resource", QUrl::FullyDecoded), resource.toString());
                    if (query.queryItemValue("grant_type") == "refresh_token")
                    {
                        ++refreshes;
                        QCOMPARE(query.queryItemValue("refresh_token", QUrl::FullyDecoded), "refresh+token&secret");
                    }
                    else
                    {
                        ++exchanges;
                        QCOMPARE(query.queryItemValue("code", QUrl::FullyDecoded), "code+with&characters");
                        QCOMPARE(query.queryItemValue("redirect_uri", QUrl::FullyDecoded), redirect);
                        const auto verifier = query.queryItemValue("code_verifier").toLatin1();
                        QVERIFY(verifier.size() >= 43);
                        QCOMPARE(QString::fromLatin1(QCryptographicHash::hash(verifier, QCryptographicHash::Sha256)
                            .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals)), challenge);
                    }
                    result = {{"access_token", mode == "bad-token" ? "bad\r\ntoken" : "fixture.jwt.token"},
                              {"token_type", "Bearer"}, {"refresh_token", "refresh+token&secret"}, {"expires_in", 3600}};
                }
                else QFAIL("Unexpected OAuth request");
                const auto response = QJsonDocument(result).toJson(QJsonDocument::Compact);
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                    + QByteArray::number(response.size()) + "\r\nConnection: close\r\n\r\n" + response);
                socket->disconnectFromHost();
                bytes.clear();
            });
        });
        const auto filename = dir.path() + "/oauth.json";
        McpOAuth oauth(resource, filename);
        QNetworkAccessManager browser;
        int opened = 0;
        connect(&oauth, &McpOAuth::openBrowser, &oauth, [&](const QUrl &url) {
            ++opened;
            const QUrlQuery query(url);
            QCOMPARE(query.queryItemValue("response_type"), "code");
            QCOMPARE(query.queryItemValue("code_challenge_method"), "S256");
            QCOMPARE(query.queryItemValue("resource", QUrl::FullyDecoded), resource.toString());
            QCOMPARE(query.queryItemValue("scope", QUrl::FullyDecoded), "read write");
            QVERIFY(query.queryItemValue("state").size() >= 32);
            challenge = query.queryItemValue("code_challenge");
            QUrl callback(redirect);
            QUrlQuery reply;
            reply.addQueryItem("state", "incorrect-state");
            reply.addQueryItem("code", "should-not-be-used");
            callback.setQuery(reply);
            auto *invalid = browser.get(QNetworkRequest(callback));
            connect(invalid, &QNetworkReply::finished, &oauth, [&, invalid, query] {
                QCOMPARE(invalid->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 400);
                QCOMPARE(exchanges, 0);
                QVERIFY(oauth.busy()); // A forged callback cannot cancel a legitimate login.
                invalid->deleteLater();
                QUrl valid(redirect);
                QUrlQuery reply;
                reply.addQueryItem("state", query.queryItemValue("state"));
                reply.addQueryItem(mode == "denied" ? "error" : "code",
                                   mode == "denied" ? "access_denied" : "code+with%26characters");
                valid.setQuery(reply);
                auto *done = browser.get(QNetworkRequest(valid));
                connect(done, &QNetworkReply::finished, done, &QObject::deleteLater);
            });
        });
        oauth.authenticate();
        oauth.authenticate(); // Double-click must not start another flow.
        QTRY_VERIFY(!oauth.busy());
        if (mode != "success")
        {
            QVERIFY(!oauth.hasToken());
            QVERIFY(!oauth.status().isEmpty());
            QVERIFY(!QFile::exists(filename));
            return;
        }
        QVERIFY(oauth.hasToken());
        QCOMPARE(opened, 1);
        QCOMPARE(registrations, 1);
        QCOMPARE(exchanges, 1);
        QFile saved(filename);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QVERIFY(!(saved.permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther)));
        auto credentials = QJsonDocument::fromJson(saved.readAll()).object();
        saved.close();
        McpOAuth reused(resource, filename);
        QByteArray token;
        reused.prepare([&](const QByteArray &t) { token = t; });
        QCOMPARE(token, "fixture.jwt.token");
        QCOMPARE(refreshes, 0);
        credentials.insert("expires_at", 1);
        QVERIFY(saved.open(QIODevice::WriteOnly));
        saved.write(QJsonDocument(credentials).toJson());
        saved.close();
        McpOAuth expired(resource, filename);
        token.clear();
        expired.prepare([&](const QByteArray &t) { token = t; });
        QTRY_COMPARE(token, "fixture.jwt.token");
        QCOMPARE(refreshes, 1);
        QCOMPARE(opened, 1);
    }

    void concurrentRequests()
    {
        McpClient client(local());
        bool ready = false;
        client.start([&](const QJsonObject &, const QString &) { ready = true; });
        QTRY_VERIFY(ready);
        QList<int> order;
        client.request("defer", {}, [&](const QJsonObject &r, const QString &e) {
            QVERIFY(e.isEmpty()); QCOMPARE(r["order"].toInt(), 2); order << 2;
        });
        client.request("release", {}, [&](const QJsonObject &r, const QString &e) {
            QVERIFY(e.isEmpty()); QCOMPARE(r["order"].toInt(), 1); order << 1;
        });
        QTRY_COMPARE(order.size(), 2);
        QCOMPARE(order, (QList<int>{1, 2}));
    }

    void shutdownDoesNotBlock()
    {
        auto *client = new McpClient(local("stall"));
        bool callback = false;
        client->start([&](const QJsonObject &, const QString &) { callback = true; });
        QTest::qWait(50);
        QElapsedTimer timer;
        timer.start();
        delete client;
        QVERIFY(timer.elapsed() < 100);
        QTest::qWait(100);
        QVERIFY(!callback);
    }

    void http_data()
    {
        QTest::addColumn<QString>("mode");
        for (const auto &mode : {"json", "sse", "public", "unauthorized", "redirect", "wrong-id", "timeout", "cancel", "oversized"})
            QTest::newRow(mode) << QString(mode);
    }
    void http()
    {
        QFETCH(QString, mode);
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        bool initialized = false;
        bool rejectedRequest = false;
        bool disconnected = false;
        int count = 0;
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            auto *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::disconnected, &server, [&] { disconnected = true; });
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket, bytes = QByteArray()]() mutable {
                bytes += socket->readAll();
                const auto end = bytes.indexOf("\r\n\r\n");
                if (end < 0) return;
                int length = 0;
                for (auto line : bytes.left(end).split('\n'))
                    if (line.toLower().startsWith("content-length:")) length = line.mid(15).trimmed().toInt();
                if (bytes.size() < end + 4 + length) return;
                const auto headers = bytes.left(end).toLower();
                const auto request = QJsonDocument::fromJson(bytes.mid(end + 4, length)).object();
                bytes.remove(0, end + 4 + length);
                ++count;
                if (mode == "public") QVERIFY(!headers.contains("authorization:"));
                else QVERIFY(headers.contains("authorization: bearer test.jwt.token"));
                QVERIFY(headers.contains("accept: application/json, text/event-stream"));
                const auto method = request["method"].toString();
                if (mode == "timeout" || mode == "cancel") return;
                if (mode == "oversized")
                {
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 8388609\r\n\r\n");
                    socket->write(QByteArray(8388609, 'x'));
                    socket->disconnectFromHost(); return;
                }
                if (method != "initialize")
                {
                    QVERIFY(headers.contains("mcp-session-id: test-session"));
                    QVERIFY(headers.contains("mcp-protocol-version: 2025-06-18"));
                }
                if (mode == "unauthorized" || mode == "redirect")
                {
                    socket->write(mode == "unauthorized"
                        ? "HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: Bearer resource_metadata=\"https://example.com/metadata\"\r\nContent-Length: 0\r\n\r\n"
                        : "HTTP/1.1 302 Found\r\nLocation: https://example.com/leak\r\nContent-Length: 0\r\n\r\n");
                    socket->disconnectFromHost(); return;
                }
                if (method == "notifications/initialized" || !request.contains("method"))
                {
                    if (method == "notifications/initialized") initialized = true;
                    else { QCOMPARE(request["error"].toObject()["code"].toInt(), -32601); rejectedRequest = true; }
                    socket->write("HTTP/1.1 202 Accepted\r\nContent-Length: 0\r\n\r\n");
                    socket->disconnectFromHost(); return;
                }
                QJsonObject result;
                if (method == "initialize") result = {{"protocolVersion", "2025-06-18"}, {"capabilities", QJsonObject{}}};
                else { QVERIFY(initialized); result = {{"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", "HTTP result"}}}}}; }
                const auto body = QJsonDocument(QJsonObject{{"jsonrpc", "2.0"},
                    {"id", mode == "wrong-id" ? QJsonValue("wrong") : request["id"]}, {"result", result}}).toJson(QJsonDocument::Compact);
                if (mode != "sse")
                {
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nMcp-Session-Id: test-session\r\nContent-Length: "
                                  + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                    socket->disconnectFromHost();
                }
                else
                {
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nMcp-Session-Id: test-session\r\n\r\n"
                                  ": keepalive\r\ndata: {\"jsonrpc\":\"2.0\",\r\ndata: \"method\":\"notifications/message\"}\r\n\r\n");
                    if (method != "initialize")
                        socket->write("data: {\"jsonrpc\":\"2.0\",\"id\":12,\"method\":\"sampling/createMessage\"}\n\n");
                    socket->write("data: " + body.left(body.size()/2));
                    QTimer::singleShot(20, socket, [socket, body] { socket->write(body.mid(body.size()/2) + "\r\n\r\n"); });
                    // Deliberately leave SSE open after the result.
                }
            });
        });
        McpServerConfig config;
        config.url = QUrl(QString("http://127.0.0.1:%1/mcp").arg(server.serverPort()));
        if (mode != "public") config.headers.insert("authorization", "Bearer test.jwt.token");
        auto client = std::make_unique<McpClient>(config, nullptr, mode == "timeout" ? 100 : 1000);
        bool done = false;
        QString error;
        client->start([&](const QJsonObject &, const QString &e) { error = e; done = true; });
        if (mode == "cancel")
        {
            QTRY_COMPARE(count, 1);
            client.reset();
            QTRY_VERIFY(disconnected);
            QVERIFY(!done);
            return;
        }
        QTRY_VERIFY(done);
        if (mode == "unauthorized")
        {
            QVERIFY(client->authenticationRequired());
            QCOMPARE(client->resourceMetadata(), QUrl("https://example.com/metadata"));
        }
        if (mode != "json" && mode != "sse" && mode != "public")
        {
            QVERIFY(!error.isEmpty()); QCOMPARE(count, 1); return;
        }
        QVERIFY2(error.isEmpty(), qPrintable(error));
        done = false;
        client->request("tools/call", {{"name", "echo"}, {"arguments", QJsonObject{}}},
                       [&](const QJsonObject &r, const QString &e) {
            error = e; QCOMPARE(McpTools::resultText(r), "HTTP result"); done = true;
        });
        QTRY_VERIFY(done);
        QVERIFY(error.isEmpty());
        if (mode == "sse") QTRY_VERIFY(rejectedRequest);
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (app.arguments().value(1) == "--mcp-server") return serve(app.arguments().value(2));
    McpTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "ollamamcptest.moc"
