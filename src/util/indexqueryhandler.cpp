// Copyright (c) 2023-2026 Manuel Schneider

#include "indexqueryhandler.h"
#include "itemindex.h"
#include "querycontext.h"
#include <mutex>
#include <optional>
using namespace albert;
using namespace std;

class IndexQueryHandler::Private
{
public:
    shared_ptr<const ItemIndex> index;
    mutex index_mutex;
    optional<bool> fuzzy;
    uint64_t generation = 0;
};

IndexQueryHandler::IndexQueryHandler() : d(new Private()) {}
IndexQueryHandler::~IndexQueryHandler() = default;

void IndexQueryHandler::setIndexItems(vector<IndexItem> &&items)
{
    bool fuzzy;
    uint64_t generation;
    {
        lock_guard lock(d->index_mutex);
        if (!d->fuzzy) return;
        fuzzy = *d->fuzzy;
        generation = ++d->generation;
    }
    auto index = make_shared<ItemIndex>(MatchConfig{.fuzzy = fuzzy});
    index->setItems(::move(items));
    // Build and retire snapshots outside the lock; readers retain their own snapshot.
    shared_ptr<const ItemIndex> retired;
    {
        lock_guard lock(d->index_mutex);
        if (generation != d->generation) return;
        retired = exchange(d->index, ::move(index));
    }
}

vector<RankItem> IndexQueryHandler::rankItems(QueryContext &ctx)
{
    shared_ptr<const ItemIndex> index;
    {
        lock_guard lock(d->index_mutex);
        index = d->index;
    }
    return index ? index->search(ctx.query(), [&ctx] { return ctx.isValid(); })
                 : vector<RankItem>{};
}

bool IndexQueryHandler::supportsFuzzyMatching() const { return true; }

void IndexQueryHandler::setFuzzyMatching(bool fuzzy)
{
    {
        lock_guard lock(d->index_mutex);
        if (d->fuzzy == fuzzy) return;
        d->fuzzy = fuzzy;
        ++d->generation;
    }
    updateIndexItems();
}
