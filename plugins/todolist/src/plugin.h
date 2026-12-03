// SPDX-License-Identifier: MIT
#pragma once
#include "notestore.h"
#include "todoistclient.h"
#include <albert/extensionplugin.h>
#include <albert/rankedqueryhandler.h>
#include <albert/plugindependency.h>
#include <albert/plugin/obsidian.h>
#include <albert/notification.h>
#include <QFileSystemWatcher>
#include <QFutureWatcher>
#include <QTimer>
#include <mutex>

class Plugin : public albert::ExtensionPlugin, public albert::RankedQueryHandler
{
    ALBERT_PLUGIN
public:
    Plugin();
    ~Plugin() override;
    QString defaultTrigger() const override;
    QString synopsis(const QString &) const override;
    std::vector<albert::RankItem> rankItems(albert::QueryContext &) override;
    albert::ItemGenerator items(albert::QueryContext &) override;
    QWidget *buildConfigWidget() override;

signals:
    void statusChanged(const QString &status);

private:
    struct Snapshot
    {
        std::vector<todo::Task> tasks;
        QString status, root;
        bool remote = false;
        int generation = 0;
    };
    void configure();
    void refresh();
    void setStatus(const QString &status);
    void setToken(const QString &token);
    void readToken();
    void writeCache(const std::vector<todo::Task> &tasks);
    void checkReminders();
    void openTask(const todo::Task &task, int generation);
    bool current(int generation);
    void create(const QString &text, int generation);
    void edit(std::optional<todo::Task> task, int generation);
    void changeNote(const todo::Task &task, const QMap<QString, QString> &changes, int generation);
    void complete(const todo::Task &task, int generation);
    void postpone(const todo::Task &task, int generation);
    void snooze(const todo::Task &task, int generation);
    std::shared_ptr<albert::Item> taskItem(const todo::Task &task, const Snapshot &snapshot);
    Snapshot snapshot() const;
    void setTrigger(const QString &trigger) override;
    QString triggerText() const;

    mutable std::mutex mutex_;
    Snapshot snapshot_;
    QString trigger_ = QStringLiteral("todo ");
    int generation_ = 0, scan_generation_ = 0;
    bool remote_ = false, rescan_ = false, editing_ = false, local_reminders_ = true;
    QString vault_id_, root_, folder_, token_hash_;
    QMap<QString, QString> delivered_;
    QMetaObject::Connection vault_connection_;
    albert::WeakDependency<obsidian::VaultProvider> obsidian_;
    todo::TodoistClient client_;
    QFileSystemWatcher watcher_;
    QFutureWatcher<todo::NoteScan> scan_;
    QTimer debounce_, refresh_timer_, reminder_timer_;
    albert::Notification notification_;
};
