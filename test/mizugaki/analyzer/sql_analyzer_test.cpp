#include <mizugaki/analyzer/sql_analyzer.h>

#include <gtest/gtest.h>

#include <takatori/type/primitive.h>
#include <takatori/type/table.h>

#include <takatori/relation/emit.h>
#include <takatori/relation/scan.h>

#include <yugawara/binding/extract.h>

#include <mizugaki/ast/scalar/value_constructor.h>

#include <mizugaki/ast/table/apply.h>
#include <mizugaki/ast/table/subquery.h>
#include <mizugaki/ast/table/table_reference.h>

#include <mizugaki/ast/query/binary_expression.h>
#include <mizugaki/ast/query/query.h>
#include <mizugaki/ast/query/table_reference.h>
#include <mizugaki/ast/query/table_value_constructor.h>
#include <mizugaki/ast/query/select_asterisk.h>
#include <mizugaki/ast/query/select_column.h>
#include <mizugaki/ast/query/with_expression.h>

#include <mizugaki/ast/statement/insert_statement.h>
#include <mizugaki/ast/statement/select_statement.h>

#include "details/test_parent.h"

namespace mizugaki::analyzer {

using namespace testing;

class sql_analyzer_test : public details::test_parent {
protected:
    /**
     * @brief validates the total number of columns of the query expressions.
     * @param query the target query
     * @param size the expected number of columns
     */
    void validate_column_count(ast::query::expression const& query, std::size_t size) {
        ast::statement::select_statement stmt { ::takatori::util::clone_unique(query) };
        sql_analyzer analyzer;

        options_.max_total_column_count() = size;
        EXPECT_TRUE(analyzer(options_, stmt));

        // NOTE: 0 does not mean unlimited
        for (std::size_t limit : { size - 1, std::size_t { 0 } }) {
            options_.max_total_column_count() = limit;
            auto result = analyzer(options_, stmt);
            ASSERT_FALSE(result);
            auto errors = result.release<sql_analyzer_result_kind::diagnostics>();
            ASSERT_EQ(errors.size(), 1);
            EXPECT_EQ(errors[0].code(), sql_analyzer_code::exceed_query_size_limit);
        }
    }

    /// @brief `SELECT * FROM <name>`
    static ast::query::query select_all(std::string name) {
        return {
                { ast::query::select_asterisk {} },
                { ast::table::table_reference { id(std::move(name)) } },
        };
    }
};

TEST_F(sql_analyzer_test, insert_charcter_into_int_column) {
    install_table("t");
    sql_analyzer analyzer;
    auto result = analyzer(
            options_,
            ast::statement::insert_statement {
                    id("t"),
                    {
                            id("k"),
                    },
                    ast::query::table_value_constructor {
                            ast::scalar::value_constructor {
                                    literal(string("'p'"))
                            },
                    },
            }
    );
    ASSERT_TRUE(result) << diagnostics();
}

TEST_F(sql_analyzer_test, table_subquery_self_join) {
    install_table("t1");
    install_table("t2");

    sql_analyzer analyzer;
    auto result = analyzer(
            options_,
            // SELECT * FROM (SELECT * FROM t1, t1) t1, (SELECT * FROM t2) t2;
            ast::statement::select_statement {
                    ast::query::query {
                            {
                                    ast::query::select_asterisk {},
                            },
                            {
                                    ast::table::subquery {
                                            ast::query::query {
                                                    {
                                                            ast::query::select_asterisk {},
                                                    },
                                                    {
                                                            ast::table::table_reference { id("t1") },
                                                            ast::table::table_reference { id("t1") },
                                                    },
                                            },
                                            id("t1")
                                    },
                                    ast::table::subquery {
                                            ast::query::query {
                                                    {
                                                            ast::query::select_asterisk {},
                                                    },
                                                    {
                                                            ast::table::table_reference { id("t2") },
                                                    },
                                            },
                                            id("t2")
                                    },
                            },
                    }
            }
    );
    ASSERT_TRUE(result) << diagnostics();
    auto graph = result.release<sql_analyzer_result_kind::execution_plan>();

    auto&& emit = *find_last<trelation::emit>(*graph);
    ASSERT_EQ(emit.columns().size(), 12);
}

TEST_F(sql_analyzer_test, table_subquery_self_join_2) {
    install_table("t1");
    install_table("t2");

    sql_analyzer analyzer;
    auto result = analyzer(
            options_,
            // SELECT t1.*, t1.* FROM (SELECT * FROM t1, t1) t1, (SELECT * FROM t2) t2;
            ast::statement::select_statement {
                    ast::query::query {
                            {
                                    ast::query::select_asterisk { vref(id("t1")) },
                                    ast::query::select_asterisk { vref(id("t1")) },
                            },
                            {
                                    ast::table::subquery {
                                            ast::query::query {
                                                    {
                                                            ast::query::select_asterisk {},
                                                    },
                                                    {
                                                            ast::table::table_reference { id("t1") },
                                                            ast::table::table_reference { id("t1") },
                                                    },
                                            },
                                            id("t1")
                                    },
                                    ast::table::subquery {
                                            ast::query::query {
                                                    {
                                                            ast::query::select_asterisk {},
                                                    },
                                                    {
                                                            ast::table::table_reference { id("t2") },
                                                    },
                                            },
                                            id("t2")
                                    },
                            },
                    }
            }
    );
    ASSERT_TRUE(result) << diagnostics();
    auto graph = result.release<sql_analyzer_result_kind::execution_plan>();

    auto&& emit = *find_last<trelation::emit>(*graph);
    ASSERT_EQ(emit.columns().size(), 16);
}

TEST_F(sql_analyzer_test, table_subquery_self_join_3) {
    install_table("t1");
    sql_analyzer analyzer;
    auto result = analyzer(
            options_,
            // SELECT * FROM (SELECT *, * FROM t1, t1) t
            ast::statement::select_statement {
                    ast::query::query {
                            {
                                    ast::query::select_asterisk {},
                            },
                            {
                                    ast::table::subquery {
                                            ast::query::query {
                                                    {
                                                            ast::query::select_asterisk {},
                                                            ast::query::select_asterisk {},
                                                    },
                                                    {
                                                            ast::table::table_reference { id("t1") },
                                                            ast::table::table_reference { id("t1") },
                                                    },
                                            },
                                            id("t")
                                    },
                            },
                    }
            }
    );
    ASSERT_TRUE(result) << diagnostics();
    auto graph = result.release<sql_analyzer_result_kind::execution_plan>();

    auto&& emit = *find_last<trelation::emit>(*graph);
    ASSERT_EQ(emit.columns().size(), 16);
}

TEST_F(sql_analyzer_test, apply_walkthrough) {
    /*
     * -- t: table(k:int4, v:varchar, ...)
     * -- f: (int8) -> table(c0:int4, c1:varchar)
     * SELECT *
     * FROM t
     * APPLY f(t.k) x
     */
    auto table = install_table("t");
    auto function = functions_->add({
            ::yugawara::function::declaration::minimum_builtin_function_id + 1,
            "f",
            ttype::table {
                {
                    { "c0", ttype::int4 {} },
                    { "c1", ttype::character { ttype::varying, {} } },
                },
            },
            {
                ttype::int8 {},
            },
            { ::yugawara::function::function_feature::table_valued_function },
    });
    sql_analyzer analyzer;
    auto result = analyzer(
            options_,
            // SELECT * FROM t1 APPLY f(t1.k) x;
            ast::statement::select_statement {
                ast::query::query {
                        {
                                ast::query::select_asterisk {},
                        },
                        {
                                ast::table::apply {
                                        ast::table::table_reference {
                                            id("t"),
                                        },
                                        id("f"),
                                        {
                                                vref(id("t", "k")),
                                        },
                                        {
                                                id("x"),
                                        },
                                },
                        },
                },
            }
    );
    ASSERT_TRUE(result) << diagnostics();
    auto graph = result.release<sql_analyzer_result_kind::execution_plan>();

    auto&& emit = *find_last<trelation::emit>(*graph);
    ASSERT_EQ(emit.columns().size(), 6); // t.k, t.v, t.w, t.x, x.c0, x.c1
}

TEST_F(sql_analyzer_test, select_external_catalog) {
    auto rss = std::make_shared<::yugawara::storage::configurable_provider>();
    auto rs = std::make_shared<::yugawara::schema::configurable_provider>();
    rs->add({ "public", {}, rss, });
    auto table = install_table("t", rss);
    options_.external_catalogs().emplace_back(std::make_shared<::yugawara::schema::catalog>("remote", std::nullopt, rs));

    sql_analyzer analyzer;
    auto result = analyzer(
            options_,
            // SELECT remote.public.t.k FROM remote.public.t;
            ast::statement::select_statement {
                    ast::query::query {
                            {
                                    ast::query::select_column { vref(id("remote", "public", "t", "k")) },
                            },
                            {
                                    ast::table::table_reference { id("remote", "public", "t") },
                            },
                    }
            }
    );
    ASSERT_TRUE(result) << diagnostics();
    auto graph = result.release<sql_analyzer_result_kind::execution_plan>();

    auto&& scan = *find_first<trelation::scan>(*graph);
    // the declarations in the external catalog must be used as is
    EXPECT_EQ(
            std::addressof(::yugawara::binding::extract<::yugawara::storage::index>(scan.source()).table()),
            table.get());

    auto&& emit = *find_last<trelation::emit>(*graph);
    ASSERT_EQ(emit.columns().size(), 1);
}

TEST_F(sql_analyzer_test, max_total_column_count_default) {
    // must be enabled by default
    EXPECT_EQ(options_.max_total_column_count(), sql_analyzer_options::default_max_total_column_count);
}

TEST_F(sql_analyzer_test, max_total_column_count_table) {
    install_table("t"); // 4 columns
    // TABLE t
    validate_column_count(ast::query::table_reference { id("t") }, 4);
    // SELECT * FROM t
    validate_column_count(select_all("t"), 4 + 4);
}

TEST_F(sql_analyzer_test, max_total_column_count_select) {
    install_table("t"); // 4 columns
    // SELECT k, *, t.* FROM t
    validate_column_count(
            ast::query::query {
                    {
                            ast::query::select_column { vref(id("k")) },
                            ast::query::select_asterisk {},
                            ast::query::select_asterisk { vref(id("t")) },
                    },
                    { ast::table::table_reference { id("t") } },
            },
            4 + (1 + 4 + 4));
}

TEST_F(sql_analyzer_test, max_total_column_count_values) {
    // VALUES (1, 2, 3), (4, 5, 6)
    validate_column_count(
            ast::query::table_value_constructor {
                    ast::scalar::value_constructor { literal(number("1")), literal(number("2")), literal(number("3")) },
                    ast::scalar::value_constructor { literal(number("4")), literal(number("5")), literal(number("6")) },
            },
            3);
}

TEST_F(sql_analyzer_test, max_total_column_count_binary) {
    install_table("t"); // 4 columns
    // TABLE t <op> SELECT * FROM t
    for (auto op : {
            ast::query::binary_operator::union_,
            ast::query::binary_operator::except,
            ast::query::binary_operator::intersect,
    }) {
        validate_column_count(
                ast::query::binary_expression {
                        ast::query::table_reference { id("t") },
                        op,
                        ast::query::set_quantifier::all,
                        select_all("t"),
                },
                4 + (4 + 4) + 4);
    }
}

TEST_F(sql_analyzer_test, max_total_column_count_with) {
    // WITH q AS (VALUES (1, 2, 3)) TABLE q UNION ALL TABLE q
    validate_column_count(
            ast::query::with_expression {
                    {
                            ast::query::with_element {
                                    id("q"),
                                    {},
                                    ast::query::table_value_constructor {
                                            ast::scalar::value_constructor {
                                                    literal(number("1")),
                                                    literal(number("2")),
                                                    literal(number("3")),
                                            },
                                    },
                            },
                    },
                    ast::query::binary_expression {
                            ast::query::table_reference { id("q") },
                            ast::query::binary_operator::union_,
                            ast::query::set_quantifier::all,
                            ast::query::table_reference { id("q") },
                    },
            },
            3 + (3 + 3) + 3);
}

TEST_F(sql_analyzer_test, max_total_column_count_apply) {
    install_table("t"); // 4 columns
    functions_->add({
            ::yugawara::function::declaration::minimum_builtin_function_id + 1,
            "f",
            ttype::table {
                {
                    { "c0", ttype::int4 {} },
                    { "c1", ttype::int4 {} },
                },
            },
            {
                ttype::int8 {},
            },
            { ::yugawara::function::function_feature::table_valued_function },
    });
    // SELECT k FROM t APPLY f(t.k) x
    validate_column_count(
            ast::query::query {
                    { ast::query::select_column { vref(id("k")) } },
                    {
                            ast::table::apply {
                                    ast::table::table_reference { id("t") },
                                    id("f"),
                                    { vref(id("t", "k")) },
                                    { id("x") },
                            },
                    },
            },
            4 + 2 + 1);
}

TEST_F(sql_analyzer_test, max_total_column_count_nested) {
    install_table("t");
    // SELECT *, * FROM (SELECT *, * FROM ( ... )) : must stop before creating the columns
    auto query = select_all("t");
    for (std::size_t i = 0; i < 100; ++i) {
        query = ast::query::query {
                {
                        ast::query::select_asterisk {},
                        ast::query::select_asterisk {},
                },
                {
                        ast::table::subquery { std::move(query), id("q") },
                },
        };
    }
    options_.max_total_column_count() = 10'000;
    sql_analyzer analyzer;
    auto result = analyzer(options_, ast::statement::select_statement { std::move(query) });
    ASSERT_FALSE(result);
    auto errors = result.release<sql_analyzer_result_kind::diagnostics>();
    ASSERT_EQ(errors.size(), 1);
    EXPECT_EQ(errors[0].code(), sql_analyzer_code::exceed_query_size_limit);
}

} // namespace mizugaki::analyzer
