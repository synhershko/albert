#include <albert/app.h>
#include <albert/config.h>
#include <albert/indexqueryhandler.h>
#include <albert/plugininstance.h>
#include <albert/querycontext.h>
#include <albert/usagescoring.h>
#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QListView>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

namespace albert::detail { int run(int, char **); }

static void check(bool ok, const char *message)
{
    if (!ok) qFatal("Files search workflow failed: %s", message);
}

class Context : public albert::QueryContext
{
public:
    const albert::QueryHandler &handler_;
    QString text;
    bool valid = true;
    albert::UsageScoring scoring{false, 0, {}};
    explicit Context(const albert::QueryHandler &handler) : handler_(handler) {}
    bool isValid() const override { return valid; }
    const albert::QueryHandler &handler() const override { return handler_; }
    QString trigger() const override { return {}; }
    QString query() const override { return text; }
    const albert::UsageScoring &usageScoring() const override { return scoring; }
};

static void runChecks()
{
    auto *handler = albert::app().extension<albert::IndexQueryHandler>("files");
    check(handler, "Files global handler loads");
    Context context(*handler);
    context.text = "warpsearch/web";
    check(QTest::qWaitFor([&] { return handler->rankItems(context).size() == 1; }),
          "relative path is indexed with full-path option disabled and overlapping roots");
    const auto exact = handler->rankItems(context).front();
    check(exact.item->id().endsWith("/warpsearch/web") && exact.score == 1.0,
          "exact suffix is a perfect match");
    context.text = "warpsearch";
    check(handler->rankItems(context).size() == 2, "plain query matches names, not descendants");
    context.text = "warpsearch/web/";
    check(handler->rankItems(context).size() == 1, "trailing slash lists only indexed immediate children");
    handler->setFuzzyMatching(true);
    for (const auto &text : {"warpsearh/web", "warpsearch/wbe", "warpsearch/README"})
    {
        context.text = text;
        check(handler->rankItems(context).empty(), "paths never use fuzzy matching or skip components");
    }
    handler->setFuzzyMatching(false);

    auto *plugin = dynamic_cast<albert::PluginInstance *>(handler);
    check(plugin, "Files plugin instance exists");
    std::unique_ptr<QWidget> config(plugin->buildConfigWidget());
    auto *full_path = config->findChild<QCheckBox *>("indexFilePathCheckBox");
    check(full_path && !full_path->isChecked(), "broad path matching is disabled by default");
    for (bool enabled : {true, false})
    {
        full_path->setChecked(enabled);
        check(plugin->settings()->value("index_file_path").toBool() == enabled,
              "changed option persists the new value");
        context.text = "warpsearch/web";
        check(handler->rankItems(context).size() == 1, "slash query remains strict in both modes");
        context.text = "warpsearch";
        check(QTest::qWaitFor([&] { return (handler->rankItems(context).size() > 2) == enabled; }),
              "ordinary queries broaden only when explicitly configured");
    }
    context.valid = false;
    context.text = "warpsearch/web";
    check(handler->rankItems(context).empty(), "cancelled path query returns no results");

    QWidget *window = nullptr;
    for (auto *widget : QApplication::topLevelWidgets())
        if (widget->inherits("Window")) window = widget;
    check(window, "launcher exists");
    auto *results = window->findChild<QListView *>("resultsList");
    check(results, "launcher results exist");
    albert::app().show("warpsearch/web");
    check(QTest::qWaitFor([&] {
        return results->isVisible() && results->model()->rowCount() == 1
            && results->model()->index(0, 0).data().toString() == "web";
    }), "untriggered relative path reaches Files through the launcher");
    albert::app().show(exact.item->id() + "/README.txt");
    check(QTest::qWaitFor([&] {
        return results->isVisible() && results->model()->rowCount() == 1
            && results->model()->index(0, 0).data().toString() == "README.txt";
    }), "absolute browsing still finds a file excluded by indexed MIME filters");
    qInfo("Files path search workflow checks passed");
    albert::App::quit();
}

static void scheduleChecks()
{
    auto *timer = new QTimer(QCoreApplication::instance());
    QObject::connect(timer, &QTimer::timeout, timer, [timer, attempts = 0]() mutable {
        if (albert::app().extensions().contains("files"))
        {
            timer->stop();
            runChecks();
        }
        else check(++attempts < 100, "Files loads before timeout");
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
    const auto root = dir.path() + "/code";
    for (const auto &path : {"warpsearch/web/child", "warpsearch/src/web", "web/warpsearch",
                             "warpsearch/node_modules/pkg", "warpsearch/_private"})
        check(QDir().mkpath(root + '/' + path), "fixture folder created");
    QFile file(root + "/warpsearch/web/README.txt");
    check(file.open(QIODevice::WriteOnly), "fixture file created");
    file.write("test");
    file.close();
    QSettings config(dir.path() + "/config/albert/config", QSettings::IniFormat);
    config.setValue("files/enabled", true);
    const QStringList roots{root, root + "/warpsearch"};
    config.setValue("files/paths", roots);
    for (const auto &path : roots)
    {
        config.setValue("files/" + path + "/mimeFilters", QStringList{"inode/directory"});
        config.setValue("files/" + path + "/nameFilters",
                        QStringList{"(^|/)node_modules(/|$)", "(^|/)_[^/]*(/|$)"});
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
