// Copyright (c) 2025-2025 Manuel Schneider

#include "ratelimiter.h"
#include <QPointer>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <chrono>
#include <mutex>
#include <queue>
#include <limits>
using namespace albert::detail;
using namespace albert;
using namespace std::chrono;
using namespace std;


class detail::RateLimiter::Private
{
public:
    RateLimiter *q;
    time_point<steady_clock> until;
    queue<QPointer<Acquire>> wait_queue;
    mutable mutex mtx;
    bool scheduled = false;

    // Called with mtx held. Clamp to QTimer's supported interval.
    int remaining() const
    {
        const auto ms = ceil<milliseconds>(until - steady_clock::now()).count();
        return static_cast<int>(clamp<decltype(ms)>(ms, 0, numeric_limits<int>::max()));
    }

    void schedule()
    {
        scheduled = true;
        QTimer::singleShot(remaining(), q, [this] { grantNext(); });
    }

    void grantNext()
    {
        QPointer<RateLimiter> owner(q);
        QPointer<Acquire> acquire;
        {
            lock_guard lock(mtx);
            if (remaining() > 0)
            {
                schedule();
                return;
            }
            while (!wait_queue.empty() && !acquire)
            {
                acquire = wait_queue.front();
                wait_queue.pop();
            }
            if (!acquire)
            {
                scheduled = false;
                return;
            }
        }

        // A grant can acquire again or destroy the limiter. Never hold the mutex
        // across user callbacks, and check its lifetime before touching Private.
        emit acquire->granted();
        if (!owner)
            return;

        lock_guard lock(mtx);
        scheduled = false;
        if (!wait_queue.empty())
            schedule(); // let queued coroutine resumptions establish the next cooldown first
    }

    void queueAcquire(Acquire *acquire)
    {
        lock_guard lock(mtx);
        wait_queue.push(acquire);
        if (!scheduled)
            schedule();
    }

};

RateLimiter::RateLimiter():
    d(make_unique<RateLimiter::Private>(this))
{}

RateLimiter::~RateLimiter() {}

void RateLimiter::limit(milliseconds delay)
{
    lock_guard lock(d->mtx);
    d->until = steady_clock::now() + delay;
}

bool RateLimiter::isLimited() const
{
    lock_guard lock(d->mtx);
    return d->remaining() > 0;
}

unique_ptr<Acquire> RateLimiter::acquire()
{
    auto acquire = make_unique<Acquire>();
    d->queueAcquire(acquire.get());
    return acquire;
}

bool Acquire::Awaiter::await_ready() const noexcept { return false; }

void Acquire::Awaiter::await_suspend(std::coroutine_handle<> handle)
{
    QObject::connect(acquire, &Acquire::granted,
                     acquire, [handle]() mutable { handle.resume(); },
                     Qt::QueuedConnection);
}

void Acquire::Awaiter::await_resume() const noexcept {}
