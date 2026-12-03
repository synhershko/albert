// SPDX-License-Identifier: MIT
#include <albert/app.h>
#include <albert/config.h>
#include <albert/item.h>
#include <albert/plugininstance.h>
#include <albert/rankedqueryhandler.h>
#include <albert/usagescoring.h>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListView>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <algorithm>
using namespace Qt::StringLiterals;
namespace albert::detail { int run(int, char **); }

static void check(bool ok, const char *message)
{ if (!ok) qFatal("To-do List workflow: %s", message); }

static void write(const QString &path, const QByteArray &bytes)
{
    check(QDir().mkpath(QFileInfo(path).absolutePath()), "create directory");
    QSaveFile file(path);
    check(file.open(QIODevice::WriteOnly), "open fixture");
    check(file.write(bytes) == bytes.size() && file.commit(), "write fixture");
}

class Context : public albert::QueryContext
{
public:
    const albert::QueryHandler &handler_;
    QString text;
    albert::UsageScoring scoring{false, 0, {}};
    explicit Context(const albert::QueryHandler &handler) : handler_(handler) {}
    bool isValid() const override { return true; }
    const albert::QueryHandler &handler() const override { return handler_; }
    QString trigger() const override { return u"todo "_s; }
    QString query() const override { return text; }
    const albert::UsageScoring &usageScoring() const override { return scoring; }
};

static void runWorkflow()
{
    auto *handler = albert::app().extension<albert::RankedQueryHandler>(u"todolist"_s);
    check(handler, "plugin loads");
    Context context(*handler);
    const auto find = [&](const QString &query, const QString &title) -> std::shared_ptr<albert::Item> {
        context.text = query;
        for (const auto &result : handler->rankItems(context))
            if (result.item->text() == title) return result.item;
        return {};
    };
    const auto act = [](const std::shared_ptr<albert::Item> &item, const QString &id) {
        check(bool(item), "action target exists");
        for (const auto &action : item->actions())
            if (action.id == id) { action.function(); return; }
        check(false, "action exists");
    };
    if (qEnvironmentVariableIsSet("TODO_TEST_NO_OBSIDIAN"))
    {
        check(!albert::app().extensions().contains(u"obsidian"_s), "no Obsidian hard dependency");
        context.text = {};
        const auto results = handler->rankItems(context);
        check(std::ranges::any_of(results, [](const auto &r) { return r.item->subtext().contains(u"Enable the Obsidian"); }), "missing dependency is actionable");
        auto *plugin = dynamic_cast<albert::PluginInstance *>(handler);
        check(plugin, "settings available without Obsidian");
        std::unique_ptr<QWidget> settings(plugin->buildConfigWidget());
        const auto combos = settings->findChildren<QComboBox *>();
        check(!combos.isEmpty() && combos.first()->findData(u"todoist"_s) >= 0, "Todoist selectable without Obsidian");
        albert::App::quit();
        return;
    }
    check(QTest::qWaitFor([&] { return bool(find(u"overdue"_s, u"Existing proposal"_s)); }), "vault tasks discovered on startup");
    auto proposal = find(u"overdue"_s, u"Existing proposal"_s);
    check(proposal->subtext().contains(u"Overdue"), "overdue label visible");
    check(proposal->subtext().contains(u"Normal priority"), "legacy task defaults to Normal in display");
    check(!find(u"Existing proposal"_s, u"Create: Existing proposal"_s), "matching task is not offered as an add");
    check(!find(u"overdue nonexistent"_s, u"Create: overdue nonexistent"_s), "empty filter does not become capture");
    check(!find(u"search nonexistent"_s, u"Create: search nonexistent"_s), "explicit search does not become capture");
    check(bool(find(u"today"_s, u"Existing proposal"_s)), "today includes overdue work");
    check(bool(find(u"list Work"_s, u"Existing proposal"_s)), "list filter works");
    check(bool(find(u"lists"_s, u"Work"_s)), "named lists are discoverable");
    act(proposal, u"complete"_s);
    check(QTest::qWaitFor([&] { return bool(find(u"done"_s, u"Existing proposal"_s)); }), "completion persists and refreshes");
    check(!find(u"overdue"_s, u"Existing proposal"_s), "completed task leaves overdue view");
    auto completed = find(u"done"_s, u"Existing proposal"_s);
    act(completed, u"complete"_s);
    check(QTest::qWaitFor([&] { return bool(find(u"overdue"_s, u"Existing proposal"_s)); }), "completed task can reopen");

    const auto implicit = u"Capture fallback due:tomorrow priority:high"_s;
    auto implicit_item = find(implicit, u"Create: Capture fallback"_s);
    auto explicit_item = find(u"add "_s + implicit, u"Create: Capture fallback"_s);
    check(implicit_item && explicit_item && implicit_item->subtext() == explicit_item->subtext(), "unmatched search is equivalent to explicit add");
    check(implicit_item->subtext().contains(u"High priority"), "capture preview reflects explicit priority");
    act(implicit_item, u"create"_s);
    check(QTest::qWaitFor([&] { return bool(find(u"upcoming"_s, u"Capture fallback"_s)); }), "implicit add persists task");
    check(find(u"upcoming"_s, u"Capture fallback"_s)->subtext().contains(u"High priority"), "priority persisted to note");
    QTimer::singleShot(0, [] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        check(dialog, "task edit dialog opens");
        auto *priority = dialog->findChild<QComboBox *>(u"taskPriority"_s);
        check(priority && priority->currentText() == u"High", "priority editor shows saved value");
        priority->setCurrentIndex(priority->findText(u"Low"_s));
        dialog->accept();
    });
    act(find(u"upcoming"_s, u"Capture fallback"_s), u"edit"_s);
    check(QTest::qWaitFor([&] { auto task = find(u"upcoming"_s, u"Capture fallback"_s); return task && task->subtext().contains(u"Low priority"); }), "edited priority persists and updates display");

    const auto add = u"add Follow up due:tomorrow remind:tomorrow@09:00 list:Work"_s;
    act(find(add, u"Create: Follow up"_s), u"create"_s);
    check(QTest::qWaitFor([&] { return bool(find(u"upcoming"_s, u"Follow up"_s)); }), "capture creates a note with dates");
    auto followup = find(u"upcoming"_s, u"Follow up"_s);
    const auto original_due = followup->subtext().section(u" · "_s, 1, 1);
    act(followup, u"snooze"_s);
    check(QTest::qWaitFor([&] {
        auto fresh = find(u"upcoming"_s, u"Follow up"_s);
        return fresh && fresh->subtext() != followup->subtext();
    }), "reminder can be snoozed");
    check(find(u"upcoming"_s, u"Follow up"_s)->subtext().contains(original_due), "snooze preserves due date");

    const auto fixture = QString::fromStdString(albert::app().configLocation().parent_path().parent_path().string());
    const auto path = fixture + u"/Vault/proposal.md"_s;
    QFile note(path);
    check(note.open(QIODevice::ReadOnly), "note still readable");
    auto contents = note.readAll();
    note.close();
    check(contents.contains("unrelated: [a, b]\n") && contents.endsWith("# Context\nPreserve this body.\n"), "edits preserve other properties and body");
    auto stale = find(u"overdue"_s, u"Existing proposal"_s);
    contents.replace("Existing proposal", "Externally edited proposal");
    write(path, contents);
    act(stale, u"complete"_s);
    check(QTest::qWaitFor([&] { return bool(find(u"overdue"_s, u"Externally edited proposal"_s)); }), "external changes are reindexed and stale writes rejected");
    check(!find(u"done"_s, u"Externally edited proposal"_s), "stale action did not overwrite note");

    albert::app().show(u"todo search Follow up"_s);
    check(QTest::qWaitFor([] {
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *list = widget->findChild<QListView *>(u"resultsList"_s); list && list->isVisible())
                for (int row = 0; row < list->model()->rowCount(); ++row)
                    if (list->model()->index(row, 0).data().toString() == u"Follow up") return true;
        return false;
    }), "tasks render through the actual launcher");

    const auto urgent = [&](const QString &title, const QString &due) {
        const auto query = u"add "_s + title + u" priority:urgent due:"_s + due;
        act(find(query, u"Create: "_s + title), u"create"_s);
        check(QTest::qWaitFor([&] { return bool(find(u"search "_s + title, title)); }), "urgent fixture created");
    };
    urgent(u"Urgent later"_s, u"tomorrow"_s);
    urgent(u"Urgent earlier"_s, QDate::currentDate().addDays(-2).toString(Qt::ISODate));
    context.text = u"top"_s;
    const auto ranked = handler->rankItems(context);
    check(ranked.size() >= 2 && ranked[0].item->text() == u"Urgent earlier" && ranked[1].item->text() == u"Urgent later",
          "top tasks sorted by priority and due date");
    QWidget *launcher = nullptr;
    for (auto *widget : QApplication::topLevelWidgets()) if (widget->inherits("Window")) launcher = widget;
    check(launcher, "launcher available");
    auto *input = launcher->findChild<QPlainTextEdit *>(u"inputLine"_s);
    auto *list = launcher->findChild<QListView *>(u"resultsList"_s);
    check(input && list, "input and result widgets available");
    albert::app().show(u"todo"_s);
    check(QTest::qWaitFor([&] { return list->isVisible() && list->model()->rowCount() > 0 && list->model()->index(0, 0).data().toString() == u"todo•"; }), "bare todo resolves to its trigger");
    QTest::keyClick(input, Qt::Key_Return);
    check(QTest::qWaitFor([&] { return input->toPlainText() == u"todo " && list->model()->rowCount() > 1 && list->model()->index(0, 0).data().toString() == u"Show top tasks"; }), "bare todo Enter opens the task overview");
    QTest::keyClick(input, Qt::Key_Return);
    check(QTest::qWaitFor([&] {
        return input->toPlainText() == u"todo top" && list->model()->rowCount() >= 2
            && list->model()->index(0, 0).data().toString() == u"Urgent earlier"
            && list->model()->index(1, 0).data().toString() == u"Urgent later";
    }), "empty submission shows ordered tasks without completing one");
    check(bool(find(u"overdue"_s, u"Urgent earlier"_s)), "empty submission did not mutate tasks");

    write(fixture + u"/config/obsidian/obsidian.json"_s, "{\"vaults\":{}}");
    check(QTest::qWaitFor([&] { return !find(u"upcoming"_s, u"Follow up"_s); }), "removing vault clears tasks");
    act(followup, u"complete"_s); // Provider-generation guard must reject this retained result.
    check(!find(u"done"_s, u"Follow up"_s), "removed-vault action is invalidated");
    qInfo("To-do List workflow checks passed");
    albert::App::quit();
}

static void scheduleWorkflow()
{
    auto *timer = new QTimer(QCoreApplication::instance());
    QObject::connect(timer, &QTimer::timeout, timer, [timer, attempts = 0]() mutable {
        if (albert::app().extensions().contains(u"todolist"_s)) { timer->stop(); runWorkflow(); }
        else check(++attempts < 100, "plugin loads before timeout");
    });
    timer->start(100);
}
Q_COREAPP_STARTUP_FUNCTION(scheduleWorkflow)

int main(int argc, char **argv)
{
    QTemporaryDir dir;
    check(dir.isValid(), "test directory exists");
    qputenv("XDG_CONFIG_HOME", (dir.path() + u"/config"_s).toUtf8());
    qputenv("XDG_CACHE_HOME", (dir.path() + u"/cache"_s).toUtf8());
    qputenv("XDG_DATA_HOME", (dir.path() + u"/data"_s).toUtf8());
    QSettings config(dir.path() + u"/config/albert/config"_s, QSettings::IniFormat);
    config.setValue(u"todolist/enabled"_s, true);
    config.setValue(u"todolist/local_reminders"_s, false);
    config.setValue(u"obsidian/enabled"_s, !qEnvironmentVariableIsSet("TODO_TEST_NO_OBSIDIAN"));
    config.setValue(u"telemetry"_s, false);
    config.setValue(u"showTray"_s, false);
    config.setValue(u"hotkey"_s, QString{});
    config.setValue(u"widgetsboxmodel/hideOnFocusLoss"_s, false);
    config.sync();
    QSettings state(dir.path() + u"/data/albert/state"_s, QSettings::IniFormat);
    state.setValue(u"last_used_version"_s, albert::ALBERT_VERSION_STRING);
    state.sync();
    const auto vault = dir.path() + u"/Vault"_s;
    write(vault + u"/proposal.md"_s, "---\ntype: task\ntitle: Existing proposal\nstatus: open\nproject: Work\ndue: "
          + QDate::currentDate().addDays(-1).toString(Qt::ISODate).toUtf8()
          + "\nunrelated: [a, b]\n---\n# Context\nPreserve this body.\n");
    write(dir.path() + u"/config/obsidian/obsidian.json"_s, QJsonDocument(QJsonObject{
        {u"vaults"_s, QJsonObject{{u"fixture"_s, QJsonObject{{u"path"_s, vault}}}}}}).toJson());
    return albert::detail::run(argc, argv);
}
