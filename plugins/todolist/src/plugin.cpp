// SPDX-License-Identifier: MIT
#include "plugin.h"
#include <albert/app.h>
#include <albert/icon.h>
#include <albert/standarditem.h>
#include <albert/systemutil.h>
#include <QCheckBox>
#include <QComboBox>
#include <QCoroGenerator>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFormLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QUrlQuery>
#include <QtConcurrentRun>
#include <qt6keychain/keychain.h>
#include <algorithm>
using namespace Qt::StringLiterals;
using namespace albert;
using namespace todo;
using namespace std;

namespace {
auto icon() { return Icon::grapheme(u"☑"_s); }
QString filePath(const filesystem::path &path) { return QString::fromStdString(path.string()); }
QJsonObject readJson(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 16 * 1024 * 1024) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}
bool saveJson(const QString &path, const QJsonObject &object)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    const auto data = QJsonDocument(object).toJson();
    return file.write(data) == data.size() && file.commit();
}
Task capture(const QString &input)
{
    Task task;
    QStringList title;
    for (const auto &word : input.split(QRegularExpression(u"\\s+"_s), Qt::SkipEmptyParts))
    {
        if (word.startsWith(u"due:")) task.due = normalizeDate(word.mid(4));
        else if (word.startsWith(u"remind:")) task.reminder = normalizeDate(word.mid(7));
        else if (word.startsWith(u"list:")) task.project = word.mid(5);
        else if (word.startsWith(u"repeat:")) task.repeat = word.mid(7);
        else if (word.startsWith(u"priority:")) task.priority = parsePriority(word.mid(9)).value_or(Priority(0));
        else if (const auto priority = parsePriority(word); word.size() == 2 && word.front().toLower() == u'p' && priority)
            task.priority = *priority;
        else title << word;
    }
    task.title = title.join(u' ');
    return task;
}
QString validation(const Task &task)
{
    if (task.title.trimmed().isEmpty()) return u"Enter a task title."_s;
    if (priorityName(task.priority).isEmpty()) return u"Priority must be urgent, high, normal, or low (p1-p4)."_s;
    if (!validDue(task.due)) return u"Use due:YYYY-MM-DD, due:tomorrow, or due:tomorrow@15:00."_s;
    if (!task.reminder.isEmpty() && !timestamp(task.reminder).isValid())
        return u"A reminder needs a date and time, e.g. remind:tomorrow@09:00."_s;
    if (!task.repeat.isEmpty() && task.repeat != u"daily" && task.repeat != u"weekly" && task.repeat != u"monthly")
        return u"Repeat must be daily, weekly, or monthly."_s;
    if (!task.repeat.isEmpty() && task.due.isEmpty()) return u"A repeating task needs a due date."_s;
    return {};
}
QString taskDetail(const Task &task)
{
    QStringList parts;
    auto priority = priorityName(task.priority);
    if (!priority.isEmpty()) priority[0] = priority[0].toUpper();
    parts << priority + u" priority"_s;
    if (task.done) parts << u"Completed"_s;
    else if (overdue(task, QDateTime::currentDateTime())) parts << u"Overdue"_s;
    if (!task.due.isEmpty()) parts << u"Due "_s + task.due;
    if (!task.project.isEmpty()) parts << task.project;
    if (!task.reminder.isEmpty()) parts << u"Remind "_s + task.reminder;
    if (task.recurring || !task.repeat.isEmpty()) parts << u"Repeats "_s + task.repeat;
    return parts.isEmpty() ? u"No due date"_s : parts.join(u" · "_s);
}
}

Plugin::Plugin() : obsidian_(u"obsidian"_s), client_(this)
{
    obsidian_.callback = [this](bool registered) {
        QObject::disconnect(vault_connection_);
        if (registered)
            vault_connection_ = obsidian_->watchVaults(this, [this] { if (!remote_) debounce_.start(); });
        QTimer::singleShot(0, this, [this] { if (!remote_) refresh(); });
    };
    if (obsidian_)
        vault_connection_ = obsidian_->watchVaults(this, [this] { if (!remote_) debounce_.start(); });
    const auto stored = readJson(filePath(dataLocation() / "reminders.json"));
    for (auto it = stored.begin(); it != stored.end(); ++it) delivered_[it.key()] = it.value().toString();
    debounce_.setSingleShot(true);
    debounce_.setInterval(250);
    connect(&debounce_, &QTimer::timeout, this, &Plugin::refresh);
    connect(&watcher_, &QFileSystemWatcher::fileChanged, this, [this] { debounce_.start(); });
    connect(&watcher_, &QFileSystemWatcher::directoryChanged, this, [this] { debounce_.start(); });
    connect(&scan_, &QFutureWatcher<NoteScan>::finished, this, [this] {
        auto result = scan_.result();
        if (!remote_ && scan_generation_ == generation_)
        {
            const auto sync = [this](const QStringList &old, const QStringList &desired) {
                for (const auto &path : old) if (!desired.contains(path)) watcher_.removePath(path);
                for (const auto &path : desired) if (!old.contains(path)) watcher_.addPath(path);
            };
            sync(watcher_.files(), result.files);
            sync(watcher_.directories(), result.directories);
            {
                lock_guard lock(mutex_);
                snapshot_.tasks = std::move(result.tasks);
            }
            setStatus(result.errors.isEmpty() ? QString{} :
                      tr("%1 note(s) could not be read. %2").arg(result.errors.size()).arg(result.errors.first()));
            checkReminders();
        }
        if (rescan_) { rescan_ = false; QTimer::singleShot(0, this, &Plugin::refresh); }
    });
    connect(&client_, &TodoistClient::tasksReady, this, [this](const vector<Task> &tasks) {
        if (!remote_) return;
        { lock_guard lock(mutex_); snapshot_.tasks = tasks; }
        writeCache(tasks);
    });
    connect(&client_, &TodoistClient::statusChanged, this, [this](const QString &status) {
        if (remote_) setStatus(!status.isEmpty() && !snapshot().tasks.empty()
                              ? status + tr(" Showing the last known task list.") : status);
    });
    connect(&client_, &TodoistClient::mutationSucceeded, this, [this] {
        if (!remote_) return;
        // A completed recurring occurrence must not remain actionable if the following refresh fails.
        ++generation_;
        { lock_guard lock(mutex_); snapshot_.tasks.clear(); snapshot_.generation = generation_; }
        writeCache({});
    });
    connect(&notification_, &Notification::activated, this, [this] { app().show(triggerText()); });
    connect(&refresh_timer_, &QTimer::timeout, this, [this] { if (!editing_) refresh(); });
    refresh_timer_.start(60000);
    connect(&reminder_timer_, &QTimer::timeout, this, &Plugin::checkReminders);
    reminder_timer_.start(10000);
    configure();
}

Plugin::~Plugin() { scan_.waitForFinished(); }
QString Plugin::defaultTrigger() const { return u"todo "_s; }
QString Plugin::synopsis(const QString &) const { return tr("[today | overdue | upcoming | undated | lists | add <task>]"); }
Plugin::Snapshot Plugin::snapshot() const { lock_guard lock(mutex_); return snapshot_; }
void Plugin::setTrigger(const QString &trigger) { lock_guard lock(mutex_); trigger_ = trigger; }
QString Plugin::triggerText() const { lock_guard lock(mutex_); return trigger_; }

void Plugin::setStatus(const QString &status)
{
    { lock_guard lock(mutex_); snapshot_.status = status; }
    emit statusChanged(status);
}

void Plugin::configure()
{
    auto s = settings();
    remote_ = s->value(u"backend"_s, u"obsidian"_s).toString() == u"todoist";
    vault_id_ = s->value(u"vault"_s).toString();
    folder_ = s->value(u"folder"_s, u"Tasks"_s).toString();
    local_reminders_ = s->value(u"local_reminders"_s, true).toBool();
    root_.clear();
    ++generation_;
    { lock_guard lock(mutex_); snapshot_ = {}; snapshot_.remote = remote_; snapshot_.generation = generation_; }
    if (!watcher_.files().isEmpty()) watcher_.removePaths(watcher_.files());
    if (!watcher_.directories().isEmpty()) watcher_.removePaths(watcher_.directories());
    // Cancel any previous provider's requests when changing source.
    client_.setToken({});
    if (remote_) readToken();
    else refresh();
}

void Plugin::refresh()
{
    if (remote_) { client_.refresh(); return; }
    auto vaults = obsidian_ ? obsidian_->vaultSnapshot() : vector<obsidian::Vault>{};
    QString root;
    for (const auto &vault : vaults)
        if (vault.id == vault_id_ || (vault_id_.isEmpty() && root.isEmpty())) root = vault.path;
    if (root != root_)
    {
        root_ = root;
        ++generation_;
        lock_guard lock(mutex_);
        snapshot_.tasks.clear(); snapshot_.root = root; snapshot_.generation = generation_;
    }
    if (root_.isEmpty())
    {
        if (!watcher_.files().isEmpty()) watcher_.removePaths(watcher_.files());
        if (!watcher_.directories().isEmpty()) watcher_.removePaths(watcher_.directories());
        return setStatus(obsidian_ ? tr("Choose an available Obsidian vault in To-do List settings.")
                                  : tr("Enable the Obsidian plugin, or select Todoist in To-do List settings."));
    }
    if (scan_.isRunning()) { rescan_ = true; return; }
    scan_generation_ = generation_;
    scan_.setFuture(QtConcurrent::run([root = root_] { return scanNotes(root); }));
}

void Plugin::readToken()
{
    if (!remote_) return;
    if (const auto token = qEnvironmentVariable("TODOIST_API_TOKEN"); !token.isEmpty()) { setToken(token); return; }
    const auto generation = generation_;
    auto *job = new QKeychain::ReadPasswordJob(u"albert.todolist"_s, this);
    job->setKey(u"todoist-token"_s);
    connect(job, &QKeychain::Job::finished, this, [this, job, generation] {
        if (generation != generation_ || !remote_) return;
        if (!job->error()) setToken(job->textData());
        else setStatus(tr("Connect Todoist with an API token in settings."));
    });
    job->start();
}

void Plugin::setToken(const QString &token)
{
    client_.setToken(token);
    ++generation_;
    token_hash_ = QString::fromLatin1(QCryptographicHash::hash(token.trimmed().toUtf8(), QCryptographicHash::Sha256).toHex());
    const auto cached = token.trimmed().isEmpty() ? QJsonObject{}
        : readJson(filePath(cacheLocation() / ("todoist-" + token_hash_.toStdString() + ".json")));
    {
        lock_guard lock(mutex_);
        snapshot_.generation = generation_;
        snapshot_.tasks.clear();
        for (const auto &entry : cached[u"tasks"].toArray()) snapshot_.tasks.push_back(fromJson(entry.toObject()));
    }
    if (remote_) client_.refresh();
}

void Plugin::writeCache(const vector<Task> &tasks)
{
    QJsonArray array;
    for (const auto &task : tasks) array.append(toJson(task));
    saveJson(filePath(cacheLocation() / ("todoist-" + token_hash_.toStdString() + ".json")),
             {{u"tasks"_s, array}, {u"updated"_s, QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}});
}

bool Plugin::current(int generation)
{
    if (generation == generation_) return true;
    setStatus(tr("The task source changed. Run the query again."));
    return false;
}

void Plugin::checkReminders()
{
    if (remote_ || !local_reminders_ || root_.isEmpty() || scan_.isRunning()) return;
    const auto tasks = pendingReminders(snapshot().tasks, delivered_, QDateTime::currentDateTime());
    if (tasks.empty()) return;
    auto next = delivered_;
    for (const auto &task : tasks) next[task.id] = task.reminder;
    QJsonObject state;
    for (auto it = next.begin(); it != next.end(); ++it) state[it.key()] = it.value();
    if (!saveJson(filePath(dataLocation() / "reminders.json"), state))
        return setStatus(tr("Could not save reminder delivery state."));
    delivered_ = std::move(next);
    notification_.dismiss();
    notification_.setTitle(tasks.size() == 1 ? tr("Task reminder") : tr("%1 task reminders").arg(tasks.size()));
    QStringList titles;
    for (size_t i = 0; i < min(size_t(5), tasks.size()); ++i) titles << tasks[i].title;
    notification_.setText(titles.join(u'\n'));
    notification_.send();
}

void Plugin::openTask(const Task &task, int generation)
{
    if (!current(generation)) return;
    if (remote_) { openUrl(task.url); return; }
    QUrl url(u"obsidian://open"_s);
    QUrlQuery query;
    query.addQueryItem(u"path"_s, task.id);
    url.setQuery(query);
    openUrl(url.toString(QUrl::FullyEncoded));
}

void Plugin::changeNote(const Task &task, const QMap<QString, QString> &changes, int generation)
{
    if (!current(generation) || remote_) return;
    try { updateNote(root_, task, changes); refresh(); }
    catch (const exception &e) { setStatus(QString::fromUtf8(e.what())); }
}

void Plugin::complete(const Task &task, int generation)
{
    if (!current(generation)) return;
    if (remote_) client_.complete(task.id);
    else changeNote(task, completionChanges(task), generation);
}

void Plugin::postpone(const Task &task, int generation)
{
    if (!current(generation)) return;
    const auto tomorrow = QDate::currentDate().addDays(1);
    auto due = tomorrow.toString(Qt::ISODate);
    if (auto time = timestamp(task.due); time.isValid())
    { time = time.toLocalTime(); time.setDate(tomorrow); due = time.toString(Qt::ISODate); }
    if (remote_)
    {
        client_.update(task.id, {{timestamp(due).isValid() ? u"due_datetime"_s : u"due_date"_s, due}});
        return;
    }
    QMap<QString, QString> changes{{u"due"_s, due}};
    if (auto reminder = timestamp(task.reminder); reminder.isValid() && dueDay(task).isValid())
        changes[u"remind_at"_s] = reminder.addDays(dueDay(task).daysTo(tomorrow)).toString(Qt::ISODate);
    changeNote(task, changes, generation);
}

void Plugin::snooze(const Task &task, int generation)
{ changeNote(task, {{u"remind_at"_s, QDateTime::currentDateTime().addSecs(3600).toString(Qt::ISODate)}}, generation); }

void Plugin::create(const QString &text, int generation)
{
    if (!current(generation)) return;
    if (remote_) { client_.quickAdd(text); return; }
    auto task = capture(text);
    if (const auto error = validation(task); !error.isEmpty()) return setStatus(error);
    try { createNote(root_, folder_, task); refresh(); }
    catch (const exception &e) { setStatus(QString::fromUtf8(e.what())); }
}

void Plugin::edit(optional<Task> task, int generation)
{
    if (!current(generation)) return;
    if (remote_ && client_.busy()) return setStatus(tr("Wait for the Todoist request to finish."));
    editing_ = true;
    if (remote_ && !task)
    {
        bool ok;
        const auto text = QInputDialog::getText(nullptr, tr("New Todoist task"),
            tr("Task, date, and project (e.g. Send proposal tomorrow at 3pm #Work)"), QLineEdit::Normal, {}, &ok);
        editing_ = false;
        if (ok && !text.trimmed().isEmpty()) create(text, generation);
        return;
    }
    QDialog dialog;
    dialog.setWindowTitle(task ? tr("Edit task") : tr("New task"));
    dialog.setMinimumWidth(480);
    auto *form = new QFormLayout(&dialog);
    const auto value = task.value_or(Task{});
    auto *title = new QLineEdit(value.title);
    auto *due = new QLineEdit(remote_ && value.recurring ? value.repeat : value.due);
    const auto initial_due = due->text();
    due->setPlaceholderText(remote_ ? tr("tomorrow at 3pm, every Monday, or empty") : tr("YYYY-MM-DD or tomorrow@15:00"));
    form->addRow(tr("Title"), title);
    form->addRow(tr("Due"), due);
    auto *priority = new QComboBox;
    priority->setObjectName(u"taskPriority"_s);
    priority->addItem(tr("Urgent"), int(Priority::Urgent));
    priority->addItem(tr("High"), int(Priority::High));
    priority->addItem(tr("Normal"), int(Priority::Normal));
    priority->addItem(tr("Low"), int(Priority::Low));
    priority->setCurrentIndex(priority->findData(int(value.priority)));
    form->addRow(tr("Priority"), priority);
    auto *project = new QLineEdit(value.project, &dialog);
    auto *remind = new QLineEdit(value.reminder, &dialog);
    remind->setPlaceholderText(tr("YYYY-MM-DDTHH:mm or tomorrow@09:00"));
    auto *repeat = new QComboBox(&dialog);
    repeat->addItems({QString{}, u"daily"_s, u"weekly"_s, u"monthly"_s});
    repeat->setCurrentText(value.repeat);
    if (!remote_)
    {
        form->addRow(tr("List"), project);
        form->addRow(tr("Reminder"), remind);
        form->addRow(tr("Repeat"), repeat);
    }
    else { project->hide(); remind->hide(); repeat->hide(); }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    while (dialog.exec() == QDialog::Accepted)
    {
        if (!current(generation)) break;
        auto changed = value;
        changed.title = title->text().trimmed();
        changed.due = normalizeDate(due->text());
        changed.project = project->text().trimmed();
        changed.reminder = normalizeDate(remind->text());
        changed.repeat = repeat->currentText();
        changed.priority = Priority(priority->currentData().toInt());
        const auto error = remote_ ? (changed.title.isEmpty() ? tr("Enter a task title.") : QString{}) : validation(changed);
        if (!error.isEmpty()) { QMessageBox::warning(&dialog, tr("Task"), error); continue; }
        if (remote_)
        {
            QJsonObject changes{{u"content"_s, changed.title}};
            if (changed.priority != value.priority) changes[u"priority"_s] = int(changed.priority);
            if (due->text() != initial_due) changes[u"due_string"_s] = due->text().trimmed().isEmpty() ? u"no date"_s : due->text();
            client_.update(value.id, changes);
        }
        else if (task)
            changeNote(value, {{u"title"_s, changed.title}, {u"due"_s, changed.due}, {u"project"_s, changed.project},
                              {u"remind_at"_s, changed.reminder}, {u"repeat"_s, changed.repeat},
                              {u"priority"_s, priorityName(changed.priority)}}, generation);
        else
        {
            try { createNote(root_, folder_, changed); refresh(); }
            catch (const exception &e) { setStatus(QString::fromUtf8(e.what())); }
        }
        break;
    }
    editing_ = false;
}

shared_ptr<Item> Plugin::taskItem(const Task &task, const Snapshot &s)
{
    const auto generation = s.generation;
    vector<Action> actions;
    actions.emplace_back(u"complete"_s, task.done ? tr("Reopen") : task.recurring ? tr("Complete occurrence") : tr("Complete"),
                         [this, task, generation] { complete(task, generation); });
    actions.emplace_back(u"open"_s, s.remote ? tr("Open in Todoist") : tr("Open note"),
                         [this, task, generation] { openTask(task, generation); });
    actions.emplace_back(u"edit"_s, tr("Edit task…"), [this, task, generation] { edit(task, generation); });
    if (!task.done)
    {
        if (!s.remote || !task.recurring)
            actions.emplace_back(u"tomorrow"_s, tr("Move to tomorrow"), [this, task, generation] { postpone(task, generation); });
        if (!s.remote)
            actions.emplace_back(u"snooze"_s, tr("Remind in one hour"), [this, task, generation] { snooze(task, generation); });
    }
    return StandardItem::make((s.remote ? u"todoist:"_s : u"obsidian:"_s) + task.id, task.title, taskDetail(task), icon, std::move(actions));
}

ItemGenerator Plugin::items(QueryContext &context)
{
    // Task order is explicit; activation history must not promote Low above Urgent
    // or make empty submission complete a task instead of opening the list.
    auto ranked = rankItems(context);
    vector<shared_ptr<Item>> result;
    for (auto &entry : ranked) result.push_back(std::move(entry.item));
    co_yield result;
}

vector<RankItem> Plugin::rankItems(QueryContext &context)
{
    const auto s = snapshot();
    const auto input = context.query().trimmed();
    vector<RankItem> result;
    const auto info = [this, &result](const QString &title, const QString &description) {
        result.emplace_back(StandardItem::make(u"status"_s, title, description, icon,
            {{u"settings"_s, tr("Settings"), [] { app().showSettings(u"todolist"_s); }},
             {u"refresh"_s, tr("Refresh"), [this] { refresh(); }}}), 1.0);
    };
    if (input.isEmpty())
    {
        const auto prefix = context.trigger();
        result.emplace_back(StandardItem::make(u"top"_s, tr("Show top tasks"), tr("Ordered by priority, then due date"), icon,
            {{u"show"_s, tr("Show tasks"), [prefix] { app().show(prefix + u"top"_s); }, false, {}}}), 1.0);
    }
    if (!s.status.isEmpty()) info(tr("To-do List"), s.status);
    if (!s.remote && s.root.isEmpty()) return result;
    const auto generation = s.generation;
    const auto add = [this, &result, &info, &s, generation](const QString &text) {
        const auto parsed = capture(text);
        auto error = s.remote ? QString{} : validation(parsed);
        QString remote_text;
        if (s.remote)
        {
            try { remote_text = todoistQuickAdd(text); }
            catch (const exception &e) { error = QString::fromUtf8(e.what()); }
        }
        if (!error.isEmpty()) info(tr("Check task details"), error);
        else result.emplace_back(StandardItem::make(u"add"_s, tr("Create: %1").arg(s.remote ? text : parsed.title),
            s.remote ? tr("Todoist Quick Add: %1 · automatic reminders enabled").arg(remote_text) : taskDetail(parsed), icon,
            {{u"create"_s, tr("Create task"), [this, text, generation] { create(text, generation); }}}), 1.0);
    };
    if (input.startsWith(u"add "))
    {
        add(input.mid(4).trimmed());
        return result;
    }
    if (input == u"refresh")
    {
        result.emplace_back(StandardItem::make(u"refresh"_s, tr("Refresh tasks"), QString{}, icon,
            {{u"refresh"_s, tr("Refresh"), [this] { refresh(); }}}), 1.0);
        return result;
    }
    if (input == u"lists" || input == u"list")
    {
        const auto prefix = context.trigger();
        QSet<QString> names;
        for (const auto &task : s.tasks) if (!task.done && !task.project.isEmpty()) names.insert(task.project);
        auto sorted = names.values();
        sorted.sort(Qt::CaseInsensitive);
        for (const auto &name : sorted)
            result.emplace_back(StandardItem::make(u"list:"_s + name, name, tr("Show tasks in this list"), icon,
                {{u"list"_s, tr("Show tasks"), [name, prefix] { app().show(prefix + u"list "_s + name); }, false, {}}}), 1.0);
        if (sorted.isEmpty()) info(tr("No lists yet"), tr("Add list:Work to an Obsidian task or #Work to a Todoist task."));
        return result;
    }
    QString view = input.section(u' ', 0, 0).toLower();
    QString search;
    const QStringList views{u"top"_s, u"today"_s, u"overdue"_s, u"upcoming"_s, u"undated"_s, u"done"_s, u"all"_s};
    const bool plain_search = !input.isEmpty() && !views.contains(view) && view != u"search" && view != u"list" && view != u"add";
    QString project;
    if (view == u"list") { project = input.mid(4).trimmed(); view = u"all"_s; }
    else if (views.contains(view) || view == u"search") search = input.section(u' ', 1).trimmed();
    else { search = input; view = u"all"_s; }
    if (input == u"add")
    {
        result.emplace_back(StandardItem::make(u"new"_s, tr("New task…"), s.remote ? u"Todoist"_s : u"Obsidian"_s, icon,
            {{u"new"_s, tr("Create task"), [this, generation] { edit({}, generation); }}}), 0.1);
        return result;
    }
    auto tasks = s.tasks;
    const auto now = QDateTime::currentDateTime();
    ranges::sort(tasks, taskBefore);
    size_t matches = 0;
    for (const auto &task : tasks)
    {
        if (!context.isValid()) return {};
        if (!matchesView(task, view, now)) continue;
        if (!project.isEmpty() && task.project.compare(project, Qt::CaseInsensitive) != 0) continue;
        if (!search.isEmpty() && !(task.title + u' ' + task.project).contains(search, Qt::CaseInsensitive)) continue;
        result.emplace_back(taskItem(task, s), 0.9 - min(0.7, double(result.size()) * 0.00001));
        ++matches;
    }
    if (!matches && plain_search) add(input);
    else if (!matches) info(tr("No matching tasks"), s.remote && view == u"done"
                            ? tr("Completed history is available in Todoist. This list shows active tasks.")
                            : tr("Use “todo add <task>” to create a task."));
    return result;
}

QWidget *Plugin::buildConfigWidget()
{
    auto *widget = new QWidget;
    auto *form = new QFormLayout(widget);
    auto *source = new QComboBox;
    source->addItem(tr("Obsidian notes"), u"obsidian"_s);
    source->addItem(u"Todoist"_s, u"todoist"_s);
    source->setCurrentIndex(remote_ ? 1 : 0);
    form->addRow(tr("Task source"), source);
    auto *vault = new QComboBox;
    vault->addItem(tr("First available vault"), QString{});
    if (obsidian_) for (const auto &entry : obsidian_->vaultSnapshot()) vault->addItem(entry.name, entry.id);
    if (!vault_id_.isEmpty() && vault->findData(vault_id_) < 0) vault->addItem(tr("Unavailable vault: %1").arg(vault_id_), vault_id_);
    vault->setCurrentIndex(qMax(0, vault->findData(vault_id_)));
    form->addRow(tr("Obsidian vault"), vault);
    auto *folder = new QLineEdit(folder_);
    form->addRow(tr("New task folder"), folder);
    auto *reminders = new QCheckBox(tr("Show local task reminders while Albert is running"));
    reminders->setChecked(local_reminders_);
    form->addRow(reminders);
    auto *save = new QPushButton(tr("Save task source"));
    form->addRow(save);
    auto *token = new QLineEdit;
    token->setEchoMode(QLineEdit::Password);
    token->setPlaceholderText(tr("Todoist personal API token"));
    form->addRow(tr("Todoist token"), token);
    auto *connect_button = new QPushButton(tr("Connect Todoist"));
    auto *disconnect_button = new QPushButton(tr("Forget Todoist token"));
    form->addRow(connect_button, disconnect_button);
    auto *help = new QLabel(tr("Obsidian requires the Obsidian plugin. Task notes use type: task, status: open/done, "
                              "due, remind_at, project, and repeat properties. Todoist uses its API and delivers its own reminders. "
                              "Tokens are stored in the system keychain; TODOIST_API_TOKEN can be used instead."));
    help->setWordWrap(true);
    form->addRow(help);
    auto *status = new QLabel(snapshot().status);
    status->setWordWrap(true);
    status->setTextFormat(Qt::PlainText);
    form->addRow(status);
    connect(this, &Plugin::statusChanged, status, &QLabel::setText);
    const auto enable = [=] {
        const auto local = source->currentIndex() == 0;
        vault->setEnabled(local); folder->setEnabled(local); reminders->setEnabled(local);
    };
    connect(source, &QComboBox::currentIndexChanged, widget, enable);
    enable();
    connect(save, &QPushButton::clicked, widget, [this, source, vault, folder, reminders] {
        const auto path = folder->text().trimmed();
        if (QDir::isAbsolutePath(path) || path.split(u'/').contains(u".."_s) || path.contains(u'\\'))
            return setStatus(tr("Choose a relative task folder inside the vault."));
        auto s = settings();
        s->setValue(u"backend"_s, source->currentData());
        s->setValue(u"vault"_s, vault->currentData());
        s->setValue(u"folder"_s, path);
        s->setValue(u"local_reminders"_s, reminders->isChecked());
        s->sync();
        configure();
    });
    connect(connect_button, &QPushButton::clicked, widget, [this, token, source] {
        if (!qEnvironmentVariable("TODOIST_API_TOKEN").isEmpty())
            return setStatus(tr("TODOIST_API_TOKEN is set. Remove it from Albert's environment before saving a different token."));
        const auto secret = token->text().trimmed();
        if (secret.isEmpty()) return setStatus(tr("Enter a Todoist API token."));
        const auto generation = generation_;
        auto *job = new QKeychain::WritePasswordJob(u"albert.todolist"_s, this);
        job->setKey(u"todoist-token"_s);
        job->setTextData(secret);
        connect(job, &QKeychain::Job::finished, this, [this, job, secret, generation] {
            if (job->error()) return setStatus(tr("Could not store the token in the system keychain: %1").arg(job->errorString()));
            if (generation != generation_) return setStatus(tr("Token saved. Select Todoist to connect."));
            settings()->setValue(u"backend"_s, u"todoist"_s);
            configure();
            setToken(secret);
        });
        token->clear();
        source->setCurrentIndex(1);
        job->start();
    });
    connect(disconnect_button, &QPushButton::clicked, widget, [this] {
        auto *job = new QKeychain::DeletePasswordJob(u"albert.todolist"_s, this);
        job->setKey(u"todoist-token"_s);
        connect(job, &QKeychain::Job::finished, this, [this, job] {
            if (job->error() && job->error() != QKeychain::EntryNotFound)
                return setStatus(tr("Could not delete the token: %1").arg(job->errorString()));
            if (remote_) setToken({});
            setStatus(tr("Saved token removed. If TODOIST_API_TOKEN is set, remove it from Albert's environment too."));
        });
        job->start();
    });
    return widget;
}
