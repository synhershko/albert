#include <albert/app.h>
#include <albert/config.h>
#include <albert/globalqueryhandler.h>
#include <albert/item.h>
#include <albert/querycontext.h>
#include <albert/usagescoring.h>
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListView>
#include <QSaveFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBrowser>
#include <QTimer>

namespace albert::detail { int run(int, char **); }

static void check(bool ok, const char *message)
{
    if (!ok) qFatal("Obsidian workflow test failed: %s", message);
}

static void writeNote(const QString &path, const QByteArray &content = "ContentOnlyToken\n")
{
    check(QDir().mkpath(QFileInfo(path).absolutePath()), "note directory exists");
    QFile file(path);
    check(file.open(QIODevice::WriteOnly), "note can be created");
    check(file.write(content) == content.size(), "note contents written");
}

static void writeVaults(const QJsonObject &vaults)
{
    const auto path = QString::fromStdString(
        (albert::app().configLocation().parent_path() / "obsidian" / "obsidian.json").string());
    check(QDir().mkpath(QFileInfo(path).absolutePath()), "Obsidian config directory exists");
    QSaveFile file(path);
    check(file.open(QIODevice::WriteOnly), "Obsidian config can be written");
    file.write(QJsonDocument(QJsonObject{{"vaults", vaults}}).toJson());
    check(file.commit(), "Obsidian config is replaced atomically");
}

class Context : public albert::QueryContext
{
public:
    const albert::QueryHandler &handler_;
    QString text;
    QString prefix;
    albert::UsageScoring scoring{false, 0, {}};

    explicit Context(const albert::QueryHandler &handler) : handler_(handler) {}
    bool isValid() const override { return true; }
    const albert::QueryHandler &handler() const override { return handler_; }
    QString trigger() const override { return prefix; }
    QString query() const override { return text; }
    const albert::UsageScoring &usageScoring() const override { return scoring; }
};

static void runWorkflow()
{
    auto *handler = albert::app().extension<albert::GlobalQueryHandler>("obsidian");
    check(handler, "Obsidian participates in global search before its config exists");
    Context context(*handler);
    context.text = "Roadmap";
    check(handler->rankItems(context).empty(), "missing config yields no matches");

    const auto fixture_dir = QString::fromStdString(
        albert::app().configLocation().parent_path().parent_path().string());
    const auto vault = fixture_dir + "/FirstVault";
    const auto note_path = vault + "/Quarterly Roadmap.md";
    const QByteArray full_note = "---\ntags: [planning]\n---\n\n# Quarterly Roadmap\n\n"
                                 "ContentOnlyToken **bold** שלום\n\n## Milestones\n- Ship\n";
    const auto body = QString::fromUtf8("ContentOnlyToken **bold** שלום\n\n## Milestones\n- Ship\n");
    writeNote(note_path, full_note);
    writeNote(vault + "/Projects/Nested Plan.md");
    QJsonObject vaults{{"first", QJsonObject{{"path", vault}}}};
    writeVaults(vaults);
    check(QTest::qWaitFor([&] { return handler->rankItems(context).size() == 1; }),
          "first-time config is discovered without reloading the plugin");

    QWidget *launcher = nullptr;
    for (auto *widget : QApplication::topLevelWidgets())
        if (widget->inherits("Window")) launcher = widget;
    check(launcher, "launcher exists");
    auto *results = launcher->findChild<QListView *>("resultsList");
    check(results, "launcher results exist");
    albert::app().show("roadmap");
    check(QTest::qWaitFor([&] {
        return results->isVisible() && results->model()->rowCount() == 1
            && results->model()->index(0, 0).data().toString() == "Quarterly Roadmap";
    }), "ordinary input displays a case-insensitive note title match without a trigger");

    auto *input = launcher->findChild<QWidget *>("inputLine");
    auto *action_list = launcher->findChild<QListView *>("actionList");
    check(input && action_list, "launcher action controls exist");
    QTest::keyClick(input, Qt::Key_Right);
    check(QTest::qWaitFor([&] { return action_list->isVisible() && action_list->model()->rowCount() == 5; }),
          "all note actions appear in the launcher");
    action_list->setCurrentIndex(action_list->model()->index(1, 0));
    QTest::keyClick(input, Qt::Key_Return);
    check(QTest::qWaitFor([&] {
        auto *browser = launcher->findChild<QTextBrowser *>();
        return launcher->isVisible() && browser && browser->isVisible()
            && browser->toPlainText().contains("ContentOnlyToken bold שלום");
    }), "Quick view opens an inline Markdown preview through the launcher action");
    QTest::keyClick(input, Qt::Key_Escape);

    auto note = handler->rankItems(context).front().item;
    const auto actions = note->actions();
    check(actions.size() == 5 && actions[0].id == "open" && actions[1].id == "preview",
          "notes expose Open, Quick view, and three clipboard variants");
    check(actions[1].preview && !actions[1].hide_on_activation, "Quick view stays in the launcher");
    {
        std::unique_ptr<QWidget> preview(actions[1].preview());
        const auto *browser = qobject_cast<QTextBrowser *>(preview.get());
        check(browser && browser->isReadOnly() && browser->toPlainText().contains("ContentOnlyToken bold שלום"),
              "Quick view renders the note as Markdown");
    }
    actions[2].function();
    check(QApplication::clipboard()->text() == QString::fromUtf8(full_note), "copy full preserves raw Markdown");
    actions[3].function();
    check(QApplication::clipboard()->text() == "Quarterly Roadmap", "copy title uses the displayed title");
    actions[4].function();
    check(QApplication::clipboard()->text() == body, "copy body excludes properties and the leading H1");

    const std::vector<std::pair<QByteArray, QString>> body_cases{
        {"# Heading\n\nBody\n", "Body\n"},
        {"Title\n=====\n\nBody\n", "Body\n"},
        {"---\ntags: []\n...\nBody\n", "Body\n"},
        {"---\r\ntags: []\r\n---\r\n\r\n# Title\r\n\r\nBody\r\n", "Body\r\n"},
        {"\xef\xbb\xbf---\ntags: []\n---\n# Title\nBody\n", "Body\n"},
        {"## Section\nBody\n", "## Section\nBody\n"},
        {"Plain body\n\n# Later heading\n", "Plain body\n\n# Later heading\n"},
        {"---\nUnclosed properties\n", "---\nUnclosed properties\n"},
        {"", ""}
    };
    for (const auto &[content, expected] : body_cases)
    {
        writeNote(note_path, content);
        actions[4].function();
        check(QApplication::clipboard()->text() == expected, "copy body handles Markdown variants and reads current content");
    }
    check(QFile::remove(note_path), "previewed note can be removed");
    QApplication::clipboard()->setText("Keep clipboard");
    actions[2].function();
    check(QApplication::clipboard()->text() == "Keep clipboard", "failed reads preserve clipboard contents");
    check(!actions[1].preview(), "Quick view handles a note removed after selection");
    writeNote(note_path, full_note);

    context.text = "ContentOnlyToken";
    check(handler->rankItems(context).empty(), "note contents do not match title search");
    context.text = "NoSuchNote";
    check(handler->rankItems(context).empty(), "unmatched global input does not offer note creation");
    context.prefix = "obsidian ";
    check(handler->rankItems(context).size() == 1, "triggered input still offers note creation");
    context.prefix.clear();

    writeNote(vault + "/Fresh Root Note.md");
    context.text = "Fresh Root";
    check(QTest::qWaitFor([&] { return handler->rankItems(context).size() == 1; }),
          "new notes in the vault root become searchable");
    check(QFile::rename(vault + "/Fresh Root Note.md", vault + "/Renamed Note.md"), "note renamed");
    check(QTest::qWaitFor([&] { return handler->rankItems(context).empty(); }),
          "renamed titles stop matching their old names");
    context.text = "Renamed";
    check(handler->rankItems(context).size() == 1, "renamed titles match their new names");
    check(QFile::remove(vault + "/Renamed Note.md"), "note deleted");
    check(QTest::qWaitFor([&] { return handler->rankItems(context).empty(); }),
          "deleted notes disappear from search");

    writeNote(vault + "/New Folder/Deep Note.md");
    context.text = "Deep Note";
    check(QTest::qWaitFor([&] { return handler->rankItems(context).size() == 1; }),
          "notes in newly created subdirectories become searchable");
    writeNote(vault + "/New Folder/Later Note.md");
    context.text = "Later Note";
    check(QTest::qWaitFor([&] { return handler->rankItems(context).size() == 1; }),
          "new subdirectories remain watched");

    const auto second = fixture_dir + "/SecondVault";
    writeNote(second + "/Second Vault Note.md");
    vaults.insert("second", QJsonObject{{"path", second}});
    writeVaults(vaults);
    context.text = "Second Vault Note";
    check(QTest::qWaitFor([&] { return handler->rankItems(context).size() == 1; }),
          "new vaults are indexed after atomic config replacement");
    context.text = "Nested Plan";
    check(handler->rankItems(context).size() == 1, "multiple vaults do not duplicate note results");
    vaults.remove("first");
    writeVaults(vaults);
    check(QTest::qWaitFor([&] { return handler->rankItems(context).empty(); }),
          "removed vaults disappear after another atomic config replacement");

    qInfo("Obsidian global search workflow checks passed");
    albert::App::quit();
}

static void scheduleWorkflow()
{
    auto *timer = new QTimer(QCoreApplication::instance());
    QObject::connect(timer, &QTimer::timeout, timer, [timer, attempts = 0]() mutable {
        if (albert::app().extensions().contains("obsidian"))
        {
            timer->stop();
            runWorkflow();
        }
        else check(++attempts < 100, "Obsidian loads before timeout");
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
    config.setValue("obsidian/enabled", true);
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
