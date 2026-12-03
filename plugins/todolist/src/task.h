// SPDX-License-Identifier: MIT
#pragma once
#include <QDateTime>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <vector>
#include <optional>

namespace todo {

// Mirrors Todoist API values (the Quick Add/UI p1-p4 order is reversed).
enum class Priority { Low = 1, Normal = 2, High = 3, Urgent = 4 };
QString priorityName(Priority priority);
std::optional<Priority> parsePriority(const QString &value);
QString todoistQuickAdd(const QString &text);

struct Task
{
    QString id, title, project, due, reminder, repeat, url;
    bool done = false;
    bool recurring = false;
    Priority priority = Priority::Normal;
};

bool taskBefore(const Task &a, const Task &b);

bool validDue(const QString &value);
QDateTime timestamp(const QString &value);
QDate dueDay(const Task &task);
bool overdue(const Task &task, const QDateTime &now);
bool matchesView(const Task &task, const QString &view, const QDateTime &now);
QString normalizeDate(const QString &value, const QDate &today = QDate::currentDate());
QJsonObject toJson(const Task &task);
Task fromJson(const QJsonObject &object);

// Records reminder timestamps, not just task IDs: rescheduling produces a new occurrence.
std::vector<Task> pendingReminders(const std::vector<Task> &tasks, const QMap<QString, QString> &delivered,
                                  const QDateTime &now);
}
