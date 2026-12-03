#include <albert/app.h>
#include <albert/config.h>
#include <albert/extensionplugin.h>
#include <albert/indexqueryhandler.h>
#include <albert/querycontext.h>
#include "../plugins/widgetsboxmodel/src/resultitemmodel.h"
#include <QApplication>
#include <QClipboard>
#include <QPushButton>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QListView>
#include <QListWidget>
#include <QLayout>
#include <QDir>
#include <QPlainTextEdit>
#include <QSettings>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBrowser>
#include <QTimer>

namespace albert::detail { int run(int, char **); }

static void check(bool ok, const char *message)
{
    if (!ok)
        qFatal("Workflow test failed: %s", message);
}

static void runWorkflow()
{
    check(QTest::qWaitFor([] { return albert::app().extensions().contains("ollama"); }),
          "Ollama plugin loaded");

    QTcpServer server;
    check(server.listen(QHostAddress::LocalHost), "mock server listening");
    qputenv("OLLAMA_HOST", QString("http://127.0.0.1:%1").arg(server.serverPort()).toUtf8());
    const QString markdown = "**Workflow answer**\n\n- Readable lists\n- `inline code`\n\n```sh\npwd\n```";
    QString scenario;
    QStringList installed_models{"qwen3:test"};
    QString expected_model = "qwen3:test";
    int chats = 0;
    int tool_calls = 0;
    int auth_requests = 0;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (auto *socket = server.nextPendingConnection())
        {
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [&, socket, buffer = QByteArray()]() mutable {
                buffer += socket->readAll();
                const auto end = buffer.indexOf("\r\n\r\n");
                if (end < 0)
                    return;
                int length = 0;
                for (const auto &line : buffer.left(end).split('\n'))
                    if (line.toLower().startsWith("content-length:"))
                        length = line.mid(15).trimmed().toInt();
                if (buffer.size() < end + 4 + length)
                    return;

                QByteArray body;
                QByteArray status = "200 OK";
                const auto path = buffer.split(' ').value(1);
                if (path == "/api/version")
                    body = R"({"version":"test"})";
                else if (path == "/api/tags")
                {
                    QJsonArray models;
                    for (const auto &name : installed_models)
                        models.append(QJsonObject{{"name", name}});
                    body = QJsonDocument(QJsonObject{{"models", models}}).toJson();
                    if (scenario == "models-error")
                        status = "503 Service Unavailable";
                }
                else if (path == "/api/chat")
                {
                    ++chats;
                    const auto request = QJsonDocument::fromJson(buffer.mid(end + 4)).object();
                    check(request["model"].toString() == expected_model, "selected installed model");
                    check(request["stream"].toBool(true) == false, "non-streaming chat request");
                    body = QJsonDocument(QJsonObject{{"message", QJsonObject{{"content",
                        R"({"answer":"Workflow answer","command":""})"}}}}).toJson();
                    if (scenario == "chat-error")
                    {
                        status = "500 Internal Server Error";
                        body = R"({"error":"mock failure"})";
                    }
                    else if (scenario == "markdown")
                        body = QJsonDocument(QJsonObject{{"message", QJsonObject{{"content",
                            QString::fromUtf8(QJsonDocument(QJsonObject{{"answer", markdown}, {"command", ""}})
                                                  .toJson(QJsonDocument::Compact))}}}}).toJson();
                    else if (scenario == "invalid-answer")
                        body = "not JSON";
                    else if (scenario == "mcp-offline" || scenario == "mcp-missing-token"
                             || (scenario == "mcp-disconnect" && request["messages"].toArray().size() > 2))
                    {
                        check(!request.contains("tools") && request.contains("format"), "answers continue without disconnected tools");
                        if (scenario == "mcp-disconnect")
                            check(request["messages"].toArray()[3].toObject()["content"].toString().contains("unavailable"),
                                  "tool connection failure is returned to model");
                    }
                    else if (scenario.startsWith("mcp"))
                    {
                        check(!request.contains("format"), "tool requests do not constrain the output schema");
                        const auto tools = request["tools"].toArray();
                        check(tools.size() == 1, "MCP tool advertised to Ollama");
                        const auto name = tools[0].toObject()["function"].toObject()["name"].toString();
                        check(tools[0].toObject()["function"].toObject()["parameters"].toObject()["type"] == "object",
                              "MCP input schema is preserved");
                        const auto messages = request["messages"].toArray();
                        if (messages.size() == 2 || scenario == "mcp-loop")
                        {
                            QJsonObject function{{"name", scenario == "mcp-unknown" ? "unknown" : name},
                                                 {"arguments", QJsonObject{{"query", "private tool query"}}}};
                            if (scenario == "mcp-invalid") function.insert("arguments", "string instead of object");
                            const QJsonObject call{{"function", function}};
                            body = QJsonDocument(QJsonObject{{"message", QJsonObject{{"role", "assistant"},
                                {"content", ""}, {"tool_calls", QJsonArray{call, call}}}}}).toJson();
                        }
                        else
                        {
                            check(messages.size() == 5, "assistant and both tool responses are appended");
                            check(messages[2].toObject()["tool_calls"].toArray().size() == 2,
                                  "assistant tool calls are preserved");
                            for (int i = 3; i < 5; ++i)
                            {
                                check(messages[i].toObject()["role"] == "tool", "tool response role");
                                check(messages[i].toObject()["tool_name"] == name, "tool response name");
                                check(messages[i].toObject()["content"].toString().contains("private MCP result"),
                                      "tool content reaches Ollama");
                            }
                        }
                    }
                }
                else if (path == "/mcp")
                {
                    const auto request = QJsonDocument::fromJson(buffer.mid(end + 4)).object();
                    const auto method = request["method"].toString();
                    QJsonObject result;
                    if (method == "initialize")
                        result = {{"protocolVersion", "2025-06-18"}, {"capabilities", QJsonObject{{"tools", QJsonObject{}}}}};
                    else if (method == "notifications/initialized")
                        status = "202 Accepted";
                    else if (method == "tools/list")
                        result = {{"tools", QJsonArray{QJsonObject{{"name", "search"}, {"description", "Search"},
                            {"inputSchema", QJsonObject{{"type", "object"}}}}}}};
                    else if (method == "tools/call")
                    {
                        ++tool_calls;
                        check(request["params"].toObject()["name"] == "search", "namespaced tool routes to original MCP name");
                        check(request["params"].toObject()["arguments"].toObject()["query"] == "private tool query",
                              "JSON argument object forwarded unchanged");
                        result = {{"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", "private MCP result"}}}}};
                        if (scenario == "mcp-tool-error") result.insert("isError", true);
                        if (scenario == "mcp-disconnect") status = "401 Unauthorized";
                    }
                    else
                        check(false, "unexpected MCP request");
                    if (status != "202 Accepted")
                        body = QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", request["id"]}, {"result", result}}).toJson();
                }
                else if (path == "/unauthorized") status = "401 Unauthorized";
                else if (path == "/stall") return;
                else if (path.startsWith("/.well-known/"))
                {
                    ++auth_requests;
                    body = "{}"; // Display a retryable discovery error without opening a browser.
                }
                else
                    check(false, "unexpected HTTP request");
                socket->write("HTTP/1.1 " + status + "\r\nContent-Type: application/json\r\nContent-Length: "
                              + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
                buffer.clear();
            });
        }
    });

    QWidget *window = nullptr;
    for (auto *widget : QApplication::topLevelWidgets())
        if (widget->inherits("Window"))
            window = widget;
    check(window, "launcher window exists");
    auto *input = window->findChild<QWidget *>("inputLine");
    auto *results = window->findChild<QListView *>("resultsList");
    auto *actions = window->findChild<QListView *>("actionList");
    check(input && results && actions, "launcher controls exist");
    auto *input_frame = window->findChild<QWidget *>("inputFrame");
    check(input_frame, "input frame exists");
    const auto normal_width = input_frame->minimumWidth();

    for (const auto &mode : {"return", "keypad", "mouse", "action", "markdown", "chat-error", "invalid-answer", "models-error",
                             "mcp", "mcp-tool-error", "mcp-invalid", "mcp-unknown", "mcp-loop",
                             "mcp-partial", "mcp-offline", "mcp-missing-token", "mcp-disconnect", "mcp-stall"})
    {
        scenario = mode;
        QSettings config(qEnvironmentVariable("XDG_CONFIG_HOME") + "/albert/config", QSettings::IniFormat);
        QJsonObject servers;
        if (scenario.startsWith("mcp") && scenario != "mcp-offline" && scenario != "mcp-missing-token")
            servers.insert("fixture", QJsonObject{{"url", QString("http://127.0.0.1:%1/mcp").arg(server.serverPort())}});
        if (scenario == "mcp-partial" || scenario == "mcp-offline" || scenario == "mcp-missing-token" || scenario == "mcp-stall")
        {
            QJsonObject remote{{"type", "http"}, {"url", QString("http://127.0.0.1:%1/unauthorized").arg(server.serverPort())}};
            if (scenario == "mcp-missing-token")
            {
                qunsetenv("ALBERT_WORKFLOW_MISSING_TOKEN");
                remote.insert("bearerTokenEnv", "ALBERT_WORKFLOW_MISSING_TOKEN");
            }
            servers.insert("<linear>", remote);
        }
        if (scenario == "mcp-stall")
            servers.insert("slow", QJsonObject{{"url", QString("http://127.0.0.1:%1/stall").arg(server.serverPort())}});
        config.setValue("ollama/mcp_servers", QString::fromUtf8(QJsonDocument(QJsonObject{{"mcpServers", servers}}).toJson()));
        config.sync();
        albert::app().show("ai private workflow prompt " + scenario);
        check(QTest::qWaitFor([&] {
            return results->isVisible() && results->isEnabled() && results->currentIndex().isValid()
                && results->currentIndex().data(SubTextRole).toString() == "private workflow prompt " + scenario;
        }),
              "query has a selected result");
        const auto normal_window_width = window->width();
        const auto chats_before = chats;
        const auto tools_before = tool_calls;
        if (scenario == "mouse")
            QTest::mouseClick(results->viewport(), Qt::LeftButton, Qt::NoModifier,
                              results->visualRect(results->currentIndex()).center());
        else
        {
            if (scenario == "action")
            {
                QTest::keyClick(input, Qt::Key_Right);
                check(QTest::qWaitFor([&] { return actions->isVisible(); }), "secondary action list opens");
            }
            QTest::keyClick(input, scenario == "keypad" ? Qt::Key_Enter : Qt::Key_Return);
        }
        const QString expected = scenario == "chat-error" ? "Ollama request failed:"
                               : scenario == "invalid-answer" ? "Ollama returned an invalid or empty answer."
                               : scenario == "models-error" ? "Could not fetch models"
                               : scenario == "mcp-loop" ? "Stopped: Ollama exceeded"
                               : scenario == "mcp-invalid" ? "Ollama returned an invalid MCP tool call"
                               : scenario == "mcp-unknown" ? "MCP tool failed:"
                               : "Workflow answer";
        if (scenario == "mcp-stall")
            check(QTest::qWaitFor([&] {
                auto *warning = window->findChild<QLabel *>("mcpWarning");
                auto *answer = window->findChild<QTextBrowser *>("answerText");
                return warning && warning->isVisible() && warning->text().contains("Authenticate")
                    && answer && answer->toPlainText().contains("slow");
            }, 2000), "authentication warning appears while another server is still connecting");
        const auto displayed = QTest::qWaitFor([&] {
            for (auto *browser : window->findChildren<QTextBrowser *>())
                if (browser->isVisible() && browser->toPlainText().startsWith(expected))
                    return true;
            return false;
        }, 10000);
        if (!displayed)
        {
            qWarning() << "Failed scenario:" << scenario << "window visible:" << window->isVisible();
            for (auto *browser : window->findChildren<QTextBrowser *>())
                qWarning() << "Browser visible:" << browser->isVisible() << "text:" << browser->toPlainText();
        }
        check(displayed, "Enter/click displays the answer or a useful error");
        check(window->isVisible(), "answer keeps launcher open");
        const auto margins = window->layout()->contentsMargins();
        check(input_frame->width() == window->contentsRect().width() - margins.left() - margins.right(),
              "preview input spans the full content width");
        check(input_frame->width() > normal_width, "preview expands input beyond configured width");
        check(config.value("widgetsboxmodel/window_width").toInt() == normal_width,
              "preview does not persist its expanded width");
        auto *warning = window->findChild<QLabel *>("mcpWarning");
        check(warning, "MCP warning footer exists");
        const bool disconnected = scenario == "mcp-partial" || scenario == "mcp-offline"
                                  || scenario == "mcp-missing-token" || scenario == "mcp-disconnect" || scenario == "mcp-stall";
        check(warning->isVisible() == disconnected, "only disconnected servers show a footer warning");
        if (disconnected)
        {
            check(warning->text().contains("Disconnected MCP servers:"), "footer describes disconnected servers");
            if (scenario != "mcp-disconnect")
                check(warning->text().contains("&lt;linear&gt;"), "server names are escaped in the footer");
            if (scenario != "mcp-missing-token")
                check(warning->text().contains("Authenticate"), "authentication failure offers a sign-in link");
        }
        if (scenario == "mcp-offline")
        {
            const auto before = auth_requests;
            QMetaObject::invokeMethod(warning, "linkActivated", Q_ARG(QString, "0"));
            check(QTest::qWaitFor([&] { return auth_requests > before && warning->text().contains("does not match"); }),
                  "authentication link performs discovery and shows a recoverable failure");
            check(warning->text().contains("Authenticate"), "failed authentication can be retried");
            check(window->findChild<QTextBrowser *>("answerText")->toPlainText().startsWith("Workflow answer"),
                  "authentication does not replace the answer");
        }
        if (scenario == "markdown")
        {
            auto *browser = window->findChild<QTextBrowser *>("answerText");
            check(browser && !browser->toPlainText().contains("**") && browser->font().pointSizeF() >= 14,
                  "Markdown renders with readable typography");
            auto *copy = window->findChild<QPushButton *>("copyAnswer");
            check(copy && copy->isEnabled(), "answer copy action is available");
            QTest::mouseClick(copy, Qt::LeftButton);
            check(QApplication::clipboard()->text() == markdown, "copy preserves the original answer");
        }
        const int expected_chats = scenario == "models-error" ? 0 : scenario == "mcp-loop" ? 17
                                 : scenario == "mcp" || scenario == "mcp-tool-error" || scenario == "mcp-partial"
                                     || scenario == "mcp-disconnect" || scenario == "mcp-stall" ? 2 : 1;
        check(chats == chats_before + expected_chats, "expected chat rounds per activation");
        const int expected_tools = scenario == "mcp-loop" ? 32 : scenario == "mcp-disconnect" ? 1
                                   : scenario == "mcp" || scenario == "mcp-tool-error" || scenario == "mcp-partial"
                                       || scenario == "mcp-stall" ? 2 : 0;
        check(tool_calls == tools_before + expected_tools, "expected MCP calls per activation");
        QTest::keyClick(input, Qt::Key_Escape);
        QTest::qWait(50);
        check(input_frame->width() == normal_width, "closing preview restores configured input width");
        check(window->width() == normal_window_width, "closing preview restores the window width");
    }

    scenario = "cycle-models";
    installed_models = {"llama:test", "qwen3:test", "gemma:test"};
    QSettings config(qEnvironmentVariable("XDG_CONFIG_HOME") + "/albert/config", QSettings::IniFormat);
    config.setValue("ollama/mcp_servers", "{}");
    albert::app().show("ai cycle model prompt");
    check(QTest::qWaitFor([&] {
        return results->currentIndex().data(SubTextRole).toString() == "cycle model prompt";
    }), "model cycling query arrives");
    QTest::keyClick(input, Qt::Key_Right);
    check(QTest::qWaitFor([&] { return actions->isVisible(); }), "model actions open");
    check(QTest::qWaitFor([&] {
        return actions->model()->index(1, 0).data().toString() == "Change Model: gemma:test";
    }), "open action menu updates when installed models arrive");
    QTest::keyClick(input, Qt::Key_Down);
    for (const auto &next : {"gemma:test", "llama:test", "qwen3:test", "gemma:test"})
    {
        check(actions->currentIndex().data().toString() == QString("Change Model: %1").arg(next),
              "one alternate action names the next model, including wraparound");
        QTest::keyClick(input, Qt::Key_Return);
        check(window->isVisible(), "model switching keeps the launcher open");
        check(config.value("ollama/model").toString() == next, "model selection is persisted");
        check(results->currentIndex().data(TextRole).toString() == QString("Ask %1").arg(next),
              "result title reflects the selected model");
        check(qobject_cast<QPlainTextEdit *>(input)->toPlainText() == "ai cycle model prompt",
              "switching models preserves the prompt");
    }
    expected_model = "gemma:test";
    QTest::keyClick(input, Qt::Key_Up);
    const auto chats_before = chats;
    QTest::keyClick(input, Qt::Key_Return);
    check(QTest::qWaitFor([&] { return chats > chats_before; }), "next answer uses selected model");
    QTest::keyClick(input, Qt::Key_Escape);
    QTest::keyClick(input, Qt::Key_Escape);

    // Empty and duplicate lists must not offer a no-op switch either.
    for (const auto &models : {QStringList{"gemma:test"}, QStringList{}, QStringList{"gemma:test", "gemma:test"}})
    {
        installed_models = models;
        const auto prompt = QString("no alternative %1").arg(models.size());
        albert::app().show("ai " + prompt);
        check(QTest::qWaitFor([&] {
            return results->currentIndex().data(SubTextRole).toString() == prompt;
        }), "no-alternative result arrives");
        QSignalSpy changed(results->model(), &QAbstractItemModel::dataChanged);
        results->currentIndex().data(ActionsListRole); // Start model discovery.
        check(QTest::qWaitFor([&] { return !changed.isEmpty(); }), "model discovery completes");
        for (const auto &name : results->currentIndex().data(ActionsListRole).toStringList())
            check(!name.startsWith("Change Model:"), "no switch action without an alternative");
    }

    auto *apps = albert::app().extension<albert::IndexQueryHandler>("applications");
    check(apps, "applications handler exists");
    class AppContext : public albert::QueryContext
    {
    public:
        explicit AppContext(albert::QueryHandler &handler) : handler_(handler) {}
        bool isValid() const override { return true; }
        const albert::QueryHandler &handler() const override { return handler_; }
        QString trigger() const override { return "apps "; }
        QString query() const override { return "AlbertHiddenFixture"; }
        const albert::UsageScoring &usageScoring() const override { throw std::logic_error("unused"); }
        albert::QueryHandler &handler_;
    } app_context(*apps);
    check(QTest::qWaitFor([&] { return apps->rankItems(app_context).size() == 1; }), "fixture app is indexed");
    const auto app_item = apps->rankItems(app_context).front().item;
    bool hidden = false;
    for (const auto &action : app_item->actions())
        if (action.id == "hide-application")
        {
            check(action.text == "Don't show this again", "application hiding action is named correctly");
            action.function();
            hidden = true;
        }
    check(hidden && apps->rankItems(app_context).empty(), "hidden app is immediately removed from search");
    check(config.value("applications/hidden_applications").toStringList().contains("albert-hidden-fixture"),
          "application blacklist is persisted");
    apps->updateIndexItems();
    QTest::qWait(200);
    check(apps->rankItems(app_context).empty(), "reindexing does not restore hidden applications");
    auto *apps_plugin = albert::app().extension<albert::ExtensionPlugin>("applications");
    std::unique_ptr<QWidget> settings(apps_plugin->buildConfigWidget());
    auto *hidden_list = settings->findChild<QListWidget *>("hiddenApplications");
    auto *restore = settings->findChild<QPushButton *>("restoreApplications");
    check(hidden_list && hidden_list->count() == 1 && restore, "hidden app can be managed in settings");
    hidden_list->item(0)->setSelected(true);
    restore->click();
    check(apps->rankItems(app_context).size() == 1 && hidden_list->count() == 0,
          "restoring from settings makes the app searchable again");
    check(config.value("applications/hidden_applications").toStringList().isEmpty(), "restoration is persisted");

    QFile log(QString::fromStdString((albert::app().cacheLocation() / "albert.log").string()));
    check(log.open(QIODevice::ReadOnly), "persistent log exists");
    const auto contents = log.readAll();
    check(contents.contains("Sending Ollama chat request") && contents.contains("Ollama answer received")
          && contents.contains("Ollama request failed") && contents.contains("Failed to fetch Ollama models"),
          "request diagnostics persisted");
    check(!contents.contains("private workflow prompt") && !contents.contains("Workflow answer")
          && !contents.contains("private tool query") && !contents.contains("private MCP result"),
          "request diagnostics omit prompts and answers");
    qInfo("Ollama workflow checks passed");
    albert::App::quit();
}

// run() constructs a temporary CLI QCoreApplication before the real QApplication.
// Context-bound timers from the temporary application are discarded with it.
static void scheduleWorkflow()
{
    auto *timer = new QTimer(QCoreApplication::instance());
    QObject::connect(timer, &QTimer::timeout, timer, [timer, attempts = 0]() mutable {
        if (albert::app().extensions().contains("ollama"))
        {
            timer->stop();
            runWorkflow();
        }
        else
            check(++attempts < 200, "Ollama plugin loaded before timeout");
    });
    timer->start(100);
}
Q_COREAPP_STARTUP_FUNCTION(scheduleWorkflow)

int main(int argc, char **argv)
{
    QTemporaryDir dir;
    check(dir.isValid(), "isolated test directory exists");
    qputenv("XDG_CONFIG_HOME", (dir.path() + "/config").toUtf8());
    qputenv("XDG_CACHE_HOME", (dir.path() + "/cache").toUtf8());
    qputenv("XDG_DATA_HOME", (dir.path() + "/data").toUtf8());
    QSettings config(dir.path() + "/config/albert/config", QSettings::IniFormat);
    config.setValue("ollama/enabled", true);
    config.setValue("ollama/auto_start", false);
    config.setValue("applications/enabled", true);
    config.setValue("telemetry", false);
    config.setValue("showTray", false);
    config.setValue("hotkey", "");  // Headless tests have no X11 display for global shortcuts.
    config.setValue("widgetsboxmodel/hideOnFocusLoss", false);
    config.setValue("widgetsboxmodel/window_width", 320); // Leave room for expansion on the 800px offscreen display.
    config.sync();
    QSettings state(dir.path() + "/data/albert/state", QSettings::IniFormat);
    state.setValue("last_used_version", albert::ALBERT_VERSION_STRING);
    state.sync();
    const auto applications_dir = dir.path() + "/data/applications";
    check(QDir().mkpath(applications_dir), "fixture application directory exists");
    QFile desktop(applications_dir + "/albert-hidden-fixture.desktop");
    check(desktop.open(QIODevice::WriteOnly), "fixture application can be written");
    desktop.write("[Desktop Entry]\nType=Application\nName=AlbertHiddenFixture\nExec=/bin/true\n");
    desktop.close();
    return albert::detail::run(argc, argv);
}
