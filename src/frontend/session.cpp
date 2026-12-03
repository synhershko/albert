// Copyright (c) 2024-2025 Manuel Schneider

#include "frontend.h"
#include "query.h"
#include "queryengine.h"
#include "queryexecution.h"
#include "session.h"
#include <algorithm>
using namespace albert::detail;
using namespace albert;
using namespace std;

Session::Session(QueryEngine &e, Frontend &f) : engine_(e), frontend_(f)
{
    query_timer_.setSingleShot(true);
    connect(&query_timer_, &QTimer::timeout, this, [this] { runQuery(pending_query_); });
    connect(&frontend_, &Frontend::inputChanged,
            this, [this](const QString &text) {
                pending_query_ = text;
                query_timer_.start(0);
            });
    pending_query_ = frontend_.input();
    query_timer_.start(0);
}

Session::~Session()
{
    stop();
    // Async execution destructors may run a nested event loop while joining.
    // Do not inspect the query vector once its destruction has begun.
    for (const auto &query : queries_)
        disconnect(&query->execution(), nullptr, this, nullptr);
}

void Session::stop()
{
    if (stopping_)
        return;
    stopping_ = true;
    query_timer_.stop();
    disconnect(&frontend_, nullptr, this, nullptr);
    frontend_.setQuery(nullptr);
    for (const auto &query : queries_)
        query->cancel();
    if (!isActive())
        emit finished();
}

bool Session::isActive() const
{
    return ranges::any_of(queries_, [](const auto &query) {
        return query->execution().isActive();
    });
}

void Session::runQuery(const QString &query_string)
{
    if (stopping_)
        return;
    if(!queries_.empty())
        queries_.back()->cancel();
    auto &q = queries_.emplace_back(engine_.query(query_string));
    connect(&q->execution(), &QueryExecution::activeChanged, this, [this] {
        if (stopping_ && !isActive())
            emit finished();
    });
    frontend_.setQuery(q.get());
}
