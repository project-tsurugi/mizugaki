#include <mizugaki/analyzer/details/analyze_query_expression.h>

#include <gtest/gtest.h>

#include <takatori/type/primitive.h>

#include <takatori/relation/scan.h>
#include <takatori/relation/values.h>
#include <takatori/relation/project.h>
#include <takatori/relation/intermediate/difference.h>
#include <takatori/relation/intermediate/limit.h>
#include <takatori/relation/intermediate/union.h>

#include <mizugaki/ast/scalar/builtin_set_function_invocation.h>
#include <mizugaki/ast/scalar/value_constructor.h>

#include <mizugaki/ast/query/binary_expression.h>
#include <mizugaki/ast/query/ordered_expression.h>
#include <mizugaki/ast/query/query.h>
#include <mizugaki/ast/query/select_column.h>
#include <mizugaki/ast/query/table_reference.h>
#include <mizugaki/ast/query/table_value_constructor.h>

#include <mizugaki/ast/table/table_reference.h>

#include "test_parent.h"

namespace mizugaki::analyzer::details {

using namespace ::mizugaki::analyzer::testing;

using row_slice_type = trelation::intermediate::limit::row_slice_type;

class analyze_query_expression_ordered_test : public test_parent {
protected:
    // SELECT v FROM <table>
    static ast::query::query select_v(std::string_view table = "testing") {
        return ast::query::query {
                {
                        ast::query::select_column { vref(id("v")) },
                },
                {
                        ast::table::table_reference { id(table) },
                },
        };
    }

    // SELECT v FROM a UNION ALL SELECT v FROM b
    static ast::query::binary_expression union_v() {
        return ast::query::binary_expression {
                select_v("a"),
                ast::query::binary_operator::union_,
                ast::query::set_quantifier::all,
                select_v("b"),
        };
    }

    void invalid(sql_analyzer_code code, ast::query::expression const& expression) {
        trelation::graph_type graph {};
        auto r = analyze_query_expression(
                context(),
                graph,
                expression,
                main_scope_,
                {});
        EXPECT_FALSE(r);
        EXPECT_TRUE(find_error(code)) << diagnostics();
        clear_error();
    }
};

TEST_F(analyze_query_expression_ordered_test, binary_expression) {
    install_table("a");
    install_table("b");
    trelation::graph_type graph {};

    // SELECT v FROM a UNION ALL SELECT v FROM b ORDER BY v DESC LIMIT 5
    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::ordered_expression {
                    union_v(),
                    {
                            {
                                    vref(id("v")),
                                    {},
                                    ast::common::ordering_specification::desc,
                            },
                    },
                    literal(number("5")),
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_TRUE(r.explicitly_ordered());
    EXPECT_FALSE(r.output().opposite());

    // (scan - project)x2 - union[all] - project - limit
    EXPECT_EQ(graph.size(), 7);
    auto&& limit = downcast<trelation::intermediate::limit>(r.output().owner());
    auto&& prepare = *find_prev<trelation::project>(limit);
    auto&& union_ = *find_prev<trelation::intermediate::union_>(prepare);

    ASSERT_EQ(union_.mappings().size(), 1);
    auto relation_columns = r.relation().columns();
    ASSERT_EQ(relation_columns.size(), 1);
    EXPECT_EQ(relation_columns[0].identifier(), "v");
    EXPECT_EQ(relation_columns[0].variable(), union_.mappings()[0].destination());

    ASSERT_EQ(prepare.columns().size(), 1);
    EXPECT_EQ(prepare.columns()[0].value(), vref(union_.mappings()[0].destination()));

    EXPECT_EQ(limit.row_slice(), (row_slice_type { {}, 5 }));
    EXPECT_EQ(limit.group_keys().size(), 0);
    ASSERT_EQ(limit.sort_keys().size(), 1);
    EXPECT_EQ(limit.sort_keys()[0].variable(), prepare.columns()[0].variable());
    EXPECT_EQ(limit.sort_keys()[0].direction(), trelation::sort_direction::descendant);
}

TEST_F(analyze_query_expression_ordered_test, binary_expression_limit) {
    install_table("a");
    install_table("b");
    trelation::graph_type graph {};

    // SELECT v FROM a UNION ALL SELECT v FROM b LIMIT 5
    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::ordered_expression {
                    union_v(),
                    {},
                    literal(number("5")),
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_FALSE(r.explicitly_ordered());

    // (scan - project)x2 - union[all] - limit
    EXPECT_EQ(graph.size(), 6);
    auto&& limit = downcast<trelation::intermediate::limit>(r.output().owner());
    EXPECT_TRUE(find_prev<trelation::intermediate::union_>(limit));
    EXPECT_EQ(limit.row_slice(), (row_slice_type { {}, 5 }));
    EXPECT_EQ(limit.sort_keys().size(), 0);
}

TEST_F(analyze_query_expression_ordered_test, binary_expression_except) {
    install_table("a");
    install_table("b");
    trelation::graph_type graph {};

    // SELECT v FROM a EXCEPT SELECT v FROM b ORDER BY v
    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::ordered_expression {
                    ast::query::binary_expression {
                            select_v("a"),
                            ast::query::binary_operator::except,
                            select_v("b"),
                    },
                    { vref(id("v")) },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_TRUE(r.explicitly_ordered());

    // (scan - project)x2 - difference - project - limit
    EXPECT_EQ(graph.size(), 7);
    auto&& limit = downcast<trelation::intermediate::limit>(r.output().owner());
    auto&& prepare = *find_prev<trelation::project>(limit);
    EXPECT_TRUE(find_prev<trelation::intermediate::difference>(prepare));

    auto relation_columns = r.relation().columns();
    ASSERT_EQ(relation_columns.size(), 1);
    ASSERT_EQ(prepare.columns().size(), 1);
    EXPECT_EQ(prepare.columns()[0].value(), vref(relation_columns[0].variable()));
}

TEST_F(analyze_query_expression_ordered_test, binary_expression_operand) {
    install_table("a");
    install_table("b");
    trelation::graph_type graph {};

    // (SELECT v FROM a ORDER BY v LIMIT 1) UNION ALL SELECT v FROM b
    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::binary_expression {
                    ast::query::ordered_expression {
                            select_v("a"),
                            { vref(id("v")) },
                            literal(number("1")),
                    },
                    ast::query::binary_operator::union_,
                    ast::query::set_quantifier::all,
                    select_v("b"),
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_FALSE(r.explicitly_ordered()); // only the operand is ordered

    // (scan - project - project - limit, scan - project) - union[all]
    EXPECT_EQ(graph.size(), 7);
    auto&& union_ = downcast<trelation::intermediate::union_>(r.output().owner());
    EXPECT_TRUE(find_prev<trelation::intermediate::limit>(union_.left()));
    EXPECT_TRUE(find_prev<trelation::project>(union_.right()));
}

TEST_F(analyze_query_expression_ordered_test, query) {
    install_table("testing");
    trelation::graph_type graph {};

    // SELECT v FROM testing ORDER BY w: the sort key is not in the result columns
    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::ordered_expression {
                    select_v(),
                    { vref(id("w")) },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_TRUE(r.explicitly_ordered());

    // scan - project - project - limit
    EXPECT_EQ(graph.size(), 4);
    auto&& limit = downcast<trelation::intermediate::limit>(r.output().owner());
    auto&& prepare = *find_prev<trelation::project>(limit);
    auto&& project = *find_prev<trelation::project>(prepare);
    auto&& scan = *find_prev<trelation::scan>(project);
    ASSERT_EQ(scan.columns().size(), 4);

    ASSERT_EQ(prepare.columns().size(), 1);
    EXPECT_EQ(prepare.columns()[0].value(), vref(scan.columns()[2].destination())); // w
}

TEST_F(analyze_query_expression_ordered_test, table_reference) {
    install_table("testing");
    trelation::graph_type graph {};

    // TABLE testing ORDER BY w
    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::ordered_expression {
                    ast::query::table_reference { id("testing") },
                    { vref(id("w")) },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    // scan - project - limit
    EXPECT_EQ(graph.size(), 3);
    auto&& limit = downcast<trelation::intermediate::limit>(r.output().owner());
    auto&& prepare = *find_prev<trelation::project>(limit);
    auto&& scan = *find_prev<trelation::scan>(prepare);
    ASSERT_EQ(scan.columns().size(), 4);

    ASSERT_EQ(prepare.columns().size(), 1);
    EXPECT_EQ(prepare.columns()[0].value(), vref(scan.columns()[2].destination())); // w
}

TEST_F(analyze_query_expression_ordered_test, table_value_constructor) {
    trelation::graph_type graph {};

    // VALUES (1), (2) LIMIT 1
    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::ordered_expression {
                    ast::query::table_value_constructor {
                            ast::scalar::value_constructor { literal(number("1")) },
                            ast::scalar::value_constructor { literal(number("2")) },
                    },
                    {},
                    literal(number("1")),
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    // values - limit
    EXPECT_EQ(graph.size(), 2);
    auto&& limit = downcast<trelation::intermediate::limit>(r.output().owner());
    EXPECT_TRUE(find_prev<trelation::values>(limit));
    EXPECT_EQ(limit.row_slice(), (row_slice_type { {}, 1 }));
}

TEST_F(analyze_query_expression_ordered_test, nested_limit) {
    install_table("testing");
    trelation::graph_type graph {};

    // (SELECT v FROM testing ORDER BY w) LIMIT 2: both must be processed
    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::ordered_expression {
                    ast::query::ordered_expression {
                            select_v(),
                            { vref(id("w")) },
                    },
                    {},
                    literal(number("2")),
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_TRUE(r.explicitly_ordered());

    // ... - limit (ORDER BY) - limit (LIMIT)
    auto&& outer = downcast<trelation::intermediate::limit>(r.output().owner());
    EXPECT_EQ(outer.row_slice(), (row_slice_type { {}, 2 }));
    EXPECT_EQ(outer.sort_keys().size(), 0);

    auto&& inner = *find_prev<trelation::intermediate::limit>(outer);
    EXPECT_EQ(inner.row_slice(), row_slice_type {});
    EXPECT_EQ(inner.sort_keys().size(), 1);
}

TEST_F(analyze_query_expression_ordered_test, nested_order_by) {
    install_table("testing");
    trelation::graph_type graph {};

    // (SELECT v FROM testing LIMIT 2) ORDER BY v: must sort the rows after LIMIT
    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::ordered_expression {
                    ast::query::ordered_expression {
                            select_v(),
                            {},
                            literal(number("2")),
                    },
                    { vref(id("v")) },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_TRUE(r.explicitly_ordered());

    // scan - project - limit - project - limit
    EXPECT_EQ(graph.size(), 5);
    auto&& outer = downcast<trelation::intermediate::limit>(r.output().owner());
    EXPECT_EQ(outer.row_slice(), row_slice_type {});
    EXPECT_EQ(outer.sort_keys().size(), 1);

    auto&& prepare = *find_prev<trelation::project>(outer);
    auto&& inner = *find_prev<trelation::intermediate::limit>(prepare);
    EXPECT_EQ(inner.row_slice(), (row_slice_type { {}, 2 }));
    EXPECT_EQ(inner.sort_keys().size(), 0);
}

TEST_F(analyze_query_expression_ordered_test, invalid_binary_expression_column) {
    install_table("a");
    install_table("b");
    // SELECT v FROM a UNION ALL SELECT v FROM b ORDER BY w: w is only in the tables
    invalid(sql_analyzer_code::variable_not_found, ast::query::ordered_expression {
            union_v(),
            { vref(id("w")) },
    });
}

TEST_F(analyze_query_expression_ordered_test, invalid_binary_expression_set_function) {
    install_table("a");
    install_table("b");
    set_functions_->add(::yugawara::aggregate::declaration {
            ::yugawara::aggregate::declaration::minimum_builtin_function_id + 1,
            "count",
            ttype::int8 {},
            {},
            true,
    });
    // SELECT v FROM a UNION ALL SELECT v FROM b ORDER BY COUNT(*)
    invalid(sql_analyzer_code::unsupported_feature, ast::query::ordered_expression {
            union_v(),
            {
                    ast::scalar::builtin_set_function_invocation {
                            ast::scalar::builtin_set_function_kind::count,
                            {},
                            {},
                    },
            },
    });
}

TEST_F(analyze_query_expression_ordered_test, invalid_nested_column) {
    install_table("testing");
    // (SELECT v FROM testing LIMIT 2) ORDER BY w: w is no longer available after LIMIT
    invalid(sql_analyzer_code::variable_not_found, ast::query::ordered_expression {
            ast::query::ordered_expression {
                    select_v(),
                    {},
                    literal(number("2")),
            },
            { vref(id("w")) },
    });
}

} // namespace mizugaki::analyzer::details
