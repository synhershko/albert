// Copyright (c) 2024-2025 Manuel Schneider

#include "frontend.h"
#include "query.h"
#include "queryengine.h"
#include "queryexecution.h"
#include "session.h"
using namespace albert::detail;
using namespace albert;
using namespace std;

Session::Session(QueryEngine &e, Frontend &f) : engine_(e), frontend_(f)
{
    connect(&frontend_, &Frontend::inputChanged,
            this, &Session::runQuery);
    runQuery(frontend_.input());
}

Session::~Session()
{
    stopping_ = true;
    disconnect(&frontend_, nullptr, this, nullptr);
    frontend_.setQuery(nullptr);
    for (const auto &query : queries_)
        query->cancel();
}

void Session::runQuery(const QString &query_string)
{
    if (stopping_)
        return;
    if(!queries_.empty())
        queries_.back()->cancel();
    auto &q = queries_.emplace_back(engine_.query(query_string));
    frontend_.setQuery(q.get());
}
