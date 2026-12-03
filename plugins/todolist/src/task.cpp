// SPDX-License-Identifier: MIT
#include "task.h"
#include <QRegularExpression>
#include <stdexcept>
using namespace Qt::StringLiterals;

namespace todo {
QString priorityName(Priority priority)
{
    switch (priority) {
    case Priority::Urgent: return u"urgent"_s;
    case Priority::High: return u"high"_s;
    case Priority::Normal: return u"normal"_s;
    case Priority::Low: return u"low"_s;
    }
    return {};
}

std::optional<Priority> parsePriority(const QString &value)
{
    const auto name = value.trimmed().toLower();
    for (int level = 1; level <= 4; ++level)
        if (name == priorityName(Priority(level)) || name == u"p%1"_s.arg(5 - level)) return Priority(level);
    return {};
}

QString todoistQuickAdd(const QString &text)
{
    // Do not interpret or append priority tokens in the Quick Add description.
    const auto split = text.indexOf(u" //"_s);
    auto task = split < 0 ? text : text.left(split);
    const auto description = split < 0 ? QString{} : text.mid(split);
    const QRegularExpression named(uR"((?<!\S)priority:(\S+))"_s);
    auto matches = named.globalMatch(task);
    QList<QPair<QRegularExpressionMatch, Priority>> replacements;
    while (matches.hasNext())
    {
        auto match = matches.next();
        const auto priority = parsePriority(match.captured(1));
        if (!priority) throw std::invalid_argument("Priority must be urgent, high, normal, or low (p1-p4).");
        replacements.append({match, *priority});
    }
    for (auto it = replacements.crbegin(); it != replacements.crend(); ++it)
        task.replace(it->first.capturedStart(), it->first.capturedLength(), u"p%1"_s.arg(5 - int(it->second)));
    const QRegularExpression flag(uR"((?<!\S)(?:[pP][1-4]|!![1-4])(?!\S))"_s);
    if (!flag.match(task).hasMatch()) task = task.trimmed() + u" p3"_s;
    return task + description;
}

bool taskBefore(const Task &a, const Task &b)
{
    if (a.priority != b.priority) return a.priority > b.priority;
    if (a.due.isEmpty() != b.due.isEmpty()) return !a.due.isEmpty();
    const auto instant = [](const Task &task) {
        const auto time = timestamp(task.due);
        return time.isValid() ? time : QDateTime(dueDay(task), QTime(23, 59, 59));
    };
    const auto a_time = instant(a), b_time = instant(b);
    if (a_time != b_time) return a_time < b_time;
    const auto title_order = a.title.compare(b.title, Qt::CaseInsensitive);
    return title_order != 0 ? title_order < 0 : a.id < b.id;
}

QDateTime timestamp(const QString &value)
{
    if (!value.contains(u'T')) return {};
    return QDateTime::fromString(value, Qt::ISODate);
}

bool validDue(const QString &value)
{
    return value.isEmpty() || timestamp(value).isValid()
        || (value.size() == 10 && QDate::fromString(value, Qt::ISODate).isValid());
}

QDate dueDay(const Task &task)
{
    if (auto time = timestamp(task.due); time.isValid()) return time.toLocalTime().date();
    return QDate::fromString(task.due, Qt::ISODate);
}

bool overdue(const Task &task, const QDateTime &now)
{
    if (task.done) return false;
    if (auto time = timestamp(task.due); time.isValid()) return time < now;
    const auto day = dueDay(task);
    return day.isValid() && day < now.date();
}

bool matchesView(const Task &task, const QString &view, const QDateTime &now)
{
    if (view == u"done") return task.done;
    if (task.done) return false;
    if (view == u"today") return dueDay(task) == now.date() || overdue(task, now);
    if (view == u"overdue") return overdue(task, now);
    if (view == u"upcoming") return dueDay(task) > now.date();
    if (view == u"undated") return task.due.isEmpty();
    return true;
}

QString normalizeDate(const QString &value, const QDate &today)
{
    auto result = value.trimmed();
    result.replace(u'@', u'T');
    const auto day = result.section(u'T', 0, 0).toLower();
    if (day == u"today" || day == u"tomorrow")
        result.replace(0, day.size(), today.addDays(day == u"tomorrow" ? 1 : 0).toString(Qt::ISODate));
    return result;
}

QJsonObject toJson(const Task &t)
{
    return {{u"id"_s, t.id}, {u"title"_s, t.title}, {u"project"_s, t.project},
            {u"due"_s, t.due}, {u"reminder"_s, t.reminder}, {u"repeat"_s, t.repeat},
            {u"url"_s, t.url}, {u"done"_s, t.done}, {u"recurring"_s, t.recurring}, {u"priority"_s, int(t.priority)}};
}

Task fromJson(const QJsonObject &o)
{
    auto task = Task{o[u"id"].toString(), o[u"title"].toString(), o[u"project"].toString(),
            o[u"due"].toString(), o[u"reminder"].toString(), o[u"repeat"].toString(),
            o[u"url"].toString(), o[u"done"].toBool(), o[u"recurring"].toBool()};
    const auto priority = o[u"priority"].toInt(int(Priority::Normal));
    if (priority >= 1 && priority <= 4) task.priority = Priority(priority);
    return task;
}

std::vector<Task> pendingReminders(const std::vector<Task> &tasks, const QMap<QString, QString> &delivered,
                                  const QDateTime &now)
{
    std::vector<Task> result;
    for (const auto &task : tasks)
        if (const auto time = timestamp(task.reminder);
            !task.done && time.isValid() && time <= now && delivered.value(task.id) != task.reminder)
            result.push_back(task);
    return result;
}
}
