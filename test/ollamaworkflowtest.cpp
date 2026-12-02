#include <albert/app.h>
#include <albert/config.h>
#include "../plugins/widgetsboxmodel/src/resultitemmodel.h"
#include <QApplication>
#include <QClipboard>
#include <QPushButton>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListView>
#include <QSettings>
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
    int chats = 0;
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
                    body = R"({"models":[{"name":"qwen3:test"}]})";
                    if (scenario == "models-error")
                        status = "503 Service Unavailable";
                }
                else if (path == "/api/chat")
                {
                    ++chats;
                    const auto request = QJsonDocument::fromJson(buffer.mid(end + 4)).object();
                    check(request["model"].toString() == "qwen3:test", "selected installed model");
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

    for (const auto &mode : {"return", "keypad", "mouse", "action", "markdown", "chat-error", "invalid-answer", "models-error"})
    {
        scenario = mode;
        albert::app().show("ai private workflow prompt " + scenario);
        check(QTest::qWaitFor([&] {
            return results->isVisible() && results->isEnabled() && results->currentIndex().isValid()
                && results->currentIndex().data(SubTextRole).toString() == "private workflow prompt " + scenario;
        }),
              "query has a selected result");
        const auto chats_before = chats;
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
                               : "Workflow answer";
        const auto displayed = QTest::qWaitFor([&] {
            for (auto *browser : window->findChildren<QTextBrowser *>())
                if (browser->isVisible() && browser->toPlainText().startsWith(expected))
                    return true;
            return false;
        });
        if (!displayed)
        {
            qWarning() << "Failed scenario:" << scenario << "window visible:" << window->isVisible();
            for (auto *browser : window->findChildren<QTextBrowser *>())
                qWarning() << "Browser visible:" << browser->isVisible() << "text:" << browser->toPlainText();
        }
        check(displayed, "Enter/click displays the answer or a useful error");
        check(window->isVisible(), "answer keeps launcher open");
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
        check(chats == chats_before + (scenario == "models-error" ? 0 : 1), "exactly one chat per activation");
        QTest::keyClick(input, Qt::Key_Escape);
        QTest::qWait(50);
    }

    QFile log(QString::fromStdString((albert::app().cacheLocation() / "albert.log").string()));
    check(log.open(QIODevice::ReadOnly), "persistent log exists");
    const auto contents = log.readAll();
    check(contents.contains("Sending Ollama chat request") && contents.contains("Ollama answer received")
          && contents.contains("Ollama request failed") && contents.contains("Failed to fetch Ollama models"),
          "request diagnostics persisted");
    check(!contents.contains("private workflow prompt") && !contents.contains("Workflow answer"),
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
    config.sync();
    QSettings state(dir.path() + "/data/albert/state", QSettings::IniFormat);
    state.setValue("last_used_version", albert::ALBERT_VERSION_STRING);
    state.sync();
    return albert::detail::run(argc, argv);
}
