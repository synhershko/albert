// SPDX-License-Identifier: MIT
#pragma once
#include "task.h"
#include <QStringList>
#include <optional>

namespace todo {
struct NoteScan
{
    std::vector<Task> tasks;
    QStringList directories, files, errors;
};

// Reads plain top-level task properties, preserving all other YAML and Markdown verbatim.
// Unsupported values in task properties fail closed; this is not a general YAML editor.
std::optional<Task> parseNote(const QByteArray &bytes, const QString &path);
QByteArray patchNote(const QByteArray &bytes, const QMap<QString, QString> &changes);
NoteScan scanNotes(const QString &root);
QString createNote(const QString &root, const QString &folder, const Task &task);
void updateNote(const QString &root, const Task &expected, const QMap<QString, QString> &changes);
QMap<QString, QString> completionChanges(const Task &task);
}
