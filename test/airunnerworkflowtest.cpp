#include <albert/app.h>
#include <albert/config.h>
#include "../plugins/widgetsboxmodel/src/resultitemmodel.h"
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QListView>
#include <QTextBrowser>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

namespace albert::detail { int run(int, char **); }

static void check(bool ok, const char *message)
{
    if (!ok) qFatal("AI CLI workflow test failed: %s", message);
}

static QList<QWidget *> runWindows()
{
    QList<QWidget *> result;
    for (auto *w : QApplication::topLevelWidgets())
        if (w->objectName() == "aiRunWindow") result.append(w);
    return result;
}

static void runWorkflow()
{
    QWidget *launcher = nullptr;
    for (auto *w : QApplication::topLevelWidgets())
        if (w->inherits("Window")) launcher = w;
    check(launcher, "launcher exists");
    auto *input = launcher->findChild<QWidget *>("inputLine");
    auto *results = launcher->findChild<QListView *>("resultsList");
    check(input && results, "launcher controls exist");
    const QString prompt = "private CLI workflow prompt 'quoted' $(touch nope)\nsecond line שלום";
    qputenv("AI_TEST_PROMPT", prompt.toUtf8());

    for (const auto &id : {"claude", "codex"})
    {
        albert::app().show(QString(id) + " " + prompt);
        check(QTest::qWaitFor([&] {
            return results->isVisible() && results->isEnabled() && results->currentIndex().isValid()
                && results->currentIndex().data(SubTextRole).toString() == QString(prompt).replace('\n', ' ');
        }), "trigger selects the CLI item with its multiline prompt");
        check(runWindows().empty(), "typing does not start a task");
        QTest::keyClick(input, Qt::Key_Return);
        check(QTest::qWaitFor([&] { return runWindows().size() == 1; }), "Enter opens exactly one detached window");
        QPointer<QWidget> run = runWindows().first();
        check(run->isWindow() && run->parent() == nullptr, "run window is independent of launcher");
        check(!launcher->isVisible(), "launcher hides after activation");
        albert::app().show("unrelated new query");
        check(run->isVisible(), "new queries preserve the running window");
        QTest::keyClick(input, Qt::Key_Escape);
        auto *close = run->findChild<QPushButton *>("closeRun");
        check(QTest::qWaitFor([&] { return close->isEnabled(); }), "CLI completes after its query is destroyed");
        check(run->findChild<QLabel *>("runStatus")->text().startsWith("Done"), "CLI invocation succeeds");
        const auto answer = run->findChild<QTextBrowser *>("runOutput")->toPlainText();
        check(answer.contains("Hello") && answer.contains("🌍"), "CLI response is displayed");
        run->findChild<QPushButton *>("copyOutput")->click();
        check(QApplication::clipboard()->text().contains("Hello"), "copy action copies the response");
        close->click();
        check(QTest::qWaitFor([&] { return run.isNull(); }), "one click closes the completed window");
    }
    QFile log(QString::fromStdString((albert::app().cacheLocation() / "albert.log").string()));
    check(log.open(QIODevice::ReadOnly), "diagnostics log exists");
    check(!log.readAll().contains("private CLI workflow prompt"), "plugin does not log prompts");
    qInfo("Claude and Codex launcher workflow checks passed");
    albert::App::quit();
}

static void scheduleWorkflow()
{
    auto *timer = new QTimer(QCoreApplication::instance());
    QObject::connect(timer, &QTimer::timeout, timer, [timer, attempts = 0]() mutable {
        if (albert::app().extensions().contains("claude") && albert::app().extensions().contains("codex"))
        {
            timer->stop();
            runWorkflow();
        }
        else check(++attempts < 100, "CLI plugins load before timeout");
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
    qputenv("AI_TEST_DIRECTORY", dir.path().toUtf8());
    qputenv("AI_TEST_MODE", "success");
    QSettings config(dir.path() + "/config/albert/config", QSettings::IniFormat);
    for (const auto &id : {"claude", "codex"})
    {
        config.setValue(QString(id) + "/enabled", true);
        config.setValue(QString(id) + "/executable", AI_RUNNER_FIXTURE);
        config.setValue(QString(id) + "/working_directory", dir.path());
    }
    config.setValue("telemetry", false);
    config.setValue("showTray", false);
    config.setValue("hotkey", "");
    config.setValue("widgetsboxmodel/hideOnFocusLoss", false);
    config.sync();
    QSettings state(dir.path() + "/data/albert/state", QSettings::IniFormat);
    state.setValue("last_used_version", albert::ALBERT_VERSION_STRING);
    state.sync();
    return albert::detail::run(argc, argv);
}
