#include "runwindow.h"
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QTextBrowser>
#include <QLineEdit>
#include <QJsonArray>
#include <QProgressBar>
#include <QPointer>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <cstdio>
#ifdef Q_OS_UNIX
#include <signal.h>
#endif

using namespace airunner;

static void emitEvent(const QJsonObject &event)
{
    const auto bytes = QJsonDocument(event).toJson(QJsonDocument::Compact) + '\n';
    fwrite(bytes.constData(), 1, size_t(bytes.size()), stdout);
    fflush(stdout);
}

// The test executable doubles as both CLIs. Never contacts a model or uses credentials.
static int fixture(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const auto args = app.arguments().mid(1);
    const bool claude = args.first() == "-p";
    if (args != arguments(claude ? Provider::Claude : Provider::Codex)) return 81;
    QFile input;
    input.open(stdin, QIODevice::ReadOnly);
    if (claude)
    {
        const auto init = QJsonDocument::fromJson(input.readLine()).object();
        if (init["request"].toObject()["subtype"] != "initialize") return 84;
        const auto reply = QJsonDocument(QJsonObject{{"type", "control_response"}, {"response",
            QJsonObject{{"subtype", "success"}, {"request_id", init["request_id"]}, {"response", QJsonObject{}}}}})
            .toJson(QJsonDocument::Compact) + '\n';
        fwrite(reply.constData(), 1, size_t(reply.size()), stdout);
        fflush(stdout);
    }
    const auto prompt = claude
        ? QJsonDocument::fromJson(input.readLine()).object()["message"].toObject()["content"].toString().toUtf8()
        : input.readAll();
    if (prompt != qgetenv("AI_TEST_PROMPT")) return 82;
    if (QDir::currentPath() != qEnvironmentVariable("AI_TEST_DIRECTORY")) return 83;
    const auto mode = qEnvironmentVariable("AI_TEST_MODE");
    if (mode == "crash") std::abort();
    if (mode == "exit")
    {
        fputs("Please sign in from a terminal.\n", stderr);
        return 7;
    }
    if (mode == "hang")
    {
#ifdef Q_OS_UNIX
        signal(SIGTERM, SIG_IGN); // Exercise the forced-kill deadline.
#endif
        fputs("Ready to stop\n", stderr);
        fflush(stderr);
        return app.exec();
    }
    if (mode.startsWith("interactive"))
    {
        const bool asking = mode == "interactive-question";
        QJsonObject toolInput{{"command", "printf '%s' 'hello world'"}};
        if (asking)
            toolInput = {{"questions", QJsonArray{QJsonObject{
                {"question", "Which environment?"}, {"header", "Environment"},
                {"multiSelect", false}, {"options", QJsonArray{
                    QJsonObject{{"label", "Staging"}, {"description", "Test changes first"}},
                    QJsonObject{{"label", "Production"}, {"description", "Live environment"}}}}}}}};
        const QJsonObject request{{"type", "control_request"}, {"request_id", "approval-1"},
            {"parent_tool_use_id", "agent-1"}, {"request", QJsonObject{
                {"subtype", "can_use_tool"}, {"tool_name", asking ? "AskUserQuestion" : "Bash"},
                {"input", toolInput}}}};
        emitEvent(request);
        // Concurrent requests must keep their own IDs and inputs; canceled ones get no reply.
        auto second = request;
        second["request_id"] = "approval-2";
        emitEvent(second);
        if (mode == "interactive-cancel")
            emitEvent({{"type", "control_cancel_request"}, {"request_id", "approval-2"}});
        if (mode == "interactive-cancel-active")
            emitEvent({{"type", "control_cancel_request"}, {"request_id", "approval-1"}});
        if (mode == "interactive-crash")
        {
            QTimer::singleShot(600, &app, [] { QCoreApplication::exit(7); });
            return app.exec();
        }
        const int replies = mode.startsWith("interactive-cancel") ? 1 : 2;
        for (int index = 0; index < replies; ++index)
        {
            const int i = mode == "interactive-cancel-active" ? 2 : index + 1;
            const auto reply = QJsonDocument::fromJson(input.readLine()).object();
            const auto response = reply["response"].toObject();
            const auto decision = response["response"].toObject();
            if (reply["type"] != "control_response" || response["subtype"] != "success"
                || response["request_id"] != QString("approval-%1").arg(i)) return 85;
            const bool denied = mode == "interactive-deny";
            if (decision["behavior"] != (denied ? "deny" : "allow")) return 86;
            if (decision.contains("updatedPermissions")) return 87;
            if (!denied)
            {
                auto expected = toolInput;
                if (asking) expected["answers"] = QJsonObject{{"Which environment?", "Staging"}};
                if (decision["updatedInput"].toObject() != expected) return 88;
            }
        }
        if (mode == "interactive-background")
            emitEvent({{"type", "system"}, {"subtype", "session_state_changed"}, {"state", "running"}});
        emitEvent({{"type", "result"}, {"is_error", false},
                   {"result", "## First response\n\nPermission handled. **Ready** for more."}});
        if (mode == "interactive-background")
        {
            QThread::msleep(500);
            emitEvent({{"type", "system"}, {"subtype", "session_state_changed"}, {"state", "idle"}});
        }
        const auto next = QJsonDocument::fromJson(input.readLine()).object();
        if (next["type"] != "user" || !next["client_composed"].toBool()
            || next["message"].toObject()["content"] != "Follow up\n'quoted' $(touch nope)") return 89;
        emitEvent({{"type", "result"}, {"is_error", false}, {"result", "## Second response\n\nContext retained."}});
        if (mode == "interactive-background")
            emitEvent({{"type", "system"}, {"subtype", "session_state_changed"}, {"state", "idle"}});
        // Remain connected to prove Close shuts down an idle session too.
        return app.exec();
    }
    if (claude)
    {
        fputs("{\"type\":\"stream_event\",\"event\":{\"type\":\"message_start\"}}\n", stdout);
        fputs("{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\"Hello \"}}}\n", stdout);
        fputs("{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"text\",\"text\":\"Hello \"},{\"type\":\"tool_use\",\"name\":\"Read\"}]}}\n", stdout);
    }
    else
    {
        fputs("{\"type\":\"item.started\",\"item\":{\"type\":\"command_execution\",\"command\":\"pwd\"}}\n", stdout);
        fputs("{\"type\":\"item.completed\",\"item\":{\"type\":\"agent_message\",\"text\":\"Hello \"}}\n", stdout);
    }
    // Deliberately split a UTF-8 code point and a JSON record across writes.
    QByteArray final = claude
        ? QByteArray("{\"type\":\"result\",\"is_error\":false,\"result\":\"Hello 🌍\"}")
        : QByteArray("{\"type\":\"item.completed\",\"item\":{\"type\":\"agent_message\",\"text\":\"🌍\"}}");
    const auto split = final.indexOf("🌍") + 1;
    fwrite(final.constData(), 1, size_t(split), stdout);
    fflush(stdout);
    QTimer::singleShot(400, &app, [final, split, mode, claude] {
        const auto rest = final.mid(split);
        fwrite(rest.constData(), 1, size_t(rest.size()), stdout);
        if (mode == "event-error")
            fputs(claude ? "\n{\"type\":\"result\",\"is_error\":true,\"errors\":[\"Budget exceeded\"]}"
                         : "\n{\"type\":\"turn.failed\",\"error\":{\"message\":\"Budget exceeded\"}}", stdout);
        fflush(stdout);
        QCoreApplication::quit();
    });
    return app.exec();
}

class RunnerTest : public QObject
{
    Q_OBJECT
    QTemporaryDir directory_;
    const QString prompt_ = "--dangerously-skip-permissions 'quoted' $(touch nope) `id`\nsecond line שלום";

    RunWindow *window(Provider provider = Provider::Claude, const QString &program = {})
    {
        auto *w = new RunWindow(provider, program.isEmpty() ? QCoreApplication::applicationFilePath() : program,
                                directory_.path(), prompt_);
        w->show();
        return w;
    }
    static QPushButton *button(QWidget *w, const char *name) { return w->findChild<QPushButton *>(name); }
    static QString output(QWidget *w) { return w->findChild<QTextBrowser *>("runOutput")->toPlainText(); }
    static QString status(QWidget *w) { return w->findChild<QLabel *>("runStatus")->text(); }

private slots:
    void launchConfiguration()
    {
        const auto args = arguments(Provider::Claude);
        QCOMPARE(args.value(args.indexOf("--model") + 1), QString("claude-haiku-5-5"));
        QCOMPARE(args.value(args.indexOf("--input-format") + 1), QString("stream-json"));
        QCOMPARE(args.value(args.indexOf("--permission-prompt-tool") + 1), QString("stdio"));
        QCOMPARE(args.value(args.indexOf("--permission-mode") + 1), QString("manual"));
        const auto prompt = args.value(args.indexOf("--append-system-prompt") + 1);
        QVERIFY(prompt.contains("Sonnet") && prompt.contains("Opus") && prompt.contains("complexity"));
        QVERIFY(!args.contains("--dangerously-skip-permissions"));
        QVERIFY(!args.contains("--fallback-model"));
    }
    void init()
    {
        QVERIFY(directory_.isValid());
        qputenv("AI_TEST_PROMPT", prompt_.toUtf8());
        qputenv("AI_TEST_DIRECTORY", directory_.path().toUtf8());
        qputenv("AI_TEST_MODE", "success");
    }
    void cleanup()
    {
        for (auto *w : QApplication::topLevelWidgets())
            if (w->objectName() == "aiRunWindow") delete w;
    }
    void streaming_data()
    {
        QTest::addColumn<bool>("claude");
        QTest::newRow("Claude") << true;
        QTest::newRow("Codex") << false;
    }
    void streaming()
    {
        QFETCH(bool, claude);
        QPointer<RunWindow> w = window(claude ? Provider::Claude : Provider::Codex);
        QVERIFY(w->isWindow());
        QVERIFY(!w->parent());
        QVERIFY(!button(w, "closeRun")->isEnabled());
        QTRY_COMPARE(output(w).trimmed(), QString("Hello"));
        QVERIFY(button(w, "stopRun")->isEnabled());
        QVERIFY(!w->findChild<QPlainTextEdit *>("runActivity")->toPlainText().isEmpty());
        QTRY_VERIFY(button(w, "closeRun")->isEnabled());
        QVERIFY2(status(w).startsWith("Done"), qPrintable(status(w)));
        QCOMPARE(output(w), claude ? QString("Hello 🌍") : QString("Hello\n🌍"));
        button(w, "copyOutput")->click();
        QCOMPARE(QApplication::clipboard()->text(), claude ? QString("Hello 🌍") : QString("Hello \n\n🌍"));
        QVERIFY(w->isVisible());
        button(w, "closeRun")->click();
        QTRY_VERIFY(w.isNull());
        QVERIFY(!QFile::exists(directory_.filePath("nope")));
    }
    void errors_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<bool>("claude");
        for (const auto &mode : {"exit", "crash", "event-error"})
            for (bool claude : {true, false})
                QTest::newRow(qPrintable(QString("%1-%2").arg(mode).arg(claude))) << QString(mode) << claude;
    }
    void errors()
    {
        QFETCH(QString, mode);
        QFETCH(bool, claude);
        qputenv("AI_TEST_MODE", mode.toUtf8());
        auto *w = window(claude ? Provider::Claude : Provider::Codex);
        QTRY_VERIFY(button(w, "closeRun")->isEnabled());
        QVERIFY(!status(w).startsWith("Done"));
        if (mode != "crash")
            QVERIFY(w->findChild<QPlainTextEdit *>("runActivity")->toPlainText().contains(
                mode == "exit" ? "Please sign in" : "Budget exceeded"));
    }
    void missingExecutable()
    {
        auto *w = window(Provider::Claude, directory_.filePath("missing executable"));
        QTRY_VERIFY(button(w, "closeRun")->isEnabled());
        QVERIFY(status(w).startsWith("Could not start"));
    }
    void permissionsAndFollowUp_data()
    {
        QTest::addColumn<QString>("mode");
        for (const auto *mode : {"interactive-allow", "interactive-deny", "interactive-question",
                                 "interactive-cancel", "interactive-cancel-active", "interactive-background"})
            QTest::newRow(mode) << QString(mode);
    }
    void permissionsAndFollowUp()
    {
        QFETCH(QString, mode);
        qputenv("AI_TEST_MODE", mode.toUtf8());
        QPointer<RunWindow> w = window();
        auto *composer = w->findChild<QPlainTextEdit *>("followUp");
        auto *card = w->findChild<QWidget *>("permissionCard");
        auto *footer = w->findChild<QWidget *>("runFooter");
        QVERIFY(footer->findChild<QProgressBar *>());
        QVERIFY(footer->findChild<QLabel *>("runStatus"));
        QTRY_VERIFY(card->isVisible());
        QVERIFY(status(w).contains("Waiting for your response"));
        QVERIFY(!composer->isEnabled());
        QVERIFY(!button(w, "sendMessage")->isEnabled());
        const int replies = mode.startsWith("interactive-cancel") ? 1 : 2;
        for (int i = 0; i < replies; ++i)
        {
            if (mode == "interactive-question")
            {
                QVERIFY(!button(w, "allowPermission")->isEnabled());
                w->findChild<QLineEdit *>("questionAnswer")->setText("Staging");
            }
            else QVERIFY(w->findChild<QPlainTextEdit *>("permissionInput")->toPlainText().contains("printf"));
            button(w, mode == "interactive-deny" ? "denyPermission" : "allowPermission")->click();
        }
        if (mode == "interactive-background")
        {
            QTRY_VERIFY(output(w).contains("First response"));
            QVERIFY(!composer->isEnabled());
            QVERIFY(footer->findChild<QProgressBar *>()->isVisible());
        }
        QTRY_VERIFY(composer->isEnabled());
        QVERIFY(!card->isVisible());
        QVERIFY(!footer->findChild<QProgressBar *>()->isVisible());
        QVERIFY(output(w).contains("First response"));
        QVERIFY(!output(w).contains("##"));
        composer->setPlainText("Follow up\n'quoted' $(touch nope)");
        button(w, "sendMessage")->click();
        QVERIFY(!composer->isEnabled());
        QTRY_VERIFY(output(w).contains("Second response"));
        QVERIFY(output(w).contains("First response"));
        QVERIFY(output(w).contains("Follow up"));
        QTRY_VERIFY(composer->isEnabled());
        button(w, "copyOutput")->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("## Second response\n\nContext retained."));
        QVERIFY(!QFile::exists(directory_.filePath("nope")));
        button(w, "closeRun")->click();
        QTRY_VERIFY_WITH_TIMEOUT(w.isNull(), 5000);
    }
    void permissionLifecycle_data()
    {
        QTest::addColumn<bool>("crash");
        QTest::newRow("close-while-awaiting-permission") << false;
        QTest::newRow("process-exits-while-awaiting-permission") << true;
    }
    void permissionLifecycle()
    {
        QFETCH(bool, crash);
        qputenv("AI_TEST_MODE", crash ? "interactive-crash" : "interactive-allow");
        QPointer<RunWindow> w = window();
        auto *card = w->findChild<QWidget *>("permissionCard");
        QTRY_VERIFY(card->isVisible());
        if (crash)
        {
            QTRY_VERIFY(button(w, "closeRun")->isEnabled());
            QVERIFY(!card->isVisible());
            QVERIFY(!w->findChild<QPlainTextEdit *>("followUp")->isEnabled());
            QVERIFY(status(w).startsWith("Failed"));
        }
        w->close();
        QTRY_VERIFY_WITH_TIMEOUT(w.isNull(), 5000);
    }
    void missingDirectory()
    {
        auto *w = new RunWindow(Provider::Codex, QCoreApplication::applicationFilePath(),
                                directory_.filePath("missing"), prompt_);
        QVERIFY(button(w, "closeRun")->isEnabled());
        QVERIFY(status(w).startsWith("Working directory does not exist"));
        delete w;
    }
    void cancelAndClose()
    {
        qputenv("AI_TEST_MODE", "hang");
        QPointer<RunWindow> first = window();
        QPointer<RunWindow> second = window(Provider::Codex);
        QTRY_VERIFY(first->findChild<QPlainTextEdit *>("runActivity")->toPlainText().contains("Ready"));
        QTRY_VERIFY(second->findChild<QPlainTextEdit *>("runActivity")->toPlainText().contains("Ready"));
        button(first, "stopRun")->click();
        QTRY_VERIFY_WITH_TIMEOUT(button(first, "closeRun")->isEnabled(), 5000);
        QVERIFY(status(first).startsWith("Stopped"));
        QVERIFY(button(second, "stopRun")->isEnabled());
        second->close();
        QTRY_VERIFY_WITH_TIMEOUT(second.isNull(), 5000);
        button(first, "closeRun")->click();
        QTRY_VERIFY(first.isNull());
    }
    void destroyWhileStarting()
    {
        qputenv("AI_TEST_MODE", "hang");
        delete window();
    }
};

int main(int argc, char **argv)
{
    if (argc > 1 && (QByteArray(argv[1]) == "-p" || QByteArray(argv[1]) == "exec")) return fixture(argc, argv);
    QApplication app(argc, argv);
    RunnerTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "airunnertest.moc"
