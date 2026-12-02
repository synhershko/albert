// Copyright (c) 2023-2025 Manuel Schneider

#include "extension.h"
#include "logging.h"
#include "messagebox.h"
#include "queryresults.h"
using namespace albert;
using namespace std;

QueryResults::QueryResults(const QueryContext &ctx) : context(ctx){}

QueryResults::~QueryResults()
{
    for (auto &result_item : results)
        result_item.item->removeObserver(this);
}

bool QueryResults::activate(uint item_idx, uint action_idx)
{
    try {
        auto [e, i] = results.at(item_idx);

        try {
            auto a = i->actions().at(action_idx);
            // Actions and activation observers may destroy this query or unload the extension.
            const auto extension_id = e->id();
            const auto extension_name = e->name();
            const auto item_id = i->id();
            const auto item_text = i->text();

            INFO << QString("Activating action %1 > %2 > %3 (%4 > %5 > %6) ")
                        .arg(extension_id, item_id, a.id, extension_name, item_text, a.text);

            // Order is cumbersome here

            emit resultActivated(context.query(), extension_id, item_id, a.id);

            // May delete the query, due to hide()
            // Note to myself:
            // - QTimer::singleShot(0, this, [a]{ a.function(); });
            //   Disconnects on query deletion.

            try {
                a.function();  // May delete the query, due to hide()
            } catch (const exception &exc) {
                const auto msg = QT_TR_NOOP("Exception in action");
                const auto fmt = QString("%1:\n\n%2 → %3 → %4\n\n%5");
                CRIT << fmt.arg(msg, extension_id, item_id, a.id, exc.what());
                critical(fmt.arg(tr(msg), extension_name, item_text, a.text, exc.what()));
            } catch (...) {
                const auto msg = QT_TR_NOOP("Unknown exception in action");
                const auto fmt = QString("%1:\n\n%2 → %3 → %4");
                CRIT << fmt.arg(msg, extension_id, item_id, a.id);
                critical(fmt.arg(tr(msg), extension_name, item_text, a.text));
            }
            return a.hide_on_activation;
        }
        catch (const out_of_range&) {
            WARN << "Activated action index is invalid:" << action_idx;
        }
    }
    catch (const out_of_range&) {
        WARN << "Activated item index is invalid:" << item_idx;
    } catch (const exception &exc) {
        WARN << "Exception preparing action:" << exc.what();
    } catch (...) {
        WARN << "Unknown exception preparing action.";
    }
    return false;
}

QWidget *QueryResults::preview(uint item_idx, uint action_idx) const
{
    try {
        const auto item = results.at(item_idx).item;
        const auto actions = item->actions();
        if (const auto &a = actions.at(action_idx); a.preview)
            return a.preview();
    } catch (const out_of_range&) {
    } catch (const exception &exc) {
        WARN << "Exception in preview:" << exc.what();
    } catch (...) {
        WARN << "Unknown exception in preview.";
    }
    return nullptr;
}

void QueryResults::onItemChanged(const Item *item)
{
    // O(n) but since the results are populated lazy this should be okay.
    if (auto it = find_if(results.begin(), results.end(),
                          [=](const auto &ri){ return ri.item.get() == item; });
        it != results.end())
        emit resultChanged(distance(results.begin(), it));
}
