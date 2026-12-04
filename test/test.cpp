// Copyright (c) 2024-2025 Manuel Schneider

#include "app.h"
#include "asyncgeneratorqueryhandler.h"
#include "backgroundexecutor.h"
#include "download.h"
#include "fallbackhandler.h"
#include "generatorqueryhandler.h"
#include "globalqueryhandler.h"
#include "query.h"
#include "queryexecution.h"
#include "queryresults.h"
#include "rankitem.h"
#include "ratelimiter.h"
#include "session.h"
#include "frontend.h"
#include "queryengine.h"
#include <QCoroTask>
#include "usagescoring.h"
#include <QCoroAsyncGenerator>
#include <QCoroGenerator>
#include <QCoroTimer>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <QElapsedTimer>
#include "extensionplugin.h"
#include "extensionregistry.h"
#include "icon.h"
#include "inputhistory.h"
#include "itemindex.h"
#include "indexqueryhandler.h"
#include "querycontext.h"
#include "levenshtein.h"
#include "matcher.h"
#include "plugininstance.h"
#include "pluginloader.h"
#include "pluginmetadata.h"
#include "pluginprovider.h"
#include "pluginregistry.h"
#include "querypreprocessing.h"
#include "standarditem.h"
#include "test.h"
#include "topologicalsort.hpp"
#include <QSettings>
#include <QTemporaryFile>
#include <QTimer>
#include <set>
#include <unistd.h>
using namespace Qt::StringLiterals;
using namespace albert;
using namespace std::chrono;
using namespace std;

QTEST_GUILESS_MAIN(AlbertTests)

class MockApp : public albert::App
{
    // App interface
public:
    void show(const QString &input_text) override {}
    void showSettings(QString plugin_id) override {}
    bool localizationEnabled() const override { return true; }
    const map<QString, Extension *> &extensions() const override {
        static map<QString, Extension *> m;
        return m;
    }
    unique_ptr<QSettings> settings() override { return make_unique<QSettings>(); }
    unique_ptr<QSettings> state() override { return make_unique<QSettings>(); }
    static inline auto here = filesystem::path("./");
    const filesystem::path &cacheLocation() override { return here; }
    const filesystem::path &configLocation() override { return here; }
    const filesystem::path &dataLocation() override { return here; }
};

void AlbertTests::initTestCase() { static MockApp app; }

void AlbertTests::calculator_result_priority()
{
    const ItemKey calculation{"calculator_qalculate", "qalc-res"};
    const ItemKey error{"calculator_qalculate", "qalc-err"};
    const ItemKey application{"applications", "calculator"};
    for (bool prioritize_perfect_match : {false, true})
        for (bool used_calculator : {false, true})
        {
            auto history = make_shared<unordered_map<ItemKey, double>>();
            history->emplace(application, 0.99);
            history->emplace(error, 0.5);
            if (used_calculator)
                history->emplace(calculation, 0.1);
            UsageScoring scoring{prioritize_perfect_match, 1.0, history};
            vector<RankItem> results{
                {StandardItem::make(calculation.item_id, u"123456789"_s, u""_s, {}), 1.0},
                {StandardItem::make(error.item_id, u"Evaluation error"_s, u""_s, {}), 0.0}
            };
            scoring.modifyMatchScores(calculation.extension_id, results);
            RankItem app{StandardItem::make(application.item_id, u"1"_s, u""_s, {}),
                         scoring.modifiedMatchScore(application, 1.0)};
            QVERIFY(results[0] > app);
            QVERIFY(app < results[0]);
            QVERIFY(results[0] > results[1]);
            QCOMPARE(results[1].score, 1.5);
            QCOMPARE(app.score, prioritize_perfect_match ? 2.99 : 1.99);
            // Matching item IDs in other plugins must retain ordinary ranking.
            QCOMPARE(scoring.modifiedMatchScore({"other", "qalc-res"}, 1.0),
                     prioritize_perfect_match ? 2.0 : 1.0);
        }
}

void AlbertTests::ai_results_last()
{
    for (bool prioritize_perfect_match : {false, true})
        for (bool used_ai : {false, true})
            for (const auto &extension_id : {u"ollama"_s, u"claude"_s, u"codex"_s})
            {
                auto history = make_shared<unordered_map<ItemKey, double>>();
                const ItemKey ai{extension_id, u"ask"_s};
                if (used_ai)
                    history->emplace(ai, 0.99);
                UsageScoring scoring{prioritize_perfect_match, 1.0, history};
                vector<RankItem> results{
                    {StandardItem::make(ai.item_id, u"AI"_s, u""_s, {}), 1.0}
                };
                scoring.modifyMatchScores(extension_id, results);

                // Even an unused, weak or zero-score match must precede AI actions.
                // Reuse the item ID to ensure the policy is scoped to the plugin.
                for (double score : {0.0, 0.01, 0.5, 1.0})
                {
                    RankItem other{StandardItem::make(ai.item_id, u"Other plugin result"_s, u""_s, {}),
                                   scoring.modifiedMatchScore({u"other"_s, ai.item_id}, score)};
                    QVERIFY(other > results.front());
                    QVERIFY(results.front() < other);
                    QCOMPARE(other.score, prioritize_perfect_match && score == 1.0 ? 2.0 : score);
                }
            }
}

namespace {
class InputRecordingHandler : public GlobalQueryHandler, public FallbackHandler
{
public:
    QString handler_id, configured_trigger;
    mutable QString fallback_input;
    mutable int fallback_calls = 0;

    InputRecordingHandler(QString id, QString trigger)
        : handler_id(std::move(id)), configured_trigger(std::move(trigger)) {}
    QString id() const override { return handler_id; }
    QString name() const override { return handler_id; }
    QString description() const override { return {}; }
    QString defaultTrigger() const override { return configured_trigger; }
    vector<RankItem> rankItems(QueryContext &ctx) override
    {
        return {{StandardItem::make(u"input"_s, ctx.query(), ctx.trigger(), {}), 1.0}};
    }
    vector<shared_ptr<Item>> handleEmptyQuery() override
    {
        return {StandardItem::make(u"empty"_s, u"<empty query>"_s, {}, {})};
    }
    vector<shared_ptr<Item>> fallbacks(const QString &input) const override
    {
        fallback_input = input;
        ++fallback_calls;
        return {};
    }
};
}

void AlbertTests::query_input_whitespace_data()
{
    QTest::addColumn<QString>("handler_id");
    QTest::addColumn<QString>("trigger");
    QTest::addColumn<QString>("input");
    QTest::addColumn<QString>("expected");
    QTest::addColumn<bool>("triggered");

    QTest::newRow("global") << u"ordinary"_s << u"find "_s << u" \t hello  world \n"_s << u"hello  world"_s << false;
    QTest::newRow("unicode") << u"ordinary"_s << u"find "_s << u"\u2003hello\u00a0"_s << u"hello"_s << false;
    QTest::newRow("triggered") << u"ordinary"_s << u"find "_s << u"  find   hello  world \n"_s << u"hello  world"_s << true;
    QTest::newRow("empty trigger") << u"ordinary"_s << u"find "_s << u"  find "_s << u""_s << true;
    QTest::newRow("no separator") << u"ordinary"_s << u"find "_s << u"find"_s << u"find"_s << false;
    QTest::newRow("space trigger") << u"ordinary"_s << u" "_s << u" hello "_s << u"hello"_s << true;
    QTest::newRow("whitespace only") << u"ordinary"_s << u"find "_s << u" \t\n"_s << u"<empty query>"_s << false;
    QTest::newRow("all items") << u"ordinary"_s << u"find "_s << u"  *  "_s << u""_s << false;
    QTest::newRow("quoted spaces") << u"ordinary"_s << u"find "_s << u"  \" hello \"  "_s << u"\" hello \""_s << false;
    QTest::newRow("shell") << u"commandline"_s << u"!"_s << u"!  echo hello\\ "_s << u"  echo hello\\ "_s << true;
    QTest::newRow("global shell") << u"commandline"_s << u"!"_s << u"  echo hello\\ "_s << u"echo hello\\ "_s << false;
    QTest::newRow("shell leading whitespace") << u"commandline"_s << u"!"_s << u" !echo"_s << u"!echo"_s << false;
    QTest::newRow("shell embedded marker") << u"commandline"_s << u"!"_s << u"echo !hello"_s << u"echo !hello"_s << false;
    QTest::newRow("root path") << u"rootbrowser"_s << u"/"_s << u"  / tmp/file "_s << u" tmp/file "_s << true;
    QTest::newRow("home path") << u"homebrowser"_s << u"~"_s << u" ~/file "_s << u"/file "_s << true;
    QTest::newRow("hash") << u"hash"_s << u"hash "_s << u" hash   data  "_s << u"  data  "_s << true;
    QTest::newRow("hash whitespace") << u"hash"_s << u"hash "_s << u"hash   "_s << u"  "_s << true;
    QTest::newRow("global hash") << u"hash"_s << u"hash "_s << u"  md5 data  "_s << u"md5 data  "_s << false;
    QTest::newRow("snippet search") << u"snippets"_s << u"snip "_s << u" snip  hello  "_s << u"hello"_s << true;
    QTest::newRow("snippet create") << u"snippets"_s << u"snip "_s << u" snip  +  hello\n  "_s << u"+  hello\n  "_s << true;
}

void AlbertTests::query_input_whitespace()
{
    QFETCH(QString, handler_id);
    QFETCH(QString, trigger);
    QFETCH(QString, input);
    QFETCH(QString, expected);
    QFETCH(bool, triggered);
    ExtensionRegistry registry;
    QueryEngine engine(registry);
    InputRecordingHandler handler(handler_id, trigger);
    registry.registerExtension(&handler);
    {
        auto query = engine.query(input);
        QTRY_VERIFY(!query->execution().isActive());
        QCOMPARE(query->matches().count(), 1u);
        QCOMPARE(query->matches()[0].item->text(), expected);
        QCOMPARE(query->trigger(), triggered ? trigger : QString());
        QCOMPARE(handler.fallback_calls, input.trimmed().isEmpty() ? 0 : 1);
        QCOMPARE(handler.fallback_input, input.trimmed());
    }
    registry.deregisterExtension(&handler);
}

void AlbertTests::query_input_per_processor()
{
    ExtensionRegistry registry;
    QueryEngine engine(registry);
    InputRecordingHandler ordinary(u"ordinary"_s, u"find "_s);
    InputRecordingHandler hash(u"hash"_s, u"hash "_s);
    registry.registerExtension(&ordinary);
    registry.registerExtension(&hash);
    {
        auto query = engine.query(u"  md5 data  "_s);
        QTRY_VERIFY(!query->execution().isActive());
        QCOMPARE(query->matches().count(), 2u);
        for (unsigned i = 0; i < query->matches().count(); ++i)
        {
            const auto &result = query->matches()[i];
            QCOMPARE(result.item->text(), result.extension->id() == u"hash"_s
                                             ? u"md5 data  "_s : u"md5 data"_s);
        }
    }
    registry.deregisterExtension(&hash);
    registry.deregisterExtension(&ordinary);
}

void AlbertTests::topological_sort_linear()
{
    auto result = topologicalSort(map<int, set<int>>{{1, {2}}, {2, {3}}, {3, {}}});
    auto expect = vector<int>{3, 2, 1};
    QCOMPARE(result.sorted, expect);
    QVERIFY(result.error_set.empty());
}

void AlbertTests::topological_sort_diamond()
{
    auto result = topologicalSort(map<int, set<int>>{{1, {}}, {2, {1}}, {3, {1}}, {4, {2, 3}}});
    // auto expect = vector<int>{1,2,3,4};  // or …
    auto expect = vector<int>{1, 3, 2, 4};
    QCOMPARE(result.sorted, expect);
    QVERIFY(result.error_set.empty());
}

void AlbertTests::topological_sort_cycle()
{
    auto result = topologicalSort(map<int, set<int>>{{1, {2}}, {2, {1}}});
    auto expect = map<int, set<int>>{{1, {2}}, {2, {1}}};
    QVERIFY(result.sorted.empty());
    QCOMPARE(result.error_set, expect);
}

void AlbertTests::topological_sort_not_existing_node()
{
    auto result = topologicalSort(map<int, set<int>>{{1, {2}}});
    auto expect = map<int, set<int>>{{1, {2}}};
    QVERIFY(result.sorted.empty());
    QCOMPARE(result.error_set, expect);
}

void AlbertTests::plugin_registry()
{
    using enum Plugin::State;

    struct PluginInstanceMock : public ExtensionPlugin{};

    struct PluginLoaderMock : public PluginLoader
    {
        QString path_;
        albert::PluginMetadata metadata_;
        unique_ptr<PluginInstanceMock> instance_;

        PluginLoaderMock(const QString &id):
            path_("/mock/plugin/" + id),
            metadata_{
                .id=id,
                .version="1.0.0",
                .name=id,
                .description=id + " description"
            }
        {}
        ~PluginLoaderMock() {}

        QString path() const noexcept override { return path_; }
        const albert::PluginMetadata &metadata() const noexcept override { return metadata_; }
        albert::PluginInstance *instance() noexcept override { return instance_.get(); }
    };

    struct SyncPluginLoaderMock : public PluginLoaderMock
    {
        using PluginLoaderMock::PluginLoaderMock;

        void load() noexcept override
        {
            PluginLoader::current_loader = this;
            instance_ = make_unique<PluginInstanceMock>();
            emit finished({});
        }
        void unload() noexcept override
        {
            instance_.reset();
        }
    };

    struct AsyncPluginLoaderMock : public SyncPluginLoaderMock
    {
        using SyncPluginLoaderMock::SyncPluginLoaderMock;
        void load() noexcept override
        {
            QTimer::singleShot(10, this,  [this](){ SyncPluginLoaderMock::load(); });
        }
    };

    struct PluginProviderMock : public PluginProvider
    {
        vector<PluginLoader *> loaders_;
        PluginProviderMock(vector<PluginLoader*> p) : loaders_(p){}

        QString id() const noexcept override { return "testpluginprovider"; }
        QString name() const noexcept override { return "Mock Plugin Provider"; }
        QString description() const noexcept override { return "Mock Plugin Provider Description"; }

        vector<PluginLoader *> plugins() const override { return loaders_; }
    };

    // Diamond
    auto owner0 = make_unique<AsyncPluginLoaderMock>("testplugin0");
    auto owner1 = make_unique<AsyncPluginLoaderMock>("testplugin1");
    auto owner2 = make_unique<AsyncPluginLoaderMock>("testplugin2");
    auto owner3 = make_unique<AsyncPluginLoaderMock>("testplugin3");
    auto *loader0 = owner0.get();
    auto *loader1 = owner1.get();
    auto *loader2 = owner2.get();
    auto *loader3 = owner3.get();
    loader0->metadata_.plugin_dependencies = {"testplugin1", "testplugin2"};
    loader1->metadata_.plugin_dependencies = {"testplugin3"};
    loader2->metadata_.plugin_dependencies = {"testplugin3"};

    const auto loaders = vector<PluginLoader*>{loader0, loader1, loader2, loader3};

    for (const auto &loader : loaders)
        app().settings()->setValue(QString("%1/enabled").arg(loader->metadata().id), false);

    PluginProviderMock provider(loaders);
    ExtensionRegistry ext_reg;
    PluginRegistry plu_reg(ext_reg, true);
    ext_reg.registerExtension(&provider);

    QVERIFY(ext_reg.extensions().contains("testpluginprovider"));
    QCOMPARE(plu_reg.plugins().size(), 4);

    QVERIFY(plu_reg.plugins().contains("testplugin0"));
    QVERIFY(plu_reg.plugins().contains("testplugin1"));
    QVERIFY(plu_reg.plugins().contains("testplugin2"));
    QVERIFY(plu_reg.plugins().contains("testplugin3"));

    const auto p0 = &plu_reg.plugins().at("testplugin0");
    const auto p1 = &plu_reg.plugins().at("testplugin1");
    const auto p2 = &plu_reg.plugins().at("testplugin2");
    const auto p3 = &plu_reg.plugins().at("testplugin3");

    QCOMPARE(plu_reg.dependencies(p0).size(), 2);
    QCOMPARE(plu_reg.dependencies(p1).size(), 1);
    QCOMPARE(plu_reg.dependencies(p2).size(), 1);
    QCOMPARE(plu_reg.dependencies(p3).size(), 0);
    QVERIFY(plu_reg.dependencies(p0).contains(p1));
    QVERIFY(plu_reg.dependencies(p0).contains(p2));
    QVERIFY(plu_reg.dependencies(p1).contains(p3));
    QVERIFY(plu_reg.dependencies(p2).contains(p3));

    QCOMPARE(plu_reg.dependees(p0).size(), 0);
    QCOMPARE(plu_reg.dependees(p1).size(), 1);
    QCOMPARE(plu_reg.dependees(p2).size(), 1);
    QCOMPARE(plu_reg.dependees(p3).size(), 2);
    QVERIFY(plu_reg.dependees(p1).contains(p0));
    QVERIFY(plu_reg.dependees(p2).contains(p0));
    QVERIFY(plu_reg.dependees(p3).contains(p1));
    QVERIFY(plu_reg.dependees(p3).contains(p2));

    QCOMPARE(plu_reg.dependencyClosure({p0}).size(), 4);
    QCOMPARE(plu_reg.dependencyClosure({p1}).size(), 2);
    QCOMPARE(plu_reg.dependencyClosure({p2}).size(), 2);
    QCOMPARE(plu_reg.dependencyClosure({p3}).size(), 1);
    QCOMPARE(plu_reg.dependencyClosure({p1,p2}).size(), 3);

    QCOMPARE(plu_reg.dependeeClosure({p0}).size(), 1);
    QCOMPARE(plu_reg.dependeeClosure({p1}).size(), 2);
    QCOMPARE(plu_reg.dependeeClosure({p2}).size(), 2);
    QCOMPARE(plu_reg.dependeeClosure({p3}).size(), 4);
    QCOMPARE(plu_reg.dependeeClosure({p1,p2}).size(), 3);

    QCOMPARE(p0->enabled, false);
    QCOMPARE(p1->enabled, false);
    QCOMPARE(p2->enabled, false);
    QCOMPARE(p3->enabled, false);
    QCOMPARE(p0->state, Unloaded);
    QCOMPARE(p1->state, Unloaded);
    QCOMPARE(p2->state, Unloaded);
    QCOMPARE(p3->state, Unloaded);
    QVERIFY(!ext_reg.extensions().contains("testplugin0"));
    QVERIFY(!ext_reg.extensions().contains("testplugin1"));
    QVERIFY(!ext_reg.extensions().contains("testplugin2"));
    QVERIFY(!ext_reg.extensions().contains("testplugin3"));

    plu_reg.setEnabled("testplugin1", true);
    QTest::qWait(100);

    QCOMPARE(p0->enabled, false);
    QCOMPARE(p1->enabled, true);
    QCOMPARE(p2->enabled, false);
    QCOMPARE(p3->enabled, true);
    QCOMPARE(p0->state, Unloaded);
    QCOMPARE(p1->state, Loaded);
    QCOMPARE(p2->state, Unloaded);
    QCOMPARE(p3->state, Loaded);
    QVERIFY(!ext_reg.extensions().contains("testplugin0"));
    QVERIFY(ext_reg.extensions().contains("testplugin1"));
    QVERIFY(!ext_reg.extensions().contains("testplugin2"));
    QVERIFY(ext_reg.extensions().contains("testplugin3"));

    plu_reg.setEnabled("testplugin0", true);
    QTest::qWait(100);

    QCOMPARE(p0->enabled, true);
    QCOMPARE(p1->enabled, true);
    QCOMPARE(p2->enabled, true);
    QCOMPARE(p3->enabled, true);
    QCOMPARE(p0->state, Loaded);
    QCOMPARE(p1->state, Loaded);
    QCOMPARE(p2->state, Loaded);
    QCOMPARE(p3->state, Loaded);
    QVERIFY(ext_reg.extensions().contains("testplugin0"));
    QVERIFY(ext_reg.extensions().contains("testplugin1"));
    QVERIFY(ext_reg.extensions().contains("testplugin2"));
    QVERIFY(ext_reg.extensions().contains("testplugin3"));

    plu_reg.setEnabled("testplugin1", false);
    QTest::qWait(100);

    QCOMPARE(p0->enabled, false);
    QCOMPARE(p1->enabled, false);
    QCOMPARE(p2->enabled, true);
    QCOMPARE(p3->enabled, true);
    QCOMPARE(p0->state, Unloaded);
    QCOMPARE(p1->state, Unloaded);
    QCOMPARE(p2->state, Loaded);
    QCOMPARE(p3->state, Loaded);
    QVERIFY(!ext_reg.extensions().contains("testplugin0"));
    QVERIFY(!ext_reg.extensions().contains("testplugin1"));
    QVERIFY(ext_reg.extensions().contains("testplugin2"));
    QVERIFY(ext_reg.extensions().contains("testplugin3"));

    plu_reg.setEnabled("testplugin3", false);
    QTest::qWait(100);

    QCOMPARE(p0->enabled, false);
    QCOMPARE(p1->enabled, false);
    QCOMPARE(p2->enabled, false);
    QCOMPARE(p3->enabled, false);
    QCOMPARE(p0->state, Unloaded);
    QCOMPARE(p1->state, Unloaded);
    QCOMPARE(p2->state, Unloaded);
    QCOMPARE(p3->state, Unloaded);
    QVERIFY(!ext_reg.extensions().contains("testplugin0"));
    QVERIFY(!ext_reg.extensions().contains("testplugin1"));
    QVERIFY(!ext_reg.extensions().contains("testplugin2"));
    QVERIFY(!ext_reg.extensions().contains("testplugin3"));

    ext_reg.deregisterExtension(&provider);

    loader0->metadata_.plugin_dependencies = {"testplugin1"};  // invalid, 1 is invalid
    loader1->metadata_.plugin_dependencies = {"testplugin3"};  // invalid, 3 is invalid
    loader2->metadata_.plugin_dependencies = {"testplugin3"};  // invalid, circle
    loader3->metadata_.plugin_dependencies = {"testplugin2"};  // invalid, circle

    ext_reg.registerExtension(&provider);

    QCOMPARE(plu_reg.plugins().size(), 0);

    ext_reg.deregisterExtension(&provider);

    loader0->metadata_.plugin_dependencies = {};
    loader1->metadata_.plugin_dependencies = {"testplugin3"};  // invalid, 3 is invalid
    loader2->metadata_.plugin_dependencies = {"testplugin3"};  // invalid, circle
    loader3->metadata_.plugin_dependencies = {"testplugin2"};  // invalid, circle

    ext_reg.registerExtension(&provider);

    QCOMPARE(plu_reg.plugins().size(), 1);
    QVERIFY(plu_reg.plugins().contains("testplugin0"));
    plu_reg.setLoaded("testplugin0", true);
    ext_reg.deregisterExtension(&provider); // while the async loader is still pending
    QVERIFY(plu_reg.plugins().empty());
    QVERIFY(!loader0->instance());
}

void AlbertTests::bench_tokenizer()
{
    static const auto test_split_string =
        u"String_containing, can't 1,11 2.22 한글날 金沢 我爱你。"_s;

    QBENCHMARK { Q_UNUSED(preprocessQuery(test_split_string, {})); }
    QBENCHMARK { Q_UNUSED(preprocessQueryUntil2026(test_split_string, {})); }
    QBENCHMARK { Q_UNUSED(preprocessQueryLegacy(test_split_string)); }

    static const auto test_split_string1 =
        u"金沢金沢金沢金沢金沢金沢金沢金沢金沢金沢金沢金沢金沢金沢金沢金沢金沢金沢"_s;

    QBENCHMARK { Q_UNUSED(preprocessQuery(test_split_string1, {})); }
    QBENCHMARK { Q_UNUSED(preprocessQueryUntil2026(test_split_string1, {})); }
    QBENCHMARK { Q_UNUSED(preprocessQueryLegacy(test_split_string1)); }

    static const auto test_split_string2 =
        u"aaa bbb ccc aaa bbb ccc aaa bbb ccc"_s;

    QBENCHMARK { Q_UNUSED(preprocessQuery(test_split_string2, {})); }
    QBENCHMARK { Q_UNUSED(preprocessQueryUntil2026(test_split_string2, {})); }
    QBENCHMARK { Q_UNUSED(preprocessQueryLegacy(test_split_string2)); }
}

void AlbertTests::levenshtein_fast_levenshtein_threshold()
{
    Levenshtein l;

    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "0123456789", 0) == 0);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "0123456789", 1) == 0);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "0123456789", 2) == 0);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "0123456789", 3) == 0);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "0123456789", 4) == 0);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "0123456789", 5) == 0);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "0123456789", 6) == 0);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "0123456789", 7) == 0);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "0123456789", 8) == 0);

    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "-123456789", 0) == 1);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "-123456789", 1) == 1);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "-123456789", 2) == 1);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "-123456789", 3) == 1);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "-123456789", 4) == 1);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "-123456789", 5) == 1);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "-123456789", 6) == 1);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "-123456789", 7) == 1);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "-123456789", 8) == 1);

    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--23456789", 0) == 1);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--23456789", 1) == 2);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--23456789", 2) == 2);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--23456789", 3) == 2);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--23456789", 4) == 2);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--23456789", 5) == 2);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--23456789", 6) == 2);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--23456789", 7) == 2);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--23456789", 8) == 2);

    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--234-6789", 0) == 1);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--234-6789", 1) == 2);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--234-6789", 2) == 3);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--234-6789", 3) == 3);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--234-6789", 4) == 3);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--234-6789", 5) == 3);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--234-6789", 6) == 3);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--234-6789", 7) == 3);
    QVERIFY(l.computePrefixEditDistanceWithLimit("0123456789", "--234-6789", 8) == 3);
}

void AlbertTests::levenshtein_fuzzy_substitution()
{
    Levenshtein l;
    QVERIFY(l.computePrefixEditDistanceWithLimit("test", "_est____", 1) == 1);
    QVERIFY(l.computePrefixEditDistanceWithLimit("test", "__st____", 1) == 2);
    QVERIFY(l.computePrefixEditDistanceWithLimit("test", "_est____", 2) == 1);
    QVERIFY(l.computePrefixEditDistanceWithLimit("test", "__st____", 2) == 2);
    QVERIFY(l.computePrefixEditDistanceWithLimit("test", "___t____", 2) == 3);
}

void AlbertTests::levenshtein_fuzzy_deletion()
{
    Levenshtein l;
    QVERIFY(l.computePrefixEditDistanceWithLimit("test", "ttest____", 1) == 1);
    QVERIFY(l.computePrefixEditDistanceWithLimit("test", "tttest____", 1) == 2);
}

void AlbertTests::levenshtein_fuzzy_insertion()
{
    Levenshtein l;
    QVERIFY(l.computePrefixEditDistanceWithLimit("test", "est____", 1) == 1);
    QVERIFY(l.computePrefixEditDistanceWithLimit("test", "st____", 1) == 2);
}

void AlbertTests::levenshtein_shorter_prefix()
{
    Levenshtein l;
    QVERIFY(l.computePrefixEditDistanceWithLimit("abc", "abc", 1) == 0);
    QVERIFY(l.computePrefixEditDistanceWithLimit("abc", "ab", 1) == 1);
    QVERIFY(l.computePrefixEditDistanceWithLimit("abc", "a", 1) == 2);
    QVERIFY(l.computePrefixEditDistanceWithLimit("abc", "", 1) == 2);
}

void AlbertTests::match_config()
{
    // Case sensitivity
    QCOMPARE(preprocessQuery("A", {.ignore_case=true}), QStringList({"a"}));
    QCOMPARE(preprocessQuery("A", {.ignore_case=false}), QStringList({"A"}));

    // Word order
    QCOMPARE(preprocessQuery("b a", {.ignore_word_order=true}), QStringList({"a", "b"}));
    QCOMPARE(preprocessQuery("b a", {.ignore_word_order=false}), QStringList({"b", "a"}));

    // Normalization
    QCOMPARE(preprocessQuery("àáâãāa̅ăȧäåa̋ǎa̍a̎ȁa̐ȃa̒a̓a̔a̕a̖a̗a̘a̙a̚a̛a̜a̝a̞a̟a̠a̡a̢ạa̤ḁ"
                             "a̦a̧ąa̩a̪a̫a̬a̭a̮a̯a̰a̱a̲a̳a̴a̵a̶a̷a̸a̹a̺a̻a̼a̽a̾a̿àáa͂a̓ä́aͅa͆a͇a͈a͉a͊"
                             "a͋a͌a͍a͎a͏a͐a͑a͒a͓a͔a͕a͖a͗a͘a͙a͚a͛a͜a͝a͞a͟a͠a͡a͢aͣaͤaͥaͦaͧaͨaͩaͪaͫaͬaͭaͮaͯ", {}),
             QStringList({"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
                          "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
                          "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}));

    // ICU Break Tokenization

    // Korean should not be split
    QCOMPARE(preprocessQuery("한글날").size(), 1);

    // Japanese should be split by grapheme
    QCOMPARE(preprocessQuery("金沢").size(), 2);

    // Chinese should be split by grapheme
    QCOMPARE(preprocessQuery("我爱你。").size(), 4);

    QCOMPARE(preprocessQuery("a!b").size(), 3);

    QCOMPARE(preprocessQuery("22.04").size(), 1);

    QCOMPARE(preprocessQuery("_x").size(), 1);
    QCOMPARE(preprocessQuery("x_").size(), 1);
    QCOMPARE(preprocessQuery("_x_").size(), 1);
    QCOMPARE(preprocessQuery("x_x").size(), 2);
}

void AlbertTests::match_conversion()
{
    auto m = Match(-1);
    QCOMPARE((bool)m, false);
    QCOMPARE(m.isMatch(), false);
    QCOMPARE(m.isEmptyMatch(), false);
    QCOMPARE(m.isExactMatch(), false);

    m = Match(0);
    QCOMPARE((bool)m, true);
    QCOMPARE(m.isMatch(), true);
    QCOMPARE(m.isEmptyMatch(), true);
    QCOMPARE(m.isExactMatch(), false);

    m = Match(1);
    QCOMPARE((bool)m, true);
    QCOMPARE(m.isMatch(), true);
    QCOMPARE(m.isEmptyMatch(), false);
    QCOMPARE(m.isExactMatch(), true);
}

void AlbertTests::matcher_empty()
{
    Matcher m("");
    QCOMPARE(m.match("a").score(), .0);
    QCOMPARE(m.match("a b").score(), .0);
    QCOMPARE(m.match("a").isMatch(), true);
    QCOMPARE(m.match("a b").isMatch(), true);
    QCOMPARE(m.match("a").isEmptyMatch(), true);
    QCOMPARE(m.match("a b").isEmptyMatch(), true);
    QCOMPARE(m.match("a").isExactMatch(), false);
    QCOMPARE(m.match("a b").isExactMatch(), false);
}

void AlbertTests::matcher_single()
{
    Matcher m("a");
    QCOMPARE(m.match("a").score(), 1.0);
    QCOMPARE(m.match("a b").score(), 1.0 / 2);
    QCOMPARE(m.match("a").isMatch(), true);
    QCOMPARE(m.match("a b").isMatch(), true);
    QCOMPARE(m.match("a").isEmptyMatch(), false);
    QCOMPARE(m.match("a b").isEmptyMatch(), false);
    QCOMPARE(m.match("a").isExactMatch(), true);
    QCOMPARE(m.match("a b").isExactMatch(), false);
}

void AlbertTests::matcher_multiple()
{
    Matcher m("a b");
    QCOMPARE(m.match("a").isMatch(), false);
    QCOMPARE(m.match("b").isMatch(), false);
    QCOMPARE(m.match("a b").isMatch(), true);
    QCOMPARE(m.match("b a").isMatch(), true);
    QCOMPARE(m.match("a b c").isMatch(), true);
    QCOMPARE(m.match("a c b").isMatch(), true);
    QCOMPARE(m.match("b a c").isMatch(), true);
    QCOMPARE(m.match("c a b").isMatch(), true);
    QCOMPARE(m.match("b c a").isMatch(), true);
    QCOMPARE(m.match("c b a").isMatch(), true);
    QCOMPARE(m.match("a b c").score(), 2.0 / 3);
    QCOMPARE(m.match("a c b").score(), 2.0 / 3);
    QCOMPARE(m.match("b a c").score(), 2.0 / 3);
    QCOMPARE(m.match("c a b").score(), 2.0 / 3);
    QCOMPARE(m.match("b c a").score(), 2.0 / 3);
    QCOMPARE(m.match("c b a").score(), 2.0 / 3);
    QCOMPARE(m.match("a b").score(), 1.0);
    QCOMPARE(m.match("b a").score(), 1.0);
}

void AlbertTests::matcher_multiple_ordered()
{
    Matcher m("a b", {.ignore_word_order = false});
    QCOMPARE(m.match("a").isMatch(), false);
    QCOMPARE(m.match("b").isMatch(), false);
    QCOMPARE(m.match("a b").isMatch(), true);
    QCOMPARE(m.match("b a").isMatch(), false);
    QCOMPARE(m.match("a b c").isMatch(), true);
    QCOMPARE(m.match("a c b").isMatch(), true);
    QCOMPARE(m.match("b a c").isMatch(), false);
    QCOMPARE(m.match("c a b").isMatch(), true);
    QCOMPARE(m.match("b c a").isMatch(), false);
    QCOMPARE(m.match("c b a").isMatch(), false);
}

void AlbertTests::matcher_diacritics()
{
    Matcher m("é");
    QCOMPARE(m.match("e").isMatch(), true);
    QCOMPARE(m.match("é").isMatch(), true);
    Matcher m2("e");
    QCOMPARE(m2.match("e").isMatch(), true);
    QCOMPARE(m2.match("é").isMatch(), true);
}

void AlbertTests::matcher_fuzzy()
{
    QString abc{"abcdefghijklmnopqrstuvwxyz"};

    MatchConfig c{.fuzzy = true};

    QVERIFY(Matcher("abcd", c).match(abc));
    QVERIFY(Matcher("abcX", c).match(abc));
    QVERIFY(!Matcher("abXX", c).match(abc));
    QVERIFY(Matcher("abcdefgh", c).match(abc));
    QVERIFY(Matcher("abcdefgX", c).match(abc));
    QVERIFY(Matcher("abcdeXgX", c).match(abc));
    QVERIFY(!Matcher("abcXeXgX", c).match(abc));
}

void AlbertTests::matcher_case()
{
    auto m = Matcher("A", {.ignore_case = true});
    QVERIFY(m.match("A"));
    QVERIFY(m.match("a"));

    m = Matcher("A", {.ignore_case = false});
    QVERIFY(m.match("A"));
    QVERIFY(!m.match("a"));

    m = Matcher("a", {.ignore_case = true});
    QVERIFY(m.match("A"));
    QVERIFY(m.match("a"));

    m = Matcher("a", {.ignore_case = false});
    QVERIFY(!m.match("A"));
    QVERIFY(m.match("a"));
}

void AlbertTests::matcher_underscore()
{
    auto m = Matcher("x", {.ignore_underscore = false});
    QCOMPARE(m.match("_x" ), -1.);
    QCOMPARE(m.match("x_" ), 0.5);
    QCOMPARE(m.match("_x_"), -1.);
    QCOMPARE(m.match("x_y"), 1./3);

    m = Matcher("x", {.ignore_underscore = true});
    QCOMPARE(m.match("_x" ).score(), 1.0);
    QCOMPARE(m.match("x_" ).score(), 1.0);
    QCOMPARE(m.match("_x_").score(), 1.0);
    QCOMPARE(m.match("x_y").score(), 0.5);
}

void AlbertTests::matcher_score()
{
    auto m = Matcher("a");

    QCOMPARE(m.match("a").score(), 1./1.);
    QCOMPARE(m.match("a ab").score(), 1./3.);
    QCOMPARE(m.match("a ab abc").score(), 1./6.);

    // variadic
    QCOMPARE(m.match("a", "a ab", "a ab abc").score(), 1./1.);
    QCOMPARE(m.match("a ab", "a ab abc").score(), 1./3.);

    // range
    vector<QString> strings{"a", "a ab", "a ab abc"};
    QCOMPARE(m.match(strings).score(), 1./1.);

    m = Matcher("ab");

    QCOMPARE(m.match("a").score(), -1);
    QCOMPARE(m.match("a ab").score(), 2./3.);
    QCOMPARE(m.match("a ab abc").score(), 2./6.);

    m = Matcher("abcc", {.fuzzy = true});

    QCOMPARE(m.match("abXX").score(), -1);
    QCOMPARE(m.match("abcc").score(), 1.);
    QCOMPARE(m.match("abcd").score(), 3./4.);
}

static auto indexMatch(const QStringList &item_strings,
                       const QString &search_string,
                       const MatchConfig &config = {})
{
    ItemIndex index(config);

    vector<IndexItem> index_items;
    for (auto &string : item_strings)
        index_items.emplace_back(StandardItem::make(string, {}, {}, {}),
                                 string);

    index.setItems(::move(index_items));

    return index.search(search_string, [] { return true; });
};

void AlbertTests::index_empty()
{
    auto m = indexMatch({"a","A"}, "");
    QVERIFY(m.size() == 2);
    QVERIFY(m[0].score == 0.);
    QVERIFY(m[1].score == 0.);
}

static const QStringList abc_perm
{
    "a b c",
    "a c b",
    "b a c",
    "c ä b",
    "b c a",
    "c b ã"
};

void AlbertTests::index_multiple()
{
    QVERIFY(indexMatch(abc_perm, "a").size() == 6);
    QVERIFY(indexMatch(abc_perm, "a b").size() == 6);
    QVERIFY(indexMatch(abc_perm, "a b c").size() == 6);
}

void AlbertTests::index_multiple_ordered()
{
    QVERIFY(indexMatch(abc_perm, "a", {.ignore_word_order = false}).size() == 6);
    QVERIFY(indexMatch(abc_perm, "a b", {.ignore_word_order = false}).size() == 3);
    QVERIFY(indexMatch(abc_perm, "a b c", {.ignore_word_order = false}).size() == 1);
}

void AlbertTests::index_diacritics()
{
    QVERIFY(indexMatch(abc_perm, "a", {.ignore_diacritics = false}).size() == 4);
    QVERIFY(indexMatch(abc_perm, "a b", {.ignore_diacritics = false}).size() == 4);
    QVERIFY(indexMatch(abc_perm, "a b c", {.ignore_diacritics = false}).size() == 4);
    QVERIFY(indexMatch(abc_perm, "b", {.ignore_diacritics = false}).size() == 6);
}

void AlbertTests::index_fuzzy()
{
    QStringList abc{"abcdefghijklmnopqrstuvwxyz"};

    MatchConfig c{.fuzzy = true};

    QVERIFY(indexMatch(abc, "abcd", c).size() == 1);
    QVERIFY(indexMatch(abc, "abcX", c).size() == 1);
    QVERIFY(indexMatch(abc, "abXX", c).size() == 0);
    QVERIFY(indexMatch(abc, "abcdefgh", c).size() == 1);
    QVERIFY(indexMatch(abc, "abcdefgX", c).size() == 1);
    QVERIFY(indexMatch(abc, "abcdeXgX", c).size() == 1);
    QVERIFY(indexMatch(abc, "abcXeXgX", c).size() == 0);
}

void AlbertTests::index_case()
{
    auto m = indexMatch({"a","A"}, "a", {});
    QVERIFY(m.size() == 2);
    QVERIFY(m[0].score == 1.);
    QVERIFY(m[1].score == 1.);
    m = indexMatch({"a","A"}, "a", {.ignore_case = false});
    QVERIFY(m.size() == 1);
    QVERIFY(m[0].score == 1.);
}

void AlbertTests::index_underscore()
{
    QCOMPARE(indexMatch({"_x"}, "x", {.ignore_underscore=false}).size(), 0);
    QCOMPARE(indexMatch({"x_"}, "x", {.ignore_underscore=false})[0].score, .5);
    QCOMPARE(indexMatch({"_x_"}, "x", {.ignore_underscore=false}).size(), 0);
    QCOMPARE(indexMatch({"x_x"}, "x", {.ignore_underscore=false})[0].score, 1./3);

    QCOMPARE(indexMatch({"_x"},  "x", {.ignore_underscore=true})[0].score, 1.);
    QCOMPARE(indexMatch({"x_"},  "x", {.ignore_underscore=true})[0].score, 1.);
    QCOMPARE(indexMatch({"_x_"}, "x", {.ignore_underscore=true})[0].score, 1.);
    QCOMPARE(indexMatch({"x_x"}, "x", {.ignore_underscore=true})[0].score, .5);
}

void AlbertTests::index_score()
{
    auto m = indexMatch({"a","ab","abc"}, "a",  {.fuzzy = true});

    QVERIFY(m.size() == 3);
    sort(m.begin(), m.end(), [](auto &a, auto &b){ return a.item->id() < b.item->id(); });
    QCOMPARE(m[0].score, 1.0);
    QCOMPARE(m[1].score, 1.0/2.0);
    QCOMPARE(m[2].score, 1.0/3.0);

    m = indexMatch({"abcd","abcb"}, "abcc", {.fuzzy = true});

    QVERIFY(m.size() == 2);
    QCOMPARE(m[0].score, 3./4.);
    QCOMPARE(m[1].score, 3./4.);
}

void AlbertTests::input_history()
{
    // Create a temporary file
    QTemporaryFile t;
    QVERIFY(t.open());
    t.close();

    detail::InputHistory h(t.fileName());

    h.add("a");
    h.add("b");
    h.add("c");

    // Full iteration
    QCOMPARE(h.prev(), "");
    QCOMPARE(h.prev(), "");
    QCOMPARE(h.next(), "c");
    QCOMPARE(h.next(), "b");
    QCOMPARE(h.next(), "a");
    QCOMPARE(h.next(), "");
    QCOMPARE(h.next(), "");
    QCOMPARE(h.prev(), "b");
    QCOMPARE(h.prev(), "c");
    QCOMPARE(h.prev(), "");
    QCOMPARE(h.prev(), "");

    // Reset
    h.resetIterator();
    QCOMPARE(h.prev(), "");
    QCOMPARE(h.prev(), "");
    QCOMPARE(h.next(), "c");
    h.resetIterator();
    QCOMPARE(h.prev(), "");
    QCOMPARE(h.prev(), "");
    QCOMPARE(h.next(), "c");
    h.resetIterator();

    // Direction change
    QCOMPARE(h.prev(), "");
    QCOMPARE(h.next(), "c");
    QCOMPARE(h.next(), "b");
    QCOMPARE(h.prev(), "c");
    QCOMPARE(h.prev(), "");

    // Clear
    h.clear();
    QCOMPARE(h.prev(), "");
    QCOMPARE(h.prev(), "");
    QCOMPARE(h.next(), "");
    QCOMPARE(h.next(), "");

    h.add("abc");
    h.add("def");
    h.add("ghj");

    // search
    QCOMPARE(h.prev("hj"), "");
    QCOMPARE(h.prev("hj"), "");
    QCOMPARE(h.next("hj"), "ghj");
    QCOMPARE(h.next("hj"), "");
    QCOMPARE(h.prev("hj"), "ghj");
    QCOMPARE(h.prev("hj"), "");
    QCOMPARE(h.prev("hj"), "");


}

// // -------------------------------------------------------------------------------------------------

// static string gen_random(const int len) {
//     static const char alphanum[] =
//             "0123456789"
//             "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
//             "abcdefghijklmnopqrstuvwxyz";
//     string tmp_s;
//     tmp_s.reserve(len);

//     for (int i = 0; i < len; ++i) {
//         tmp_s += alphanum[rand() % (sizeof(alphanum) - 1)];
//     }

//     return tmp_s;
// }

// static void levenshtein_compare_benchmarks_and_check_results(const vector<QString> &strings, uint k)
// {
//     Levenshtein l;
//     vector<bool> results_old;
//     vector<bool> results_new;

//     results_old.reserve(strings.size());
//     auto start = system_clock::now();
//     auto i = strings.cbegin();
//     auto j = strings.crbegin();
//     for (; i != strings.cend(); ++i, ++j)
//         results_old.push_back(l.checkPrefixEditDistance_Legacy(*i, *j, k));
//     long duration_old = duration_cast<microseconds>(system_clock::now()-start).count();

//     results_new.reserve(strings.size());
//     start = system_clock::now();
//     i = strings.cbegin();
//     j = strings.crbegin();
//     for (; i != strings.cend(); ++i, ++j)
//         results_new.push_back(l.computePrefixEditDistanceWithLimit(*i, *j, k) <= k);
//     long duration_new = duration_cast<microseconds>(system_clock::now()-start).count();

//     cout << "Levensthein old: "
//          << setw(12)
//          << duration_old
//          << " µs. New: "
//          << setw(12)
//          << duration_new
//          << " µs. Improvement: "
//          << (double)duration_old/duration_new
//          << endl;

//     QVERIFY(results_old == results_new);
// }

// void AlbertTests::benchmark_comparison_vanilla_vs_fast_levenshtein()
// {
//     int test_count = 100000;

//     srand((unsigned)time(NULL) * getpid());

//     vector<QString> strings(test_count);
//     auto lens = {4,8,16,24};
//     auto divisor=4;
//     cout << "Randoms"<<endl;
//     for (int len : lens){
//         int k = floor(len/divisor);
//         cout << "len: "<< setw(2)<<len<<". k: "<<k<<" ";
//         for (auto &string : strings)
//             string = QString::fromStdString(gen_random(len));
//         levenshtein_compare_benchmarks_and_check_results(strings, k);
//     }

//     cout << "Equals"<<endl;
//     for (int len : lens) {
//         int k = floor(len/divisor);
//         cout << "len: "<< setw(2)<<len<<". k: "<<k<<" ";
//         for (auto &string : strings)
//             string = QString(len, 'a');
//         levenshtein_compare_benchmarks_and_check_results(strings, k);
//     }

//     cout << "Halfhalf equal random"<<endl;
//     for (int len : lens) {
//         int k = floor(len/divisor);
//         cout << "len: "<< setw(2)<<len<<". k: "<<k<<" ";
//         for (auto &string : strings)
//             string = QString("%1%2").arg(QString(len/2, 'a'), QString::fromStdString(gen_random(len/2)));
//         levenshtein_compare_benchmarks_and_check_results(strings, k);
//     }
// }


// // -------------------------------------------------------------------------------------------------

// template<typename S>
// static void benchmark_hash(const S &s)
// {
//     size_t h = 0;
//     auto hf = std::hash<S>();
//     QBENCHMARK {
//         for (int i = 0; i < 1'000'000; ++i)
//             h |= hf(s);
//     }
//     qDebug() << h;
// }

// QStringList strings = {
//     "0123456789",
//     "abcdefghijklmnopqrstuvwxyz",
//     "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZÜÖÄ,.-;:_+*#@<>)"
// };

// void AlbertTests::benchmark_hash_string()
// {
//     for (auto &s : strings)
//         benchmark_hash(s.toStdString());
// }

// void AlbertTests::benchmark_hash_string_view()
// {
//     for (auto &s : strings)
//         benchmark_hash(string_view(s.toStdString()));
// }

// void AlbertTests::benchmark_hash_u16string()
// {
//     for (auto &s : strings)
//         benchmark_hash(s.toStdU16String());
// }

// void AlbertTests::benchmark_hash_u16string_view()
// {
//     for (auto &s : strings)
//         benchmark_hash(u16string_view(s.toStdU16String()));
// }

// void AlbertTests::benchmark_hash_qstring()
// {
//     for (auto &s : strings)
//         benchmark_hash(s);
// }

// void AlbertTests::benchmark_hash_qstring_view()
// {
//     for (auto &s : strings)
//         benchmark_hash(QStringView(s));
// }


// // -------------------------------------------------------------------------------------------------

// static std::hash<std::string> s_hash;
// static std::hash<std::u8string> u8_hash;
// static std::hash<std::u16string> u16_hash;
// static std::hash<QString> q_hash;

// namespace std {
// template <>
// struct hash<std::pair<QString, QString>>
// {
//     // https://stackoverflow.com/questions/17016175/c-unordered-map-using-a-custom-class-type-as-the-key#comment39936543_17017281
//     inline size_t operator()(const std::pair<QString, QString>& k) const noexcept
//     { return (qHash(k.first) ^ (qHash(k.second) << 1)); }
// };

// template <>
// struct hash<std::pair<string, string>>
// {
//     // https://stackoverflow.com/questions/17016175/c-unordered-map-using-a-custom-class-type-as-the-key#comment39936543_17017281
//     inline size_t operator()(const std::pair<string, string>& k) const noexcept
//     { return (s_hash(k.first) ^ (s_hash(k.second)<< 1)); }
// };

// template <>
// struct hash<std::pair<u8string, u8string>>
// {
//     // https://stackoverflow.com/questions/17016175/c-unordered-map-using-a-custom-class-type-as-the-key#comment39936543_17017281
//     inline size_t operator()(const std::pair<u8string, u8string>& k) const noexcept
//     { return (u8_hash(k.first) ^ (u8_hash(k.second)<< 1)); }
// };

// template <>
// struct hash<std::pair<u16string, u16string>>
// {
//     // https://stackoverflow.com/questions/17016175/c-unordered-map-using-a-custom-class-type-as-the-key#comment39936543_17017281
//     inline size_t operator()(const std::pair<u16string, u16string>& k) const noexcept
//     { return (u16_hash(k.first) ^ (u16_hash(k.second)<< 1)); }
// };
// }

// template<typename S>
// static void benchmark_hash_pair(const S &s)
// {
//     auto p = make_pair(s, s);
//     auto h = std::hash<std::pair<S, S>>();
//     QBENCHMARK {
//         for (int i = 0; i < 1'000'000; ++i)
//             h(p);
//     }
// }


// void AlbertTests::benchmark_hash_pair_qstring()
// { benchmark_hash_pair(QString("abcdefghijklmnopqrstuvwxyz")); }

// void AlbertTests::benchmark_hash_pair_string()
// { benchmark_hash_pair(u8"abcdefghijklmnopqrstuvwxyz"s); }

// void AlbertTests::benchmark_hash_pair_u16string()
// { benchmark_hash_pair(u"abcdefghijklmnopqrstuvwxyz"s); }


// // -------------------------------------------------------------------------------------------------

// #include <iostream>
// #include <string>
// #include <vector>
// #include <random>
// #include "timeit.h"


// std::string generateRandomWord(size_t length) {
//     const std::string charset = "abcdefghijklmnopqrstuvwxyz";
//     std::string result;
//     std::default_random_engine generator(std::random_device{}());
//     std::uniform_int_distribution<size_t> distribution(0, charset.size() - 1);

//     for (size_t i = 0; i < length; ++i) {
//         result += charset[distribution(generator)];
//     }
//     return result;
// }


// double generateRandomDouble(double min, double max) {
//     std::default_random_engine generator(std::random_device{}());
//     std::uniform_real_distribution<double> distribution(min, max);
//     return distribution(generator);
// }

// template<
//     template<
//         typename ...
//         > typename C,
//     typename KD
//     >
// struct Benchmark
// {
//     const char * n;
//     C<pair<KD, KD>, double> c;

//     Benchmark(const char *name, vector<tuple<KD, KD, double>> &data)
//         : n(name)
//     {
//         for (const auto &[k1, k2, d] : data)
//             c.emplace(pair<KD,KD>{k1, k2}, d);
//     }

//     template<typename K>
//     auto & run(const char *name, vector<tuple<K, K>> &lookup_strings)
//     {
//         for (int i = 0; i < 5; ++i) {
//             TimeIt t(QString("%1 %2").arg(n, name));

//             if constexpr (std::is_same<KD, K>::value)
//                 for (const auto &[k1, k2] : lookup_strings)
//                     c.contains({k1, k2});

//             else if constexpr (is_same<KD, QString>::value && is_same<K, string>::value)
//                 for (const auto &[k1, k2] : lookup_strings)
//                     c.contains({QString::fromStdString(k1), QString::fromStdString(k2)});


//             else if constexpr (is_same<KD, string>::value && is_same<K, QString>::value)
//                 for (const auto &[k1, k2] : lookup_strings)
//                     c.contains({k1.toStdString(), k2.toStdString()});

//             else if constexpr (is_same<KD, QString>::value && is_same<K, string>::value)
//                 for (const auto &[k1, k2] : lookup_strings)
//                     c.contains({QString::fromStdString(k1), QString::fromStdString(k2)});


//             else if constexpr (is_same<KD, u16string>::value && is_same<K, QString>::value)
//             {
//                 u16string u1, u2;
//                 for (const auto &[k1, k2] : lookup_strings)
//                     c.contains({u16string(reinterpret_cast<const char16_t*>(k1.utf16()), k1.size()),
//                                 u16string(reinterpret_cast<const char16_t*>(k2.utf16()), k2.size())});
//             }

//             else if constexpr (is_same<KD, QString>::value && is_same<K, u16string>::value)
//                 for (const auto &[k1, k2] : lookup_strings)
//                     c.contains({QString::fromStdU16String(k1), QString::fromStdU16String(k2)});

//             else
//                 std::cout << "run_ is not available for this type.\n";
//         }
//         return *this;
//     }
// };


// void AlbertTests::benchmark_maps()
// {
//     vector<tuple<string, string, double>> cdata;
//     for (size_t i = 0; i < 10'000; ++i)
//         cdata.emplace_back(generateRandomWord(10), generateRandomWord(10), generateRandomDouble(0, 1));

//     vector<tuple<QString, QString, double>> qdata;
//     for (auto & [k1, k2, d] : cdata)
//         qdata.emplace_back(QString::fromStdString(k1), QString::fromStdString(k2), d);

//     vector<tuple<u16string, u16string, double>> u16data;
//     for (auto & [k1, k2, d] : qdata)
//         u16data.emplace_back(k1.toStdU16String(), k2.toStdU16String(), d);


//     vector<tuple<string, string>> clookup_strings;
//     for (size_t i = 0; i < 1'000'000; ++i)
//         clookup_strings.emplace_back(generateRandomWord(10), generateRandomWord(10));

//     vector<tuple<QString, QString>> qlookup_strings;
//     for (auto & [k1, k2] : clookup_strings)
//         qlookup_strings.emplace_back(QString::fromStdString(k1), QString::fromStdString(k2));



//     vector<tuple<u16string, u16string>> u16lookup_strings;
//     for (auto & [k1, k2] : qlookup_strings)
//         u16lookup_strings.emplace_back(k1.toStdU16String(), k2.toStdU16String());



//     Benchmark<QHash, QString>("QHash QString", qdata)
//         .run("QString", qlookup_strings)
//         .run("string", clookup_strings);

//     Benchmark<QHash, string>("QHash string", cdata)
//         .run("QString", qlookup_strings)
//         .run("string", clookup_strings);

//     Benchmark<unordered_map, QString>("unordered_map QString", qdata)
//         .run("QString", qlookup_strings)
//         .run("string", clookup_strings);

//     Benchmark<unordered_map, string>("unordered_map string", cdata)
//         .run("QString", qlookup_strings)
//         .run("string", clookup_strings);

//     Benchmark<QHash, u16string>("QHash u16string", u16data)
//         .run("QString", qlookup_strings)
//         .run("u16string", u16lookup_strings);

//     Benchmark<unordered_map, u16string>("unordered_map u16string", u16data)
//         .run("QString", qlookup_strings)
//         .run("u16string", u16lookup_strings);
// }


void AlbertTests::input_history_shrink()
{
    QTemporaryFile file;
    QVERIFY(file.open());
    detail::InputHistory history(file.fileName());
    history.add("one");
    history.add("two");
    history.add("three");
    QCOMPARE(history.next(), "three");
    QCOMPARE(history.next(), "two");
    QCOMPARE(history.next(), "one");
    history.setLimit(1);
    QCOMPARE(history.next(), "three");
    QVERIFY(history.next().isNull());
    history.setLimit(0);
    QVERIFY(history.next().isNull());
    QVERIFY(history.prev().isNull());
}

void AlbertTests::download_lifetime()
{
    QTemporaryDir dir;
    auto download = make_unique<Download>(QUrl("data:text/plain,test"), dir.filePath("download"));
    download->start();
    QVERIFY(download->isActive());
    download.reset();
    // A queued start must be discarded when its receiver is destroyed.
    QCoreApplication::sendPostedEvents();
    QVERIFY(!QFile::exists(dir.filePath("download")));
}

void AlbertTests::download_restart()
{
    QTemporaryDir dir;
    const auto path = dir.filePath("download");
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("original");
    file.close();
    Download download(QUrl("data:text/plain,replacement"), path);
    QSignalSpy finished(&download, &Download::finished);
    download.start();
    download.start();
    QTRY_COMPARE(finished.count(), 1);
    QVERIFY(!download.isActive());
    QVERIFY(!download.error().isEmpty());
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), "original");
    file.close();
    QVERIFY(file.remove());
    download.start();
    QTRY_COMPARE(finished.count(), 2);
    QVERIFY(download.error().isEmpty());
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), "replacement");
}

namespace {
class FailingGenerator : public GeneratorQueryHandler
{
public:
    QString id() const override { return "failure"; }
    QString name() const override { return "Failure"; }
    QString description() const override { return {}; }
    ItemGenerator items(QueryContext &) override
    {
        throw runtime_error("generator failed");
        co_return;
    }
};
class FailingAsyncGenerator : public AsyncGeneratorQueryHandler
{
public:
    QString id() const override { return "failure"; }
    QString name() const override { return "Failure"; }
    QString description() const override { return {}; }
    AsyncItemGenerator items(QueryContext &) override
    {
        throw runtime_error("async generator failed");
        co_return;
    }
};

class DelayedAsyncGenerator : public AsyncGeneratorQueryHandler
{
public:
    bool resumed = false;
    bool valid = true;
    QString id() const override { return "delayed"; }
    QString name() const override { return "Delayed"; }
    QString description() const override { return {}; }
    AsyncItemGenerator items(QueryContext &context) override
    {
        QTimer timer;
        timer.setSingleShot(true);
        timer.start(10);
        co_await qCoro(&timer).waitForTimeout();
        resumed = true;
        valid = context.isValid();
        co_return;
    }
};
}

void AlbertTests::generator_failure()
{
    FailingGenerator handler;
    detail::Query query({}, {}, handler, {}, {});
    QTRY_VERIFY(!query.execution().isActive());
    QVERIFY(!query.execution().canFetchMore());
    query.execution().fetchMore();
    QVERIFY(!query.execution().isActive());
}

void AlbertTests::async_generator_failure()
{
    FailingAsyncGenerator handler;
    detail::Query query({}, {}, handler, {}, {});
    QTRY_VERIFY(!query.execution().isActive());
    QVERIFY(!query.execution().canFetchMore());
    query.execution().fetchMore();
    QVERIFY(!query.execution().isActive());
}

void AlbertTests::async_generator_destruction()
{
    DelayedAsyncGenerator handler;
    auto query = make_unique<detail::Query>(UsageScoring{}, vector<QueryResult>{}, handler, "", "");
    QVERIFY(query->execution().isActive());
    query.reset();
    QVERIFY(handler.resumed);
    QVERIFY(!handler.valid);
}

void AlbertTests::background_cancellation()
{
    BackgroundExecutor<bool> executor;
    QSemaphore started, proceed;
    bool cancelled = false;
    bool finished = false;
    executor.parallel = [&](const atomic_bool &abort) {
        started.release();
        proceed.acquire();
        return abort.load();
    };
    executor.finish = [&] { cancelled = executor.takeResult(); finished = true; };
    executor.run();
    const bool did_start = started.tryAcquire(1, 5000);
    executor.stop();
    proceed.release();
    QVERIFY(did_start);
    QTRY_VERIFY(finished);
    QVERIFY(cancelled);
}

void AlbertTests::background_callback_destruction()
{
    auto executor = make_unique<BackgroundExecutor<int>>();
    executor->parallel = [](const atomic_bool &) { return 1; };
    executor->finish = [&] { executor.reset(); };
    executor->run();
    QTRY_VERIFY(!executor);
}

void AlbertTests::activation_lifetime()
{
    FailingGenerator handler;
    auto query = make_unique<detail::Query>(UsageScoring{}, vector<QueryResult>{}, handler, "", "");
    QTRY_VERIFY(!query->execution().isActive());
    weak_ptr<Item> weak_item;
    bool retained = false;
    auto item = StandardItem::make(u"item"_s, u"Item"_s, u""_s, {},
                                  {{"activate", "Activate", [&] {
                                        query.reset();
                                        retained = !weak_item.expired();
                                    }}});
    weak_item = item;
    query->matches().add(std::move(item));
    QVERIFY(query->matches().activate(0));
    QVERIFY(retained);
    QVERIFY(weak_item.expired());
}

void AlbertTests::levenshtein_large_threshold()
{
    Levenshtein distance;
    QCOMPARE(distance.computePrefixEditDistanceWithLimit("abc", "a", 3), 2u);
    QCOMPARE(distance.computePrefixEditDistanceWithLimit("abc", "", 3), 3u);
    QCOMPARE(distance.computePrefixEditDistanceWithLimit("", "a", 3), 0u);
    QCOMPARE(distance.computePrefixEditDistanceWithLimit(QString(300, 'a'), QString(300, 'b'), 300), 300u);
    for (const auto &prefix : {QString("a"), QString("ab"), QString("abc"), QString("baab")})
        for (const auto &value : {QString(), QString("a"), QString("b"), QString("abc"), QString("bbabb")})
            for (uint limit = 0; limit <= 5; ++limit)
                QCOMPARE(distance.computePrefixEditDistanceWithLimit(prefix, value, limit) <= limit,
                         Levenshtein::checkPrefixEditDistance_Legacy(prefix, value, limit));
}

namespace {
struct DynamicProbe : detail::DynamicItem
{
    QString id() const override { return "dynamic"; }
    QString text() const override { return "Dynamic"; }
    QString subtext() const override { return {}; }
    unique_ptr<Icon> icon() const override { return {}; }
};
struct CallbackObserver : Item::Observer
{
    function<void()> callback;
    void onItemChanged(const Item *) override { callback(); }
};
class YieldingAsyncGenerator : public AsyncGeneratorQueryHandler
{
public:
    QString id() const override { return "yielding"; }
    QString name() const override { return "Yielding"; }
    QString description() const override { return {}; }
    AsyncItemGenerator items(QueryContext &) override
    {
        QTimer timer;
        timer.setSingleShot(true);
        timer.start(10);
        co_await qCoro(&timer).waitForTimeout();
        vector<shared_ptr<Item>> batch{make_shared<DynamicProbe>()};
        co_yield batch;
    }
};
}

void AlbertTests::dynamic_item_observer_lifetime()
{
    auto item = make_unique<DynamicProbe>();
    CallbackObserver observers[2];
    int calls = 0;
    observers[0].callback = [&] { ++calls; item.reset(); };
    observers[1].callback = [&] { ++calls; };
    item->addObserver(&observers[0]);
    item->addObserver(&observers[1]);
    item->dataChanged();
    QCOMPARE(calls, 1);

    item = make_unique<DynamicProbe>();
    observers[0].callback = [&] {
        ++calls;
        item->removeObserver(&observers[0]);
        item->removeObserver(&observers[1]);
    };
    item->addObserver(&observers[0]);
    item->addObserver(&observers[1]);
    item->dataChanged();
    QCOMPARE(calls, 2);
}

void AlbertTests::dynamic_item_duplicate_observers()
{
    FailingGenerator handler;
    detail::Query query({}, {}, handler, {}, {});
    QTRY_VERIFY(!query.execution().isActive());
    auto item = make_shared<DynamicProbe>();
    query.matches().add(item);
    query.matches().add(item);
    QSignalSpy changed(&query.matches(), &QueryResults::resultChanged);
    query.matches().remove(0);
    item->dataChanged();
    QCOMPARE(changed.count(), 1);
    query.matches().reset();
    item->dataChanged();
    QCOMPARE(changed.count(), 1);
}

void AlbertTests::rate_limiter_callback_destruction()
{
    auto limiter = make_unique<detail::RateLimiter>();
    auto acquisition = limiter->acquire();
    connect(acquisition.get(), &detail::Acquire::granted, this, [&] { limiter.reset(); });
    QTRY_VERIFY(!limiter);
}

void AlbertTests::rate_limiter_reentrant_acquisition()
{
    detail::RateLimiter limiter;
    auto first = limiter.acquire();
    unique_ptr<detail::Acquire> second;
    QElapsedTimer elapsed;
    qint64 second_granted_at = -1;
    connect(first.get(), &detail::Acquire::granted, this, [&] {
        elapsed.start();
        limiter.limit(40ms);
        second = limiter.acquire();
        connect(second.get(), &detail::Acquire::granted, this, [&] {
            second_granted_at = elapsed.elapsed();
        });
    });
    QTRY_VERIFY(second_granted_at >= 0);
    QVERIFY(second_granted_at >= 35);
}

void AlbertTests::async_results_callback_destruction()
{
    YieldingAsyncGenerator handler;
    auto query = make_unique<detail::Query>(UsageScoring{}, vector<QueryResult>{}, handler, "", "");
    connect(&query->matches(), &QueryResults::resultsInserted, this, [&] { query.reset(); });
    QTRY_VERIFY(!query);
}

void AlbertTests::preview_item_lifetime()
{
    FailingGenerator handler;
    auto query = make_unique<detail::Query>(UsageScoring{}, vector<QueryResult>{}, handler, "", "");
    QTRY_VERIFY(!query->execution().isActive());
    weak_ptr<Item> weak_item;
    bool retained = false;
    Action action{u"preview"_s, u"Preview"_s, [] {}, false, [&]() -> QWidget * {
        query.reset();
        retained = !weak_item.expired();
        return nullptr;
    }};
    auto item = StandardItem::make(u"item"_s, u"Item"_s, u""_s, {}, vector<Action>{action});
    weak_item = item;
    query->matches().add(std::move(item));
    QVERIFY(!query->matches().preview(0, 0));
    QVERIFY(retained);
    QVERIFY(weak_item.expired());
}

void AlbertTests::rate_limiter_coroutine_cooldown()
{
    detail::RateLimiter limiter;
    QElapsedTimer elapsed;
    elapsed.start();
    vector<qint64> granted;
    auto waiter = [&]() -> QCoro::Task<> {
        co_await limiter.acquire();
        granted.push_back(elapsed.elapsed());
        limiter.limit(40ms);
    };
    auto first = waiter();
    auto second = waiter();
    QTRY_COMPARE(granted.size(), 2u);
    QVERIFY(granted[1] - granted[0] >= 35);
}

void AlbertTests::session_destruction_reentrant_input()
{
    class TestFrontend : public detail::Frontend
    {
    public:
        int assigned = 0;
        bool isVisible() const override { return true; }
        void setVisible(bool) override {}
        QString input() const override { return "yielding "; }
        void setInput(const QString &text) override { emit inputChanged(text); }
        unsigned long long winId() const override { return 0; }
        QWidget *createFrontendConfigWidget() override { return nullptr; }
        void setQuery(detail::Query *query) override { if (query) ++assigned; }
    } frontend;
    QTemporaryDir dir;
    const auto previous_path = MockApp::here;
    MockApp::here = dir.path().toStdString();
    ExtensionRegistry registry;
    QueryEngine engine(registry);
    YieldingAsyncGenerator handler;
    registry.registerExtension(&handler);
    auto session = make_unique<Session>(engine, frontend);
    QCoreApplication::processEvents();
    QCOMPARE(frontend.assigned, 1);
    QTimer::singleShot(0, &frontend, [&] { frontend.setInput("yielding again"); });
    session.reset();
    QCOMPARE(frontend.assigned, 1);
    registry.deregisterExtension(&handler);
    MockApp::here = previous_path;
}

namespace {
class SessionFrontend : public detail::Frontend
{
public:
    QString text;
    detail::Query *current = nullptr;
    int assigned = 0;
    bool isVisible() const override { return true; }
    void setVisible(bool) override {}
    QString input() const override { return text; }
    void setInput(const QString &value) override { text = value; emit inputChanged(text); }
    unsigned long long winId() const override { return 0; }
    QWidget *createFrontendConfigWidget() override { return nullptr; }
    void setQuery(detail::Query *query) override { current = query; if (query) ++assigned; }
};

class SlowSessionHandler : public GlobalQueryHandler
{
public:
    QSemaphore started, release;
    QString id() const override { return "slow_session"; }
    QString name() const override { return "Slow session"; }
    QString description() const override { return {}; }
    vector<RankItem> rankItems(QueryContext &) override
    {
        started.release();
        release.tryAcquire(1, 2000);  // Bound failures so a regression cannot hang the suite.
        return {};
    }
};
}

void AlbertTests::session_deferred_start()
{
    ExtensionRegistry registry;
    QueryEngine engine(registry);
    SessionFrontend frontend;
    {
        Session session(engine, frontend);
        QCOMPARE(frontend.assigned, 0);
        session.stop();
        QCoreApplication::processEvents();
        QCOMPARE(frontend.assigned, 0);
    }
    Session session(engine, frontend);
    frontend.setInput("first");
    frontend.setInput("latest");
    QCOMPARE(frontend.assigned, 0);
    QTRY_COMPARE(frontend.assigned, 1);
    QCOMPARE(frontend.current->query(), "latest");
}

void AlbertTests::session_stop_without_waiting_data()
{
    QTest::addColumn<QString>("input");
    QTest::newRow("global worker") << "search";
    QTest::newRow("generator worker") << "slow_session search";
}

void AlbertTests::session_stop_without_waiting()
{
    QFETCH(QString, input);
    ExtensionRegistry registry;
    QueryEngine engine(registry);
    SlowSessionHandler handler;
    registry.registerExtension(&handler);
    SessionFrontend frontend;
    frontend.text = input;
    auto old_session = make_unique<Session>(engine, frontend);
    QTRY_VERIFY(handler.started.available() > 0);
    QSignalSpy finished(old_session.get(), &Session::finished);
    QElapsedTimer elapsed;
    elapsed.start();
    old_session->stop();
    QVERIFY(elapsed.elapsed() < 200);
    QVERIFY(old_session->isActive());
    QVERIFY(!frontend.current);
    QCOMPARE(finished.count(), 0);

    // Reopening must not wait for the previous producer or be cleared by its cleanup.
    frontend.text.clear();
    auto new_session = make_unique<Session>(engine, frontend);
    QTRY_COMPARE(frontend.assigned, 2);
    auto *current = frontend.current;
    QVERIFY(current);
    handler.release.release();
    QTRY_COMPARE(finished.count(), 1);
    QVERIFY(!old_session->isActive());
    old_session.reset();
    QCOMPARE(frontend.current, current);
    new_session.reset();
    registry.deregisterExtension(&handler);
}

void AlbertTests::async_activation_callback_destruction()
{
    YieldingAsyncGenerator handler;
    auto query = make_unique<detail::Query>(UsageScoring{}, vector<QueryResult>{}, handler, "", "");
    QTRY_VERIFY(!query->execution().isActive());
    connect(&query->execution(), &QueryExecution::activeChanged, this, [&](bool active) {
        if (active)
            query.reset();
    });
    query->execution().fetchMore();
    QVERIFY(!query);
}

void AlbertTests::results_mutation_callback_destruction()
{
    FailingGenerator handler;
    for (int operation = 0; operation < 5; ++operation)
    {
        auto query = make_unique<detail::Query>(UsageScoring{}, vector<QueryResult>{}, handler, "", "");
        QTRY_VERIFY(!query->execution().isActive());
        auto &results = query->matches();
        auto item = make_shared<DynamicProbe>();
        results.add(item);
        results.remove(0, 0);
        QCOMPARE(results.count(), 1u);
        QVERIFY_EXCEPTION_THROWN(results.remove(1), out_of_range);
        QVERIFY_EXCEPTION_THROWN(results.remove(0, numeric_limits<uint>::max()), out_of_range);
        auto destroy = [&] { query.reset(); };
        if (operation < 3)
        {
            connect(&results, &QueryResults::resultsAboutToBeInserted, this, destroy);
            if (operation == 0)
                results.add(item);
            else if (operation == 1)
                results.add(vector<shared_ptr<Item>>{item});
            else
                results.add(vector<QueryResult>{{&handler, item}});
        }
        else if (operation == 3)
        {
            connect(&results, &QueryResults::resultsAboutToBeRemoved, this, destroy);
            results.remove(0);
        }
        else
        {
            connect(&results, &QueryResults::resultsAboutToBeReset, this, destroy);
            results.reset();
        }
        QVERIFY(!query);
    }
}

void AlbertTests::index_scale()
{
    for (bool fuzzy : {false, true}) {
        ItemIndex index({.fuzzy = fuzzy});
        vector<IndexItem> items;
        for (int i = 0; i < 100000; ++i) {
            auto name = QString("project%1 file%2.txt").arg(i / 100).arg(i % 100, 3, 10, QChar('0'));
            items.emplace_back(StandardItem::make(QString::number(i), {}, {}, {}), name);
        }
        QElapsedTimer timer;
        timer.start();
        index.setItems(std::move(items));
        qInfo() << "100,000 items: filename build fuzzy=" << fuzzy << timer.elapsed() << "ms";
        timer.restart();
        for (int i = 0; i < 100; ++i)
            QVERIFY(!index.search("project42 file042", [] { return true; }).empty());
        qInfo() << "100 filename queries fuzzy=" << fuzzy << timer.elapsed() << "ms";
    }
}

void AlbertTests::index_cancellation()
{
    for (bool fuzzy : {false, true}) {
        ItemIndex index({.fuzzy = fuzzy});
        vector<IndexItem> items;
        for (int i = 0; i < 10000; ++i)
            items.emplace_back(StandardItem::make(QString::number(i), {}, {}, {}),
                               QString("project%1 readme.txt").arg(i));
        index.setItems(std::move(items));
        for (const auto &query : {"", "project", "projet", "project readme"}) {
            QVERIFY(index.search(query, [] { return false; }).empty());
            int checks = 0;
            QVERIFY(index.search(query, [&] { return ++checks < 10; }).empty());
            QVERIFY(checks >= 1);
        }
    }
}

void AlbertTests::index_snapshot_retirement()
{
    struct Handler : IndexQueryHandler {
        QString id() const override { return "snapshot-test"; }
        QString name() const override { return "Snapshot test"; }
        QString description() const override { return {}; }
        void updateIndexItems() override {}
    } handler;
    struct Context : QueryContext {
        const QueryHandler &handler_;
        UsageScoring scoring{false, 0, {}};
        explicit Context(const QueryHandler &h) : handler_(h) {}
        bool isValid() const override { return true; }
        const QueryHandler &handler() const override { return handler_; }
        QString trigger() const override { return {}; }
        QString query() const override { return {}; }
        const UsageScoring &usageScoring() const override { return scoring; }
    } context(handler);
    handler.setFuzzyMatching(false);
    bool retired = false;
    bool saw_replacement = false;
    shared_ptr<Item> old(new StandardItem(QString("old"), {}, {}, {}), [&](Item *item) {
        // Item destruction is allowed to reenter search. Neither index publication nor
        // retirement may hold the handler's mutex while running this callback.
        const auto results = handler.rankItems(context);
        saw_replacement = results.size() == 1 && results.front().item->id() == "new";
        retired = true;
        delete item;
    });
    vector<IndexItem> initial;
    initial.emplace_back(std::move(old), "old");
    handler.setIndexItems(std::move(initial));
    vector<IndexItem> replacement;
    replacement.emplace_back(StandardItem::make(QString("new"), {}, {}, {}), "new");
    handler.setIndexItems(std::move(replacement));
    QVERIFY(retired);
    QVERIFY(saw_replacement);
}
