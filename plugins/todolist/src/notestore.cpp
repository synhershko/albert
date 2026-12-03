// SPDX-License-Identifier: MIT
#include "notestore.h"
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QUuid>
#include <stdexcept>
using namespace Qt::StringLiterals;

namespace todo {
namespace {
[[noreturn]] void fail(const QString &message) { throw std::runtime_error(message.toStdString()); }
const QSet<QString> fields{u"type"_s, u"title"_s, u"status"_s, u"due"_s, u"remind_at"_s,
                           u"project"_s, u"repeat"_s, u"priority"_s};
const QRegularExpression property(uR"re(^(?:([a-z_]+)|"([a-z_]+)"|'([a-z_]+)'):[ \t]*(.*)$)re"_s);

QString scalar(QString value)
{
    value = value.trimmed();
    if (value.startsWith(u'"'))
    {
        const QRegularExpression quoted(uR"re(^("(?:[^"\\]|\\.)*")[ \t]*(?:#.*)?$)re"_s);
        const auto match = quoted.match(value);
        if (!match.hasMatch()) fail(u"Invalid quoted task property."_s);
        QJsonParseError error;
        auto doc = QJsonDocument::fromJson((u'[' + match.captured(1) + u']').toUtf8(), &error);
        if (error.error != QJsonParseError::NoError) fail(u"Unsupported quoted task property."_s);
        return doc.array().first().toString();
    }
    if (value.startsWith(u'\''))
    {
        const QRegularExpression quoted(uR"(^'((?:[^']|'')*)'[ \t]*(?:#.*)?$)"_s);
        const auto match = quoted.match(value);
        if (!match.hasMatch()) fail(u"Invalid single-quoted task property."_s);
        return match.captured(1).replace(u"''"_s, u"'"_s);
    }
    value.remove(QRegularExpression(u"(?:^|\\s)#.*$"_s));
    value = value.trimmed();
    if (value.isEmpty() || value == u"null" || value == u"~") return {};
    if (QStringView(u"|>&*!{[?%@`").contains(value.front()) || value.contains(u": "_s))
        fail(u"Task properties must be single-line scalar values."_s);
    return value;
}

QString quote(const QString &value)
{
    const auto json = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(json.mid(1, json.size() - 2));
}

struct Document
{
    QByteArray bom;
    QStringList lines;
    QString cr;
    int end = -1;
    QMap<QString, int> positions;
    QMap<QString, QString> values;

    explicit Document(QByteArray bytes)
    {
        if (bytes.startsWith("\xef\xbb\xbf")) { bom = bytes.left(3); bytes.remove(0, 3); }
        const auto text = QString::fromUtf8(bytes);
        if (text.toUtf8() != bytes) fail(u"Note is not valid UTF-8."_s);
        lines = text.split(u'\n');
        if (lines.isEmpty() || (lines[0] != u"---" && lines[0] != u"---\r")) return;
        cr = lines[0].endsWith(u'\r') ? u"\r"_s : QString{};
        const QRegularExpression delimiter(uR"(^(?:---|\.\.\.)[ \t]*\r?$)"_s);
        for (int i = 1; i < lines.size(); ++i)
            if (delimiter.match(lines[i]).hasMatch()) { end = i; break; }
        if (end < 0) return;
        // First identify task notes without interpreting unrelated notes' YAML.
        bool task = false;
        for (int i = 1; i < end; ++i)
        {
            const auto m = property.match(lines[i]);
            const auto key = m.captured(1) + m.captured(2) + m.captured(3);
            if (key == u"type") task = scalar(m.captured(4)) == u"task";
        }
        if (!task) return;
        QString current;
        for (int i = 1; i < end; ++i)
        {
            const auto m = property.match(lines[i]);
            if (!m.hasMatch())
            {
                if (!current.isEmpty() && !lines[i].trimmed().isEmpty()
                    && !lines[i].trimmed().startsWith(u'#') && lines[i].front().isSpace())
                    fail(u"Multiline task properties are not supported."_s);
                if (!lines[i].isEmpty() && !lines[i].front().isSpace() && !lines[i].startsWith(u'#')) current.clear();
                continue;
            }
            const auto key = m.captured(1) + m.captured(2) + m.captured(3);
            current = fields.contains(key) ? key : QString{};
            if (current.isEmpty()) continue;
            if (positions.contains(key)) fail(u"Duplicate task property: "_s + key);
            positions[key] = i;
            values[key] = scalar(m.captured(4));
        }
    }
};

QByteArray read(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) fail(file.errorString());
    if (file.size() > 4 * 1024 * 1024) fail(u"Task note exceeds 4 MiB."_s);
    const auto bytes = file.readAll();
    if (file.error() != QFileDevice::NoError) fail(file.errorString());
    return bytes;
}

bool inside(const QString &root, const QString &path)
{
    const auto base = QFileInfo(root).canonicalFilePath();
    const auto target = QFileInfo(path).canonicalFilePath();
    return !base.isEmpty() && !target.isEmpty()
        && (target == base || target.startsWith(base + u'/'));
}

void write(const QString &path, const QByteArray &bytes)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        fail(file.errorString());
}
}

std::optional<Task> parseNote(const QByteArray &bytes, const QString &path)
{
    const Document doc(bytes);
    if (doc.values.value(u"type"_s) != u"task") return {};
    const auto &v = doc.values;
    Task task;
    task.id = path;
    task.title = v.value(u"title"_s, QFileInfo(path).completeBaseName());
    task.project = v.value(u"project"_s);
    task.due = v.value(u"due"_s);
    task.reminder = v.value(u"remind_at"_s);
    task.repeat = v.value(u"repeat"_s);
    const auto priority = parsePriority(v.value(u"priority"_s, u"normal"_s));
    if (!priority) fail(u"Priority must be urgent, high, normal, or low (p1-p4)."_s);
    task.priority = *priority;
    const auto status = v.value(u"status"_s, u"open"_s);
    if (status != u"open" && status != u"done") fail(u"Task status must be open or done."_s);
    task.done = status == u"done";
    if (task.title.trimmed().isEmpty()) fail(u"Task title is empty."_s);
    if (!validDue(task.due)) fail(u"Invalid due date; use YYYY-MM-DD or an ISO date/time."_s);
    if (!task.reminder.isEmpty() && !timestamp(task.reminder).isValid())
        fail(u"Invalid remind_at; use an ISO date/time."_s);
    if (!task.repeat.isEmpty() && task.repeat != u"daily" && task.repeat != u"weekly" && task.repeat != u"monthly")
        fail(u"Repeat must be daily, weekly, or monthly."_s);
    if (!task.repeat.isEmpty() && task.due.isEmpty()) fail(u"Repeating tasks need a due date."_s);
    task.recurring = !task.repeat.isEmpty();
    return task;
}

QByteArray patchNote(const QByteArray &bytes, const QMap<QString, QString> &changes)
{
    Document doc(bytes);
    if (doc.values.value(u"type"_s) != u"task") fail(u"This note is no longer a task."_s);
    for (auto it = changes.begin(); it != changes.end(); ++it)
    {
        if (!fields.contains(it.key())) fail(u"Unknown task property."_s);
        const auto line = it.key() + u": "_s + quote(it.value()) + doc.cr;
        if (doc.positions.contains(it.key())) doc.lines[doc.positions[it.key()]] = line;
        else doc.lines.insert(doc.end++, line);
    }
    const auto result = doc.bom + doc.lines.join(u'\n').toUtf8();
    parseNote(result, u"task.md"_s); // Validate before any file is replaced.
    return result;
}

NoteScan scanNotes(const QString &root)
{
    NoteScan result;
    if (!QFileInfo(root).isDir()) { result.errors << u"The selected vault is unavailable."_s; return result; }
    result.directories << root;
    QDirIterator it(root, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks,
                    QDirIterator::Subdirectories);
    while (it.hasNext())
    {
        const auto path = it.next();
        const auto info = it.fileInfo();
        if (info.isDir()) { result.directories << path; continue; }
        if (info.suffix().compare(u"md"_s, Qt::CaseInsensitive) != 0) continue;
        result.files << path;
        try
        {
            if (auto task = parseNote(read(path), path)) result.tasks.push_back(*task);
        }
        catch (const std::exception &e)
        { result.errors << info.fileName() + u": "_s + QString::fromUtf8(e.what()); }
    }
    return result;
}

QString createNote(const QString &root, const QString &folder, const Task &task)
{
    if (!QFileInfo(root).isDir()) fail(u"The selected vault is unavailable."_s);
    if (QDir::isAbsolutePath(folder) || folder.split(u'/').contains(u".."_s) || folder.contains(u'\\'))
        fail(u"Task folder must be a relative path inside the vault."_s);
    const auto directory = QDir(root).filePath(folder);
    // Validate each existing ancestor before creating directories (including symlinks).
    auto ancestor = directory;
    while (!QFileInfo::exists(ancestor)) ancestor = QFileInfo(ancestor).absolutePath();
    if (!inside(root, ancestor)) fail(u"Task folder points outside the vault."_s);
    if (!QDir().mkpath(directory) || !inside(root, directory)) fail(u"Cannot create the task folder."_s);
    auto name = task.title.left(80);
    name.replace(QRegularExpression(uR"([^\p{L}\p{N} _-])"_s), u"_"_s);
    name = name.trimmed();
    if (name.isEmpty()) name = u"Task"_s;
    const auto path = QDir(directory).filePath(name + u" - "_s + QUuid::createUuid().toString(QUuid::Id128).left(12) + u".md"_s);
    const QMap<QString, QString> values{{u"title"_s, task.title}, {u"status"_s, u"open"_s},
        {u"project"_s, task.project}, {u"due"_s, task.due}, {u"remind_at"_s, task.reminder}, {u"repeat"_s, task.repeat},
        {u"priority"_s, priorityName(task.priority)}};
    write(path, patchNote("---\ntype: task\n---\n\n", values));
    return path;
}

void updateNote(const QString &root, const Task &expected, const QMap<QString, QString> &changes)
{
    if (QFileInfo(expected.id).isSymLink() || !inside(root, expected.id)) fail(u"Task is no longer inside the selected vault."_s);
    const auto bytes = read(expected.id);
    const auto current = parseNote(bytes, expected.id);
    if (!current || toJson(*current) != toJson(expected))
        fail(u"This task changed. Refresh the list before editing it."_s);
    const auto updated = patchNote(bytes, changes);
    if (read(expected.id) != bytes) fail(u"The note changed while saving; please retry."_s);
    write(expected.id, updated);
}

QMap<QString, QString> completionChanges(const Task &task)
{
    if (task.done) return {{u"status"_s, u"open"_s}};
    if (task.repeat.isEmpty()) return {{u"status"_s, u"done"_s}};
    const auto advance = [&task](QDate date) {
        return task.repeat == u"monthly" ? date.addMonths(1) : date.addDays(task.repeat == u"weekly" ? 7 : 1);
    };
    QString next;
    if (auto time = timestamp(task.due); time.isValid())
    { time.setDate(advance(time.date())); next = time.toString(Qt::ISODate); }
    else next = advance(QDate::fromString(task.due, Qt::ISODate)).toString(Qt::ISODate);
    QMap<QString, QString> changes{{u"due"_s, next}, {u"status"_s, u"open"_s}};
    if (auto reminder = timestamp(task.reminder); reminder.isValid())
    {
        const auto oldDay = QDate::fromString(task.due.left(10), Qt::ISODate);
        reminder = reminder.addDays(oldDay.daysTo(QDate::fromString(next.left(10), Qt::ISODate)));
        changes[u"remind_at"_s] = reminder.toString(Qt::ISODate);
    }
    return changes;
}
}
