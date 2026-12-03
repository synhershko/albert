#include <albert/app.h>
#include <albert/config.h>
#include <albert/globalqueryhandler.h>
#include <QApplication>
#include <QImage>
#include <QLabel>
#include <QListView>
#include <QPlainTextEdit>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

namespace albert::detail { int run(int, char **); }

static void check(bool ok, const char *message)
{
    if (!ok) qFatal("Command mode test failed: %s", message);
}

static void runChecks()
{
    auto *handler = albert::app().extension<albert::QueryHandler>("commandline");
    check(handler && handler->defaultTrigger() == "!" && !handler->allowTriggerRemap(),
          "commands require the fixed ! trigger");
    check(!dynamic_cast<albert::GlobalQueryHandler *>(handler),
          "commands cannot participate in ordinary search");

    QWidget *window = nullptr;
    for (auto *widget : QApplication::topLevelWidgets())
        if (widget->inherits("Window")) window = widget;
    check(window, "launcher exists");
    auto *notice = window->findChild<QLabel *>("commandModeNotice");
    auto *input = window->findChild<QPlainTextEdit *>("inputLine");
    auto *results = window->findChild<QListView *>("resultsList");
    check(notice && input && results, "command UI exists");
    QSignalSpy queries(window, SIGNAL(queryChanged(albert::detail::Query*)));
    check(queries.isValid(), "query changes can be observed");
    const auto setInput = [&](const QString &text) {
        const auto count = queries.size();
        input->setPlainText(text);
        check(QTest::qWaitFor([&] { return queries.size() > count; }), "new input is processed");
    };

    const auto borderColor = [&] {
        const auto image = window->grab().toImage();
        const auto point = window->contentsRect().topLeft()
            + QPoint(window->contentsRect().width() / 2, 2);
        return image.pixelColor(point * image.devicePixelRatio());
    };
    albert::app().show("ordinary search");
    check(QTest::qWaitFor([&] { return window->isVisible(); }), "launcher shown");
    const auto normal_border = borderColor();

    for (const auto &text : {"!", "! ", "!ls", "! ls -la", "!echo hello | cat"})
    {
        setInput(text);
        check(QTest::qWaitFor([&] { return notice->isVisible(); }), "leading ! enters shell mode");
        check(notice->text().contains("Enter executes"), "execution notice is explicit");
        check(borderColor() == QColor("#dc3545"), "shell mode paints a red frame even with zero theme border");
    }

    setInput("!command_mode_test_unknown_command");
    check(QTest::qWaitFor([&] {
        return results->isVisible() && results->model()->rowCount() == 1
            && results->model()->index(0, 0).data().toString() == "I'm Feeling Lucky";
    }), "explicit commands still offer execution for scripts and aliases");
    check(window->grab().save("/tmp/albert-command-mode.png"), "shell mode screenshot saved");

    for (const auto &text : {"ls", ">ls", "cmd ls", " !ls", "\t!ls", "echo !hello", ""})
    {
        setInput(text);
        check(QTest::qWaitFor([&] { return !notice->isVisible(); }), "non-leading ! and old triggers leave shell mode");
        check(borderColor() == normal_border, "leaving shell mode restores the theme frame");
    }
    qInfo("Command trigger and red frame workflow checks passed");
    albert::App::quit();
}

static void scheduleChecks()
{
    auto *timer = new QTimer(QCoreApplication::instance());
    QObject::connect(timer, &QTimer::timeout, timer, [timer, attempts = 0]() mutable {
        if (albert::app().extensions().contains("commandline"))
        {
            timer->stop();
            runChecks();
        }
        else check(++attempts < 100, "command plugin loads");
    });
    timer->start(100);
}
Q_COREAPP_STARTUP_FUNCTION(scheduleChecks)

int main(int argc, char **argv)
{
    QTemporaryDir dir;
    check(dir.isValid(), "isolated test directory exists");
    qputenv("XDG_CONFIG_HOME", (dir.path() + "/config").toUtf8());
    qputenv("XDG_CACHE_HOME", (dir.path() + "/cache").toUtf8());
    qputenv("XDG_DATA_HOME", (dir.path() + "/data").toUtf8());
    QSettings config(dir.path() + "/config/albert/config", QSettings::IniFormat);
    config.setValue("commandline/enabled", true);
    config.setValue("commandline/trigger", "cmd "); // Legacy custom settings must not bypass !.
    config.setValue("telemetry", false);
    config.setValue("showTray", false);
    config.setValue("hotkey", "");
    config.setValue("widgetsboxmodel/hideOnFocusLoss", false);
    config.setValue("widgetsboxmodel/window_border_width", 0);
    config.sync();
    QSettings state(dir.path() + "/data/albert/state", QSettings::IniFormat);
    state.setValue("last_used_version", albert::ALBERT_VERSION_STRING);
    state.sync();
    return albert::detail::run(argc, argv);
}
