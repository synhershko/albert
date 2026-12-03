// SPDX-License-Identifier: MIT
#pragma once
#include "task.h"
#include <QJsonArray>
#include <QNetworkAccessManager>
#include <QSet>
#include <QUrl>
#include <functional>

namespace todo {
class TodoistClient : public QObject
{
    Q_OBJECT
public:
    explicit TodoistClient(QObject *parent = nullptr,
                           QUrl base = QUrl(QStringLiteral("https://api.todoist.com/api/v1/")));
    void setToken(const QString &token);
    bool connected() const { return !token_.isEmpty(); }
    bool busy() const { return busy_; }
    void refresh();
    void quickAdd(const QString &text, bool reminders = true);
    void complete(const QString &id);
    void update(const QString &id, const QJsonObject &changes);
    static Task parseTask(const QJsonObject &object, const QMap<QString, QString> &projects);

signals:
    void tasksReady(const std::vector<todo::Task> &tasks);
    void statusChanged(const QString &status);
    void mutationSucceeded();

private:
    using Callback = std::function<void(const QJsonObject &)>;
    void request(const QByteArray &method, const QString &path, const QJsonObject &body, Callback callback);
    void page(const QString &resource, const QString &cursor = {});
    void mutate(const QString &path, const QJsonObject &body);
    void error(const QString &message);
    QNetworkAccessManager network_;
    QUrl base_;
    QString token_;
    bool busy_ = false;
    int generation_ = 0;
    QDateTime retry_after_;
    QJsonArray pending_tasks_;
    QMap<QString, QString> pending_projects_;
    QSet<QString> cursors_;
    int pages_ = 0;
};
}
