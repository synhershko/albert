#include <albert/app.h>
#include <albert/config.h>
#include <QAbstractScrollArea>
#include <QApplication>
#include <QFile>
#include <QListView>
#include <QPlainTextEdit>
#include <QPointer>
#include <QScrollBar>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

namespace albert::detail { int run(int, char **); }

static void check(bool ok, const char *message)
{
    if (!ok) qFatal("Preview navigation test failed: %s", message);
}

static void runChecks(QWidget *window)
{
    auto *input = window->findChild<QPlainTextEdit *>("inputLine");
    auto *results = window->findChild<QListView *>("resultsList");
    auto *actions = window->findChild<QListView *>("actionList");
    check(input && results && actions, "launcher controls exist");
    QTemporaryDir fixtures;
    const QByteArray row = QByteArray("column,").repeated(30) + "last\n";
    const QList<QPair<QString, QByteArray>> cases{
        {"wide.csv", row.repeated(10)},
        {"wide.tsv", QByteArray(row).replace(',', '\t').repeated(10)},
        {"partial.csv", row.repeated(12000)},
        {"wide.txt", QByteArray(2000, 'x') + '\n'},
        {"narrow.txt", "short\n"}
    };
    for (const auto &[name, contents] : cases)
    {
        qInfo() << "Checking" << name;
        const auto path = fixtures.filePath(name);
        QFile file(path);
        check(file.open(QIODevice::WriteOnly), "fixture opens");
        check(file.write(contents) == contents.size(), "fixture written");
        file.close();
        albert::app().show(path);
        check(QTest::qWaitFor([&] {
            return results->isVisible() && results->model()->rowCount() == 1
                && results->model()->index(0, 0).data().toString() == name;
        }), "file appears in results");
        QTest::keyClick(input, Qt::Key_Right);
        check(QTest::qWaitFor([&] {
            return actions->isVisible() && actions->model()->rowCount() > 1;
        }), "file actions open");
        actions->setCurrentIndex(actions->model()->index(1, 0));
        QTest::keyClick(input, Qt::Key_Return);
        QPointer<QAbstractScrollArea> preview;
        check(QTest::qWaitFor([&] {
            for (auto *area : window->findChildren<QAbstractScrollArea *>())
                if (area != input && area != results && area != actions && area->isVisible())
                {
                    preview = area;
                    break;
                }
            return preview && preview->height() > 100;
        }), "preview opens");
        auto *bar = preview->horizontalScrollBar();
        const bool wide = name != "narrow.txt";
        check(QTest::qWaitFor([&] { return (bar->maximum() > 0) == wide; }),
              "horizontal range matches fixture");
        const auto query = input->toPlainText();
        QTest::keyClick(input, Qt::Key_Right);
        check(preview && preview->isVisible(), "right arrow keeps preview open");
        check(!wide || bar->value() > 0, "right arrow scrolls wide preview");
        QTest::keyClick(input, Qt::Key_Left);
        check(preview && preview->isVisible() && bar->value() == 0,
              "left arrow scrolls back without closing preview");
        QTest::keyClick(input, Qt::Key_Left);
        check(preview && preview->isVisible(), "left boundary keeps preview open");
        bar->setValue(bar->maximum());
        QTest::keyClick(input, Qt::Key_Right);
        check(preview && preview->isVisible() && bar->value() == bar->maximum(),
              "right boundary keeps preview open");
        check(input->toPlainText() == query && !actions->isVisible(),
              "horizontal navigation preserves query and stays out of actions");
        QTest::keyClick(input, Qt::Key_Escape);
        check(!preview || !preview->isVisible(), "escape closes preview");
        check(QTest::qWaitFor([&] { return results->isVisible(); }), "results restored");
        window->hide();
    }
    qInfo("Preview navigation checks passed");
    albert::App::quit();
}

static void scheduleChecks()
{
    auto *timer = new QTimer(QCoreApplication::instance());
    QObject::connect(timer, &QTimer::timeout, timer, [timer, attempts = 0]() mutable {
        if (albert::app().extensions().contains("files"))
            for (auto *widget : QApplication::topLevelWidgets())
                if (widget->inherits("Window"))
                {
                    timer->stop();
                    runChecks(widget);
                    return;
                }
        check(++attempts < 100, "frontend and files plugin load");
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
    config.setValue("files/enabled", true);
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
