#include "pluginbase.h"
#include <QDir>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <albert/icon.h>
#include <albert/standarditem.h>

using namespace Qt::StringLiterals;
namespace airunner
{
PluginBase::PluginBase(Provider provider) : provider_(provider) {}

PluginBase::~PluginBase()
{
    for (auto &window : windows_) delete window.data();
}

QString PluginBase::defaultTrigger() const { return providerName(provider_).toLower() + u' '; }
QString PluginBase::synopsis(const QString &) const { return tr("<question or task>"); }

QString PluginBase::executable() const
{
    const auto configured = settings()->value(u"executable"_s).toString().trimmed();
    if (!configured.isEmpty()) return configured;
    const auto command = providerName(provider_).toLower();
    auto found = QStandardPaths::findExecutable(command);
    if (found.isEmpty())
        found = QStandardPaths::findExecutable(command, {QDir::homePath() + u"/.local/bin"_s,
                                                       u"/opt/homebrew/bin"_s, u"/usr/local/bin"_s});
    return found.isEmpty() ? command : found;
}

QString PluginBase::directory() const
{
    const auto configured = settings()->value(u"working_directory"_s).toString().trimmed();
    return configured.isEmpty() ? QDir::homePath() : configured;
}

void PluginBase::launch(const QString &prompt)
{
    windows_.removeIf([](const auto &window) { return window.isNull(); });
    auto *window = new RunWindow(provider_, executable(), directory(), prompt);
    windows_.append(window);
    window->show();
    window->raise();
    window->activateWindow();
}

std::vector<albert::RankItem> PluginBase::rankItems(albert::QueryContext &context)
{
    const auto prompt = context.query();
    if (prompt.trimmed().isEmpty()) return {};
    const auto title = tr("Ask %1 in a new window").arg(providerName(provider_));
    std::vector<albert::Action> actions;
    actions.emplace_back(u"ask"_s, title, [this, prompt] {
        // Let the frontend finish hiding before focusing the independent window.
        QTimer::singleShot(0, this, [this, prompt] { launch(prompt); });
    });
    return {{albert::StandardItem::make(id(), title, prompt,
        [provider = provider_] { return albert::Icon::grapheme(provider == Provider::Claude ? u"✳"_s : u">_"_s); },
        std::move(actions)), 1.0}};
}

QWidget *PluginBase::buildConfigWidget()
{
    auto *widget = new QWidget;
    auto *layout = new QFormLayout(widget);
    auto *program = new QLineEdit(settings()->value(u"executable"_s).toString());
    program->setObjectName(u"cliExecutable"_s);
    program->setPlaceholderText(executable());
    layout->addRow(tr("Executable"), program);
    auto *cwd = new QLineEdit(settings()->value(u"working_directory"_s).toString());
    cwd->setObjectName(u"cliDirectory"_s);
    cwd->setPlaceholderText(QDir::homePath());
    layout->addRow(tr("Working directory"), cwd);
    auto *note = new QLabel(tr("Install %1 and sign in using its CLI in a terminal first. "
        "Enter an executable name or full path, without arguments. Runs use your CLI's existing "
        "configuration and permissions in the selected directory (your home directory by default). "
        "Each question opens a separate preview window with footer progress, Stop, Copy output and Close controls. "
        "Closing a running window stops its task; quitting Albert stops all tasks.").arg(providerName(provider_)));
    note->setWordWrap(true);
    layout->addRow(note);
    if (provider_ == Provider::Claude)
    {
        auto *claudeNote = new QLabel(tr("Claude always uses Haiku 5.5 as the main agent and delegates harder "
            "tasks to Sonnet or Opus. You can answer permission requests and clarification questions in "
            "the window, then send follow-ups in the same session. Requires a current Claude Code CLI."));
        claudeNote->setWordWrap(true);
        layout->addRow(claudeNote);
    }
    connect(program, &QLineEdit::editingFinished, this, [this, program] {
        settings()->setValue(u"executable"_s, program->text().trimmed());
    });
    connect(cwd, &QLineEdit::editingFinished, this, [this, cwd] {
        settings()->setValue(u"working_directory"_s, cwd->text().trimmed());
    });
    return widget;
}
}
