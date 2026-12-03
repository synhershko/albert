// SPDX-License-Identifier: MIT
#include "todoistclient.h"
#include <QJsonDocument>
#include <QNetworkReply>
#include <QTimeZone>
#include <QUrlQuery>
#include <QUuid>
using namespace Qt::StringLiterals;

namespace todo {
TodoistClient::TodoistClient(QObject *parent, QUrl base) : QObject(parent), base_(std::move(base)) {}

void TodoistClient::setToken(const QString &token)
{
    ++generation_;
    token_ = token.trimmed();
    busy_ = false;
    retry_after_ = {};
    // Old responses can no longer publish data or initiate more requests.
    for (auto *reply : network_.findChildren<QNetworkReply *>()) reply->abort();
}

void TodoistClient::error(const QString &message)
{
    busy_ = false;
    emit statusChanged(message);
}

void TodoistClient::request(const QByteArray &method, const QString &path, const QJsonObject &body,
                            Callback callback)
{
    auto url = base_.resolved(QUrl(path));
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setTransferTimeout(15000);
    req.setRawHeader("Authorization", "Bearer " + token_.toUtf8());
    req.setRawHeader("Content-Type", "application/json");
    req.setRawHeader("Accept", "application/json");
    if (method != "GET") req.setRawHeader("X-Request-Id", QUuid::createUuid().toByteArray(QUuid::WithoutBraces));
    auto *reply = method == "GET" ? network_.get(req)
        : network_.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    const auto generation = generation_;
    connect(reply, &QNetworkReply::readyRead, reply, [reply] {
        if (reply->bytesAvailable() > 8 * 1024 * 1024) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, generation, method, callback = std::move(callback)] {
        reply->deleteLater();
        if (generation != generation_) return;
        const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 429)
        {
            bool ok = false;
            auto seconds = reply->rawHeader("Retry-After").toInt(&ok);
            retry_after_ = QDateTime::currentDateTimeUtc().addSecs(ok ? qBound(1, seconds, 86400) : 60);
            return error(u"Todoist rate limit reached. Try again after "_s + retry_after_.toLocalTime().toString(u"HH:mm:ss"_s));
        }
        if (reply->error() != QNetworkReply::NoError || status < 200 || status >= 300)
        {
            QString message;
            if (status == 401) message = u"Todoist token was rejected. Connect again in settings."_s;
            else if (status == 403) message = u"Todoist denied this action. Check account permissions and plan features."_s;
            else if (status >= 300 && status < 400) message = u"Todoist redirected the request; credentials were not forwarded."_s;
            else message = u"Todoist request failed (HTTP %1)."_s.arg(status);
            if (method != "GET") message += u" Refresh before retrying: the change may have reached Todoist.";
            return error(message);
        }
        const auto bytes = reply->readAll();
        if (bytes.isEmpty() && status == 204) { callback({}); return; }
        QJsonParseError parse_error;
        const auto document = QJsonDocument::fromJson(bytes, &parse_error);
        if (parse_error.error != QJsonParseError::NoError || !document.isObject())
            return error(u"Todoist returned an invalid response. Refresh before retrying."_s);
        callback(document.object());
    });
}

void TodoistClient::refresh()
{
    if (busy_) return;
    if (token_.isEmpty()) return error(u"Connect Todoist in To-do List settings."_s);
    if (retry_after_ > QDateTime::currentDateTimeUtc()) return;
    busy_ = true;
    pending_tasks_ = {};
    pending_projects_.clear();
    cursors_.clear();
    pages_ = 0;
    emit statusChanged(u"Refreshing Todoist…"_s);
    page(u"projects"_s);
}

void TodoistClient::page(const QString &resource, const QString &cursor)
{
    if (++pages_ > 1000 || (!cursor.isEmpty() && cursors_.contains(resource + cursor)))
        return error(u"Todoist pagination did not terminate; keeping the previous list."_s);
    cursors_.insert(resource + cursor);
    QUrlQuery query;
    query.addQueryItem(u"limit"_s, u"200"_s);
    if (!cursor.isEmpty()) query.addQueryItem(u"cursor"_s, cursor);
    request("GET", resource + u'?' + query.toString(QUrl::FullyEncoded), {}, [this, resource](const QJsonObject &object) {
        if (!object[u"results"].isArray()) return error(u"Todoist returned an invalid task list."_s);
        for (const auto &value : object[u"results"].toArray())
        {
            const auto item = value.toObject();
            if (item[u"id"].toString().isEmpty()) return error(u"Todoist returned an item without an ID."_s);
            if (resource == u"projects") pending_projects_[item[u"id"].toString()] = item[u"name"].toString();
            else pending_tasks_.append(item);
        }
        const auto next_cursor = object[u"next_cursor"].toString();
        if (!next_cursor.isEmpty()) return page(resource, next_cursor);
        if (resource == u"projects") return page(u"tasks"_s);
        std::vector<Task> tasks;
        QSet<QString> ids;
        for (const auto &item : pending_tasks_)
        {
            const auto task = parseTask(item.toObject(), pending_projects_);
            if (!task.done && !ids.contains(task.id)) { tasks.push_back(task); ids.insert(task.id); }
        }
        busy_ = false;
        emit tasksReady(tasks);
        emit statusChanged(QString{});
    });
}

Task TodoistClient::parseTask(const QJsonObject &object, const QMap<QString, QString> &projects)
{
    Task task;
    task.id = object[u"id"].toString();
    task.title = object[u"content"].toString();
    const auto priority = object[u"priority"].toInt(int(Priority::Normal));
    if (priority >= 1 && priority <= 4) task.priority = Priority(priority);
    const auto project = object[u"project_id"].toString();
    task.project = projects.value(project, project);
    const auto due = object[u"due"].toObject();
    task.due = due[u"datetime"].toString(due[u"date"].toString());
    // A floating API date/time belongs to the supplied IANA timezone, not necessarily this machine.
    if (auto time = timestamp(task.due); time.isValid() && time.timeSpec() == Qt::LocalTime)
    {
        const QTimeZone zone(due[u"timezone"].toString().toUtf8());
        if (zone.isValid()) task.due = QDateTime(time.date(), time.time(), zone).toUTC().toString(Qt::ISODate);
    }
    task.recurring = due[u"is_recurring"].toBool();
    if (task.recurring) task.repeat = due[u"string"].toString();
    task.done = object[u"checked"].toBool() || object[u"is_completed"].toBool() || object[u"is_deleted"].toBool();
    task.url = u"https://app.todoist.com/app/task/"_s + QString::fromLatin1(QUrl::toPercentEncoding(task.id));
    return task;
}

void TodoistClient::mutate(const QString &path, const QJsonObject &body)
{
    if (busy_) { emit statusChanged(u"Todoist is busy. Wait for the current request before trying again."_s); return; }
    if (token_.isEmpty()) return error(u"Connect Todoist in settings first."_s);
    if (retry_after_ > QDateTime::currentDateTimeUtc())
        return error(u"Todoist is rate limiting requests. Please try again later."_s);
    busy_ = true;
    emit statusChanged(u"Saving to Todoist…"_s);
    request("POST", path, body, [this](const QJsonObject &) {
        busy_ = false;
        emit mutationSucceeded();
        refresh();
    });
}

void TodoistClient::quickAdd(const QString &text, bool reminders)
{
    try { mutate(u"tasks/quick"_s, {{u"text"_s, todoistQuickAdd(text)}, {u"auto_reminder"_s, reminders}}); }
    catch (const std::exception &e) { emit statusChanged(QString::fromUtf8(e.what())); }
}

void TodoistClient::complete(const QString &id)
{ mutate(u"tasks/"_s + QString::fromLatin1(QUrl::toPercentEncoding(id)) + u"/close"_s, {}); }

void TodoistClient::update(const QString &id, const QJsonObject &changes)
{ mutate(u"tasks/"_s + QString::fromLatin1(QUrl::toPercentEncoding(id)), changes); }
}
