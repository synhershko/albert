// SPDX-License-Identifier: MIT

#pragma once
#include "querycontext.h"
#include <QString>

// These processors consume literal text: trimming can change commands, file
// names, hashes, or newly created snippet contents. Search-only input is trimmed.
inline QString normalizedQueryInput(const QString &input, const QString &handler_id)
{
    if (handler_id == QLatin1String("commandline")
        || handler_id == QLatin1String("rootbrowser")
        || handler_id == QLatin1String("homebrowser")
        || handler_id == QLatin1String("hash"))
        return input;
    if (handler_id == QLatin1String("snippets"))
    {
        qsizetype first = 0;
        while (first < input.size() && input.at(first).isSpace())
            ++first;
        if (first < input.size() && input.at(first) == u'+')
            return input.mid(first);
    }
    return input.trimmed();
}

// Global handlers share an execution, but each needs its own normalized input.
class HandlerQueryContext final : public albert::QueryContext
{
public:
    HandlerQueryContext(albert::QueryContext &context, const QString &handler_id)
        : context_(context), input_(normalizedQueryInput(context.query(), handler_id)) {}

    bool isValid() const override { return context_.isValid(); }
    const albert::QueryHandler &handler() const override { return context_.handler(); }
    QString trigger() const override { return context_.trigger(); }
    QString query() const override { return input_; }
    const albert::UsageScoring &usageScoring() const override { return context_.usageScoring(); }

private:
    albert::QueryContext &context_;
    QString input_;
};
