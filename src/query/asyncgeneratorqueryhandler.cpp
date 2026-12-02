// Copyright (c) 2023-2025 Manuel Schneider

#include "asyncgeneratorqueryhandler.h"
#include "logging.h"
#include "queryexecution.h"
#include <QCoroAsyncGenerator>
#include <QCoroTask>
#include <QSignalBlocker>
#include <QPointer>
using namespace Qt::StringLiterals;
using namespace albert;
using namespace std;

class AsyncExecution final : public QueryExecution
{
    unique_ptr<AsyncItemGenerator> generator;
    optional<AsyncItemGenerator::iterator> iterator;
    using Batch = optional<vector<shared_ptr<Item>>>;
    QCoro::Task<Batch> fetch_task;
    QCoro::Task<> delivery_task;
    bool active;
    bool failed = false;
    bool destroying = false;

public:

    AsyncExecution(QueryContext &ctx, AsyncItemGenerator &&gen)
        : QueryExecution(ctx)
        , generator(make_unique<AsyncItemGenerator>(::move(gen)))
        , iterator(nullopt)
        , active(false)
    {
        fetchMore();
    }

    ~AsyncExecution()
    {
        // QCoro::Task destruction does not cancel a suspended task. Its continuation must
        // finish before the generator and query context it refers to are destroyed.
        destroying = true;
        const QSignalBlocker blocker(this);
        if (!fetch_task.isReady())
            QCoro::waitFor(fetch_task);
    }

    void cancel() override
    {
        // Deleting the generator, forces coroutine frame destruction and as such MAY BLOCK because
        // the coroutine implementation deliberately does so, e.g. to join a thread or such.
        // Since it must not block, deleting the generator on cancel is not an option.
    }

    bool isActive() const override { return active; }

    bool canFetchMore() const override {
        return !failed && context.isValid()
               && (!iterator
                   // https://github.com/qcoro/qcoro/issues/294
                   || *iterator != const_cast<AsyncItemGenerator&>(*generator).end());
    }

    void fetchMore() override
    {
        if (destroying || active || !canFetchMore())
            return;

        const QPointer<AsyncExecution> guard(this);
        emit activeChanged(active = true);
        if (!guard)
            return;

        fetch_task = fetchMoreTask();
        delivery_task = fetch_task.then([guard](Batch batch) {
            if (!guard || guard->destroying)
                return;
            // Deliver only after the producer and its completion stack have unwound.
            // A UI callback is then free to destroy the query, even during insertion.
            QMetaObject::invokeMethod(guard.data(), [guard, batch = ::move(batch)]() mutable {
                if (!guard || guard->destroying)
                    return;
                if (!batch)
                    guard->failed = true;
                else if (guard->context.isValid())
                    guard->results.add(::move(*batch));
                if (guard)
                    emit guard->activeChanged(guard->active = false);
            }, Qt::QueuedConnection);
        });
    }

    QCoro::Task<Batch> fetchMoreTask()
    {
        try {

            if (iterator)
                co_await ++(*iterator);
            else
                iterator = co_await generator->begin();

            if (*iterator != generator->end())
                co_return ::move(**iterator);
            co_return vector<shared_ptr<Item>>{};

        } catch (const exception &e) {
            WARN << u"AsyncGeneratorQueryHandler threw exception:\n"_s << e.what();
        }
        catch (...)
        {
            WARN << u"AsyncGeneratorQueryHandler threw unknown exception."_s;
        }
        co_return nullopt;
    }
};

AsyncGeneratorQueryHandler::~AsyncGeneratorQueryHandler() {}

unique_ptr<QueryExecution> AsyncGeneratorQueryHandler::execution(QueryContext &ctx)
{ return make_unique<AsyncExecution>(ctx, items(ctx)); }
