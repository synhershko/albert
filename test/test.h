// Copyright (c) 2024 Manuel Schneider

#include <QCoreApplication>
#include <QTest>

class AlbertTests : public QObject
{
    Q_OBJECT

private slots:

    void initTestCase();

    void topological_sort_linear();
    void topological_sort_diamond();
    void topological_sort_cycle();
    void topological_sort_not_existing_node();

    void plugin_registry();

    void bench_tokenizer();

    void levenshtein_fast_levenshtein_threshold();
    void levenshtein_fuzzy_substitution();
    void levenshtein_fuzzy_deletion();
    void levenshtein_fuzzy_insertion();
    void levenshtein_shorter_prefix();

    void match_config();
    void match_conversion();
    void calculator_result_priority();
    void ai_results_last();
    void query_input_whitespace_data();
    void query_input_whitespace();
    void query_input_per_processor();

    void matcher_empty();
    void matcher_single();
    void matcher_multiple();
    void matcher_multiple_ordered();
    void matcher_diacritics();
    void matcher_fuzzy();
    void matcher_case();
    void matcher_score();
    void matcher_underscore();


    void index_scale();
    void index_cancellation();
    void index_snapshot_retirement();
    void index_empty();
    void index_multiple();
    void index_multiple_ordered();
    void index_diacritics();
    void index_fuzzy();
    void index_case();
    void index_score();
    void index_underscore();

    void input_history();
    void input_history_shrink();
    void download_lifetime();
    void download_restart();
    void generator_failure();
    void async_generator_failure();
    void async_generator_destruction();
    void background_cancellation();
    void background_callback_destruction();
    void activation_lifetime();
    void levenshtein_large_threshold();
    void dynamic_item_observer_lifetime();
    void dynamic_item_duplicate_observers();
    void rate_limiter_callback_destruction();
    void rate_limiter_reentrant_acquisition();
    void async_results_callback_destruction();
    void preview_item_lifetime();
    void rate_limiter_coroutine_cooldown();
    void session_destruction_reentrant_input();
    void session_deferred_start();
    void session_stop_without_waiting_data();
    void session_stop_without_waiting();
    void async_activation_callback_destruction();
    void results_mutation_callback_destruction();

    // void benchmark_comparison_vanilla_vs_fast_levenshtein();

    // void benchmark_hash_qstring();
    // void benchmark_hash_qstring_view();
    // void benchmark_hash_string();
    // void benchmark_hash_string_view();
    // void benchmark_hash_u16string();
    // void benchmark_hash_u16string_view();

    // void benchmark_hash_pair_qstring();
    // void benchmark_hash_pair_string();
    // void benchmark_hash_pair_u16string();

    // void benchmark_maps();

};
