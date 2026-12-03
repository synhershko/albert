// SPDX-License-Identifier: MIT
#include "notestore.h"
#include "todoistclient.h"
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>
#include <functional>
#include <algorithm>
using namespace Qt::StringLiterals;
using namespace todo;

class Server : public QTcpServer
{
public:
    struct Request { QByteArray method, path, headers, body; };
    QList<Request> requests;
    std::function<QByteArray(const Request &)> respond;
    Server()
    {
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (hasPendingConnections())
            {
                auto *socket = nextPendingConnection();
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
                connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer = QByteArray{}]() mutable {
                    buffer += socket->readAll();
                    const auto end = buffer.indexOf("\r\n\r\n");
                    if (end < 0) return;
                    int length = 0;
                    const auto header = buffer.left(end);
                    for (const auto &line : header.split('\n'))
                        if (line.toLower().startsWith("content-length:")) length = line.mid(15).trimmed().toInt();
                    if (buffer.size() < end + 4 + length) return;
                    const auto first = header.left(header.indexOf('\n')).split(' ');
                    Request request{first[0], first[1], header, buffer.mid(end + 4, length)};
                    requests.append(request);
                    const auto response = respond(request);
                    socket->write(response);
                    socket->disconnectFromHost();
                });
            }
        });
    }
    QUrl url() const { return QUrl(u"http://127.0.0.1:%1/api/v1/"_s.arg(serverPort())); }
    static QByteArray json(const QJsonObject &body, int code = 200, QByteArray extra = {})
    {
        const auto data = QJsonDocument(body).toJson(QJsonDocument::Compact);
        return "HTTP/1.1 " + QByteArray::number(code) + " Test\r\nContent-Type: application/json\r\nConnection: close\r\n"
            + extra + "Content-Length: " + QByteArray::number(data.size()) + "\r\n\r\n" + data;
    }
};

class Tests : public QObject
{
    Q_OBJECT
private slots:
    void prioritiesAndOrdering()
    {
        QCOMPARE(Task{}.priority, Priority::Normal);
        QCOMPARE(fromJson({}).priority, Priority::Normal);
        QCOMPARE(parseNote("---\ntype: task\n---\n", u"Legacy.md"_s)->priority, Priority::Normal);
        QCOMPARE(parseNote("---\ntype: task\npriority: high\n---\n", u"High.md"_s)->priority, Priority::High);
        const auto edited = patchNote("---\ntype: task\npriority: low\n---\nBody\n", {{u"priority"_s, u"urgent"_s}});
        QCOMPARE(parseNote(edited, u"Task.md"_s)->priority, Priority::Urgent);
        QVERIFY(edited.endsWith("Body\n"));
        QVERIFY_EXCEPTION_THROWN(parseNote("---\ntype: task\npriority: banana\n---\n", u"Bad.md"_s), std::runtime_error);
        for (int level = 1; level <= 4; ++level)
        {
            Task task;
            task.priority = Priority(level);
            QCOMPARE(fromJson(toJson(task)).priority, task.priority);
            QCOMPARE(parsePriority(u"p%1"_s.arg(5 - level)).value(), task.priority);
            QCOMPARE(TodoistClient::parseTask({{u"priority"_s, level}}, {}).priority, task.priority);
        }
        Task low, normal, urgent_early, urgent_late, urgent_undated;
        low.title = u"Low overdue"_s; low.priority = Priority::Low; low.due = u"2020-01-01"_s;
        normal.title = u"Normal overdue"_s; normal.due = u"2020-01-01"_s;
        urgent_early.title = u"Urgent early"_s; urgent_early.priority = Priority::Urgent; urgent_early.due = u"2026-12-10T10:00:00+02:00"_s;
        urgent_late.title = u"Urgent late"_s; urgent_late.priority = Priority::Urgent; urgent_late.due = u"2026-12-10T09:00:00Z"_s;
        urgent_undated.title = u"Urgent undated"_s; urgent_undated.priority = Priority::Urgent;
        std::vector<Task> tasks{low, urgent_undated, normal, urgent_late, urgent_early};
        std::ranges::sort(tasks, taskBefore);
        QCOMPARE(tasks[0].title, urgent_early.title);
        QCOMPARE(tasks[1].title, urgent_late.title);
        QCOMPARE(tasks[2].title, urgent_undated.title);
        QCOMPARE(tasks[3].title, normal.title);
        QCOMPARE(tasks[4].title, low.title);
    }

    void quickAddPriorities()
    {
        QCOMPARE(todoistQuickAdd(u"Buy milk"_s), u"Buy milk p3"_s);
        QCOMPARE(todoistQuickAdd(u"Buy milk priority:high"_s), u"Buy milk p2"_s);
        QCOMPARE(todoistQuickAdd(u"Buy milk p1"_s), u"Buy milk p1"_s);
        QCOMPARE(todoistQuickAdd(u"Buy milk P4"_s), u"Buy milk P4"_s);
        QCOMPARE(todoistQuickAdd(u"Buy milk !!2"_s), u"Buy milk !!2"_s);
        QCOMPARE(todoistQuickAdd(u"Buy milk // discuss p1 priority:low later"_s),
                 u"Buy milk p3 // discuss p1 priority:low later"_s);
        QVERIFY_EXCEPTION_THROWN(todoistQuickAdd(u"Buy milk priority:banana"_s), std::invalid_argument);
    }

    void dates()
    {
        const auto now = QDateTime::fromString(u"2026-12-03T15:00:00"_s, Qt::ISODate);
        Task task;
        task.due = u"2026-12-03"_s;
        QVERIFY(!overdue(task, now));
        QVERIFY(matchesView(task, u"today"_s, now));
        task.due = u"2026-12-02"_s;
        QVERIFY(overdue(task, now));
        QVERIFY(matchesView(task, u"today"_s, now));
        task.due = u"2026-12-03T14:59:00"_s;
        QVERIFY(overdue(task, now));
        task.done = true;
        QVERIFY(!overdue(task, now));
        QVERIFY(!matchesView(task, u"today"_s, now));
        QVERIFY(matchesView(task, u"done"_s, now));
        QVERIFY(!validDue(u"2026-02-30"_s));
        QCOMPARE(normalizeDate(u"tomorrow@09:00"_s, now.date()), u"2026-12-04T09:00"_s);
    }

    void frontmatterPreservation()
    {
        const QByteArray bytes = "\xef\xbb\xbf---\r\ntype: task\r\nstatus: open\r\n"
            "title: 'Review Alice''s work' # comment\r\ndue: 2026-12-10\r\n"
            "tags: [a, b]\r\ncustom:\r\n  nested: untouched\r\nnotes: |\r\n  arbitrary YAML\r\n  ---\r\n"
            "---\r\n# Title\r\n\r\nBody **bold** שלום\r\n";
        const auto task = parseNote(bytes, u"/vault/task.md"_s);
        QVERIFY(task.has_value());
        QCOMPARE(task->title, u"Review Alice's work"_s);
        const auto updated = patchNote(bytes, {{u"status"_s, u"done"_s}, {u"remind_at"_s, u"2026-12-09T09:00:00"_s}});
        QVERIFY(updated.startsWith("\xef\xbb\xbf---\r\n"));
        QVERIFY(updated.contains("status: \"done\"\r\n"));
        QVERIFY(updated.contains("tags: [a, b]\r\ncustom:\r\n  nested: untouched\r\nnotes: |\r\n  arbitrary YAML\r\n  ---\r\n"));
        QVERIFY(updated.endsWith("# Title\r\n\r\nBody **bold** שלום\r\n"));
        QVERIFY(parseNote(updated, u"task.md"_s)->done);
        QVERIFY(!parseNote("---\ntype: article\nstatus: [a, b]\n---\n", u"note.md"_s));
        QVERIFY_EXCEPTION_THROWN(parseNote("---\ntype: task\nstatus: open\nstatus: done\n---\n", u"note.md"_s), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(parseNote("---\ntype: task\ndue: tomorrow\n---\n", u"note.md"_s), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(parseNote("---\ntype: task\ntitle: |\n  hello\n---\n", u"note.md"_s), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(parseNote("---\ntype: task\ndue: &date 2026-12-03\n---\n", u"note.md"_s), std::runtime_error);
    }

    void filesAndConflicts()
    {
        QTemporaryDir vault, outside;
        QVERIFY(vault.isValid());
        Task task;
        task.title = u"Send proposal: שלום"_s;
        task.due = u"2026-12-10"_s;
        task.project = u"Work"_s;
        const auto path = createNote(vault.path(), u"Tasks"_s, task);
        auto scan = scanNotes(vault.path());
        QCOMPARE(scan.tasks.size(), size_t(1));
        QCOMPARE(scan.tasks[0].id, path);
        QCOMPARE(scan.tasks[0].title, task.title);
        auto original = scan.tasks[0];
        updateNote(vault.path(), original, {{u"status"_s, u"done"_s}});
        QVERIFY(scanNotes(vault.path()).tasks[0].done);
        QVERIFY_EXCEPTION_THROWN(updateNote(vault.path(), original, {{u"due"_s, u"2026-12-11"_s}}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(createNote(vault.path(), u"../escape"_s, task), std::runtime_error);
        QVERIFY(QFile::link(outside.path(), vault.path() + u"/outside"_s));
        QVERIFY_EXCEPTION_THROWN(createNote(vault.path(), u"outside/tasks"_s, task), std::runtime_error);
        QVERIFY(!QFileInfo::exists(outside.path() + u"/tasks"_s));
        QCOMPARE(scanNotes(vault.path()).tasks.size(), size_t(1));
    }

    void recurrenceAndReminders()
    {
        Task task;
        task.id = u"one"_s;
        task.title = u"Monthly review"_s;
        task.due = u"2026-01-31"_s;
        task.repeat = u"monthly"_s;
        task.reminder = u"2026-01-30T09:00:00"_s;
        const auto next = completionChanges(task);
        QCOMPARE(next.value(u"due"_s), u"2026-02-28"_s);
        QCOMPARE(next.value(u"remind_at"_s), u"2026-02-27T09:00:00"_s);
        const auto now = QDateTime::fromString(u"2026-02-03T12:00:00"_s, Qt::ISODate);
        QCOMPARE(pendingReminders({task}, {}, now).size(), size_t(1)); // missed during sleep/startup
        QMap<QString, QString> persisted{{task.id, task.reminder}};
        QVERIFY(pendingReminders({task}, persisted, now).empty()); // survives reload
        task.reminder = now.addSecs(3600).toString(Qt::ISODate);
        QVERIFY(pendingReminders({task}, persisted, now).empty());
        QCOMPARE(pendingReminders({task}, persisted, now.addSecs(3601)).size(), size_t(1));
        task.done = true;
        QVERIFY(pendingReminders({task}, {}, now.addDays(5)).empty());
    }

    void remoteDates()
    {
        auto task = TodoistClient::parseTask({{u"id"_s, u"abc"_s}, {u"content"_s, u"Task"_s},
            {u"project_id"_s, u"p1"_s}, {u"due"_s, QJsonObject{{u"date"_s, u"2026-12-03T10:00:00"_s},
                {u"timezone"_s, u"Asia/Jerusalem"_s}, {u"is_recurring"_s, true}, {u"string"_s, u"every day"_s}}}},
                {{u"p1"_s, u"Work"_s}});
        QCOMPARE(task.project, u"Work"_s);
        QCOMPARE(task.due, u"2026-12-03T08:00:00Z"_s);
        QVERIFY(task.recurring);
        QCOMPARE(task.repeat, u"every day"_s);
    }

    void apiPaginationAndWrites()
    {
        Server server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        int mutations = 0;
        server.respond = [&](const Server::Request &request) {
            if (request.method == "POST")
            {
                ++mutations;
                if (request.path.endsWith("/close")) return QByteArray("HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n");
                return Server::json({{u"id"_s, u"new"_s}});
            }
            if (request.path.startsWith("/api/v1/projects"))
                return Server::json({{u"results"_s, QJsonArray{QJsonObject{{u"id"_s, u"p"_s}, {u"name"_s, u"Work"_s}}}}});
            const bool second = request.path.contains("cursor=");
            QJsonObject item{{u"id"_s, second ? u"b"_s : u"a"_s}, {u"content"_s, second ? u"Second"_s : u"First"_s}, {u"project_id"_s, u"p"_s}};
            return Server::json({{u"results"_s, QJsonArray{item}}, {u"next_cursor"_s, second ? QJsonValue{} : QJsonValue(u"page two/+"_s)}});
        };
        TodoistClient client(nullptr, server.url());
        std::vector<Task> received;
        int deliveries = 0;
        connect(&client, &TodoistClient::tasksReady, &client, [&](const std::vector<Task> &tasks) { received = tasks; ++deliveries; });
        client.setToken(u"fixture-secret"_s);
        client.refresh();
        QTRY_COMPARE(deliveries, 1);
        QCOMPARE(received.size(), size_t(2));
        QCOMPARE(received[1].project, u"Work"_s);
        QVERIFY(server.requests[0].headers.contains("Authorization: Bearer fixture-secret"));
        QVERIFY(server.requests[2].path.contains("page%20two"));
        client.quickAdd(u"Send proposal tomorrow at 3pm #Work"_s);
        QTRY_COMPARE(deliveries, 2);
        QCOMPARE(mutations, 1);
        const auto body = QJsonDocument::fromJson(server.requests[3].body).object();
        QVERIFY(body[u"auto_reminder"].toBool());
        QCOMPARE(body[u"text"].toString(), u"Send proposal tomorrow at 3pm #Work p3"_s);
        client.complete(u"a"_s);
        QTRY_COMPARE(deliveries, 3);
        QCOMPARE(mutations, 2);
        QVERIFY(server.requests[7].path.endsWith("/tasks/a/close"));
        client.update(u"b"_s, {{u"due_date"_s, u"2026-12-10"_s}, {u"priority"_s, int(Priority::High)}});
        QTRY_COMPARE(deliveries, 4);
        QCOMPARE(mutations, 3);
        QVERIFY(server.requests[11].path.endsWith("/tasks/b"));
        QCOMPARE(QJsonDocument::fromJson(server.requests[11].body).object()[u"priority"].toInt(), 3);
    }

    void apiFailuresDoNotPublishOrRetry()
    {
        Server server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        int mode = 0;
        server.respond = [&](const Server::Request &request) {
            if (mode == 1) return Server::json({}, 401);
            if (mode == 2) return Server::json({}, 429, "Retry-After: 60\r\n");
            if (mode == 3) return Server::json({}, 302, "Location: http://127.0.0.1/steal\r\n");
            if (mode == 4) return Server::json({}, 500);
            if (request.path.contains("projects")) return Server::json({{u"results"_s, QJsonArray{}}});
            return Server::json({{u"results"_s, QJsonArray{QJsonObject{{u"id"_s, u"one"_s}}}}, {u"next_cursor"_s, u"loop"_s}});
        };
        TodoistClient client(nullptr, server.url());
        int deliveries = 0;
        connect(&client, &TodoistClient::tasksReady, &client, [&] { ++deliveries; });
        QSignalSpy status(&client, &TodoistClient::statusChanged);
        client.setToken(u"fixture"_s);
        client.refresh();
        QTRY_VERIFY(!client.busy());
        QCOMPARE(deliveries, 0);
        QVERIFY(status.last()[0].toString().contains(u"pagination"));
        mode = 1;
        client.refresh();
        QTRY_VERIFY(!client.busy());
        QVERIFY(status.last()[0].toString().contains(u"rejected"));
        mode = 2;
        client.refresh();
        QTRY_VERIFY(!client.busy());
        const auto count = server.requests.size();
        client.refresh();
        client.quickAdd(u"Test"_s);
        QTest::qWait(30);
        QCOMPARE(server.requests.size(), count);
        mode = 3;
        client.setToken(u"fixture"_s);
        client.refresh();
        QTRY_VERIFY(!client.busy());
        QVERIFY(status.last()[0].toString().contains(u"redirected"));
        QCOMPARE(server.requests.size(), count + 1);
        mode = 4;
        client.quickAdd(u"Test"_s);
        QTRY_VERIFY(!client.busy());
        QVERIFY(status.last()[0].toString().contains(u"may have reached"));
        QCOMPARE(server.requests.size(), count + 2);
        QTest::qWait(30);
        QCOMPARE(server.requests.size(), count + 2);
    }

    void changingAccountsInvalidatesRequests()
    {
        Server server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        server.respond = [](const Server::Request &request) {
            if (request.headers.contains("Bearer old-account"))
                return Server::json({}, 401); // Must not leak this response into the new account's state.
            if (request.path.contains("projects")) return Server::json({{u"results"_s, QJsonArray{}}});
            return Server::json({{u"results"_s, QJsonArray{QJsonObject{{u"id"_s, u"new-task"_s}, {u"content"_s, u"New account"_s}}}}});
        };
        TodoistClient client(nullptr, server.url());
        int deliveries = 0;
        std::vector<Task> tasks;
        connect(&client, &TodoistClient::tasksReady, &client, [&](const std::vector<Task> &value) { tasks = value; ++deliveries; });
        QSignalSpy status(&client, &TodoistClient::statusChanged);
        client.setToken(u"old-account"_s);
        client.refresh();
        client.setToken(u"new-account"_s);
        client.refresh();
        QTRY_COMPARE(deliveries, 1);
        QCOMPARE(tasks.size(), size_t(1));
        QCOMPARE(tasks[0].title, u"New account"_s);
        for (const auto &event : status) QVERIFY(!event[0].toString().contains(u"rejected"));
    }
};
QTEST_GUILESS_MAIN(Tests)
#include "test.moc"
