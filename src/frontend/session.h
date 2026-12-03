// Copyright (c) 2024 Manuel Schneider

#pragma once
#include <QObject>
#include <QTimer>
#include <vector>
#include <memory>
class QueryEngine;
namespace albert::detail {
class Query;
class Frontend;
}

class Session : public QObject
{
    Q_OBJECT

public:

    Session(QueryEngine &engine, albert::detail::Frontend &frontend);
    ~Session();

    // Detach the UI and cancel without waiting for producers to finish.
    void stop();
    bool isActive() const;

signals:
    void finished();

private:

    void runQuery(const QString &query);

    QueryEngine &engine_;
    albert::detail::Frontend &frontend_;
    std::vector<std::unique_ptr<albert::detail::Query>> queries_;
    QTimer query_timer_;
    QString pending_query_;
    bool stopping_ = false;

};

