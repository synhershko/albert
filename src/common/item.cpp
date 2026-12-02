// Copyright (c) 2023-2025 Manuel Schneider

#include "item.h"
#include <map>
using namespace albert;

Item::~Item() {}

Item::Drag::~Drag() = default;

QString Item::inputActionText() const { return text(); }

std::vector<Action> Item::actions() const { return {}; }

void Item::addObserver(Item::Observer*) {}

void Item::removeObserver(Item::Observer*) {}


Item::Observer::~Observer() = default;


class detail::DynamicItem::Private
{
public:
    // A registration is shared with an in-progress notification. Its identity also
    // distinguishes an observer removed and re-added during that notification.
    using Observers = std::map<Item::Observer*, std::shared_ptr<size_t>>;
    std::shared_ptr<Observers> observers = std::make_shared<Observers>();
};

detail::DynamicItem::DynamicItem() :
    d(std::make_unique<detail::DynamicItem::Private>())
{}

detail::DynamicItem::~DynamicItem() { d->observers->clear(); }

void detail::DynamicItem::dataChanged() const
{
    const auto observers = d->observers;
    const auto snapshot = *observers;
    for (const auto &[observer, registration] : snapshot)
        if (auto it = observers->find(observer);
            it != observers->end() && it->second == registration)
            observer->onItemChanged(this);
}

void detail::DynamicItem::addObserver(Item::Observer *o)
{
    auto [it, inserted] = d->observers->try_emplace(o);
    if (inserted)
        it->second = std::make_shared<size_t>(0);
    ++*it->second;
}

void detail::DynamicItem::removeObserver(Item::Observer *o)
{
    if (auto it = d->observers->find(o); it != d->observers->end() && --*it->second == 0)
        d->observers->erase(it);
}

