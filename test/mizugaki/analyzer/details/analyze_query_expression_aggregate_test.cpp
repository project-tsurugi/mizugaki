#include <mizugaki/analyzer/details/analyze_query_expression.h>

#include <gtest/gtest.h>

#include <takatori/type/primitive.h>

#include <takatori/scalar/binary.h>
#include <takatori/scalar/compare.h>

#include <takatori/relation/scan.h>
#include <takatori/relation/filter.h>
#include <takatori/relation/project.h>
#include <takatori/relation/intermediate/aggregate.h>
#include <takatori/relation/intermediate/limit.h>

#include <yugawara/extension/scalar/subquery.h>
#include <yugawara/extension/scalar/exists.h>
#include <yugawara/extension/scalar/quantified_compare.h>

#include <mizugaki/ast/scalar/host_parameter_reference.h>
#include <mizugaki/ast/scalar/binary_expression.h>
#include <mizugaki/ast/scalar/comparison_predicate.h>
#include <mizugaki/ast/scalar/builtin_set_function_invocation.h>
#include <mizugaki/ast/scalar/subquery.h>
#include <mizugaki/ast/scalar/table_predicate.h>
#include <mizugaki/ast/scalar/in_predicate.h>
#include <mizugaki/ast/scalar/value_constructor.h>

#include <mizugaki/ast/query/ordered_expression.h>
#include <mizugaki/ast/query/query.h>
#include <mizugaki/ast/query/table_value_constructor.h>
#include <mizugaki/ast/query/select_column.h>
#include <mizugaki/ast/query/grouping_column.h>

#include <mizugaki/ast/table/table_reference.h>

#include "test_parent.h"

namespace mizugaki::analyzer::details {

using namespace ::mizugaki::analyzer::testing;

class analyze_query_expression_aggregate_test : public test_parent {
protected:
    void invalid(ast::query::expression const& expression) {
        trelation::graph_type graph {};
        auto r = analyze_query_expression(
                context(),
                graph,
                expression,
                main_scope_,
                {});
        EXPECT_FALSE(r);
        EXPECT_NE(count_error(), 0);
    }

    void invalid(sql_analyzer_code code, ast::query::expression const& expression) {
        invalid(expression);
        EXPECT_TRUE(find_error(code)) << diagnostics();
        clear_error();
    }

    ::yugawara::binding::factory factory_;

    std::shared_ptr<::yugawara::aggregate::declaration> count_asterisk = set_functions_->add(
            ::yugawara::aggregate::declaration {
                    ::yugawara::aggregate::declaration::minimum_builtin_function_id + 1,
                    "count",
                    ttype::int8 {},
                    {},
                    true,
            });

    std::shared_ptr<::yugawara::aggregate::declaration> count_int = set_functions_->add(
            ::yugawara::aggregate::declaration {
                    ::yugawara::aggregate::declaration::minimum_builtin_function_id + 2,
                    "count",
                    ttype::int8 {},
                    {
                            ttype::int8 {},
                    },
                    true,
            });

    std::shared_ptr<::yugawara::aggregate::declaration> count_str = set_functions_->add(
            ::yugawara::aggregate::declaration {
                    ::yugawara::aggregate::declaration::minimum_builtin_function_id + 3,
                    "count",
                    ttype::int8 {},
                    {
                            ttype::character { ttype::varying },
                    },
                    true,
            });

    std::shared_ptr<::yugawara::aggregate::declaration> sum_int = set_functions_->add(
            ::yugawara::aggregate::declaration {
                    ::yugawara::aggregate::declaration::minimum_builtin_function_id + 4,
                    "sum",
                    ttype::int8 {},
                    {
                            ttype::int8 {},
                    },
                    true,
            });
};

TEST_F(analyze_query_expression_aggregate_test, whole_count_asterisk) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::query {
                    {
                            ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {},
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r);
    expect_no_error();

    // scan - aggregate - project -

    ASSERT_EQ(graph.size(), 3);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& scan = *find_prev<trelation::scan>(aggregate);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 0);

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_asterisk));
        ASSERT_EQ(column.arguments().size(), 0);
    }

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 1);
    EXPECT_EQ(project_columns[0].value(), vref(aggregation_columns[0].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 1);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
}

TEST_F(analyze_query_expression_aggregate_test, whole_count_value) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT COUNT(v) FROM testing
            ast::query::query {
                    {
                            ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {
                                                    vref(id("v")),
                                            },
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r);
    expect_no_error();

    // scan - project - aggregate - project -

    ASSERT_EQ(graph.size(), 4);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& aggregate_args = *find_prev<trelation::project>(aggregate);
    auto&& scan = *find_prev<trelation::scan>(aggregate_args);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& aggargs_columns = aggregate_args.columns();
    ASSERT_EQ(aggargs_columns.size(), 1);
    EXPECT_EQ(aggargs_columns[0].value(), vref(scan_columns[1].destination()));

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 0);

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_str));
        ASSERT_EQ(column.arguments().size(), 1);
        EXPECT_EQ(column.arguments()[0], aggargs_columns[0].variable());
    }

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 1);
    EXPECT_EQ(project_columns[0].value(), vref(aggregation_columns[0].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 1);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
}

TEST_F(analyze_query_expression_aggregate_test, whole_count_subquery) {
    auto table = install_table("testing");
    auto s = install_table("s");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT COUNT((SELECT v FROM s)) FROM testing
            ast::query::query {
                    {
                            ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {
                                                    ast::scalar::subquery {
                                                            ast::query::query {
                                                                    {
                                                                            ast::query::select_column {
                                                                                    vref(id("v")),
                                                                            },
                                                                    },
                                                                    {
                                                                            ast::table::table_reference {
                                                                                    id("s"),
                                                                            }
                                                                    },
                                                            },
                                                    },
                                            },
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r);
    expect_no_error();

    // scan - project - aggregate - project -

    ASSERT_EQ(graph.size(), 4);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& aggregate_args = *find_prev<trelation::project>(aggregate);
    auto&& scan = *find_prev<trelation::scan>(aggregate_args);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& aggargs_columns = aggregate_args.columns();
    ASSERT_EQ(aggargs_columns.size(), 1);
    auto&& subquery = downcast<::yugawara::extension::scalar::subquery>(aggargs_columns[0].value());
    ASSERT_EQ(subquery.query_graph().size(), 2);

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 0);

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_str));
        ASSERT_EQ(column.arguments().size(), 1);
        EXPECT_EQ(column.arguments()[0], aggargs_columns[0].variable());
    }

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 1);
    EXPECT_EQ(project_columns[0].value(), vref(aggregation_columns[0].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 1);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
}

TEST_F(analyze_query_expression_aggregate_test, whole_sum_twice) {
    // CREATE TABLE t (a BIGINT, b BIGINT)
    auto table = storages_->add_table(::yugawara::storage::table {
            "t",
            {
                    {
                            "a",
                            ttype::int8 {},
                    },
                    {
                            "b",
                            ttype::int8 {},
                    },
            },
    });
    storages_->add_index(::yugawara::storage::index {
            table,
            "t",
            {
                    {
                            table->columns()[0],
                            ::yugawara::storage::index::key::direction_type::ascendant,
                    },
            },
            {},
            {
                    ::yugawara::storage::index_feature::find,
                    ::yugawara::storage::index_feature::scan,
                    ::yugawara::storage::index_feature::primary,
                    ::yugawara::storage::index_feature::unique,
            },
    });
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT SUM(a), SUM(b) FROM t
            ast::query::query {
                    {
                            ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::sum,
                                            {},
                                            {
                                                    vref(id("a")),
                                            },
                                    }
                            },
                            ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::sum,
                                            {},
                                            {
                                                    vref(id("b")),
                                            },
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("t"),
                            }
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r);
    expect_no_error();

    // scan - project - aggregate - project -

    ASSERT_EQ(graph.size(), 4);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& aggregate_args = *find_prev<trelation::project>(aggregate);
    auto&& scan = *find_prev<trelation::scan>(aggregate_args);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 2);

    auto&& aggargs_columns = aggregate_args.columns();
    ASSERT_EQ(aggargs_columns.size(), 2);
    EXPECT_EQ(aggargs_columns[0].value(), vref(scan_columns[0].destination()));
    EXPECT_EQ(aggargs_columns[1].value(), vref(scan_columns[1].destination()));

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 0);

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 2);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(sum_int));
        ASSERT_EQ(column.arguments().size(), 1);
        EXPECT_EQ(column.arguments()[0], aggargs_columns[0].variable());
    }
    {
        auto&& column = aggregation_columns[1];
        EXPECT_EQ(column.function(), factory_(sum_int));
        ASSERT_EQ(column.arguments().size(), 1);
        EXPECT_EQ(column.arguments()[0], aggargs_columns[1].variable());
    }

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 2);
    EXPECT_EQ(project_columns[0].value(), vref(aggregation_columns[0].destination()));
    EXPECT_EQ(project_columns[1].value(), vref(aggregation_columns[1].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 2);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
    EXPECT_EQ(relation_columns[1].variable(), project_columns[1].variable());
}

TEST_F(analyze_query_expression_aggregate_test, group_by) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::query {
                    {
                            ast::query::select_column {
                                    vref(id("v")),
                            },
                            ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {},
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {},
                    ast::query::group_by_clause {
                            ast::query::grouping_column { id("v") },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r);
    expect_no_error();

    // scan - aggregate - project -

    ASSERT_EQ(graph.size(), 3);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& scan = *find_prev<trelation::scan>(aggregate);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 1);
    EXPECT_EQ(grouping_columns[0], scan_columns[1].destination());

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_asterisk));
        ASSERT_EQ(column.arguments().size(), 0);
    }

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 2);
    EXPECT_EQ(project_columns[0].value(), vref(scan_columns[1].destination()));
    EXPECT_EQ(project_columns[1].value(), vref(aggregation_columns[0].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 2);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
    EXPECT_EQ(relation_columns[1].variable(), project_columns[1].variable());
}

TEST_F(analyze_query_expression_aggregate_test, group_by_columns_multiple) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::query {
                    {
                            ast::query::select_column {
                                    vref(id("v")),
                            },
                            ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {},
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {},
                    ast::query::group_by_clause {
                            ast::query::grouping_column { id("v") },
                            ast::query::grouping_column { id("w") },
                            ast::query::grouping_column { id("x") },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r);
    expect_no_error();

    // scan - aggregate - project -

    ASSERT_EQ(graph.size(), 3);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& scan = *find_prev<trelation::scan>(aggregate);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 3);
    EXPECT_EQ(grouping_columns[0], scan_columns[1].destination());
    EXPECT_EQ(grouping_columns[1], scan_columns[2].destination());
    EXPECT_EQ(grouping_columns[2], scan_columns[3].destination());

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_asterisk));
        ASSERT_EQ(column.arguments().size(), 0);
    }

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 2);
    EXPECT_EQ(project_columns[0].value(), vref(scan_columns[1].destination()));
    EXPECT_EQ(project_columns[1].value(), vref(aggregation_columns[0].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 2);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
    EXPECT_EQ(relation_columns[1].variable(), project_columns[1].variable());
}

TEST_F(analyze_query_expression_aggregate_test, group_by_columns_duplicate) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::query {
                    {
                            ast::query::select_column {
                                    vref(id("v")),
                            },
                            ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {},
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {},
                    ast::query::group_by_clause {
                            ast::query::grouping_column { id("v") },
                            ast::query::grouping_column { id("w") },
                            ast::query::grouping_column { id("v") },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r);
    expect_no_error();

    // scan - aggregate - project -

    ASSERT_EQ(graph.size(), 3);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& scan = *find_prev<trelation::scan>(aggregate);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 2);
    EXPECT_EQ(grouping_columns[0], scan_columns[1].destination());
    EXPECT_EQ(grouping_columns[1], scan_columns[2].destination());

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_asterisk));
        ASSERT_EQ(column.arguments().size(), 0);
    }

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 2);
    EXPECT_EQ(project_columns[0].value(), vref(scan_columns[1].destination()));
    EXPECT_EQ(project_columns[1].value(), vref(aggregation_columns[0].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 2);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
    EXPECT_EQ(relation_columns[1].variable(), project_columns[1].variable());
}

TEST_F(analyze_query_expression_aggregate_test, group_by_expression) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::query {
                    {
                            ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {},
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {},
                    ast::query::group_by_clause {
                            ast::query::grouping_column {
                                    ast::scalar::binary_expression {
                                            vref(id("k")),
                                            ast::scalar::binary_operator::plus,
                                            literal(number("1")),
                                    }
                            },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    // scan - project - aggregate - project -

    ASSERT_EQ(graph.size(), 4);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& prepare = *find_prev<trelation::project>(aggregate);
    auto&& scan = *find_prev<trelation::scan>(prepare);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& prepare_columns = prepare.columns();
    ASSERT_EQ(prepare_columns.size(), 1);
    EXPECT_EQ(prepare_columns[0].value(), (tscalar::binary {
            tscalar::binary_operator::add,
            vref(scan_columns[0].destination()),
            immediate(1),
    }));

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 1);
    EXPECT_EQ(grouping_columns[0], prepare_columns[0].variable());

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_asterisk));
        ASSERT_EQ(column.arguments().size(), 0);
    }

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 1);
    EXPECT_EQ(project_columns[0].value(), vref(aggregation_columns[0].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 1);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
}

TEST_F(analyze_query_expression_aggregate_test, group_by_expression_duplicate) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT COUNT(*) FROM testing GROUP BY k + 1, k + 1, k + 1
            ast::query::query {
                    {
                            ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {},
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {},
                    ast::query::group_by_clause {
                            ast::query::grouping_column {
                                    ast::scalar::binary_expression {
                                            vref(id("k")),
                                            ast::scalar::binary_operator::plus,
                                            literal(number("1")),
                                    }
                            },
                            ast::query::grouping_column {
                                    ast::scalar::binary_expression {
                                            vref(id("k")),
                                            ast::scalar::binary_operator::plus,
                                            literal(number("1")),
                                    }
                            },
                            ast::query::grouping_column {
                                    ast::scalar::binary_expression {
                                            vref(id("k")),
                                            ast::scalar::binary_operator::plus,
                                            literal(number("1")),
                                    }
                            },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    // scan - project - aggregate - project -

    ASSERT_EQ(graph.size(), 4);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& prepare = *find_prev<trelation::project>(aggregate);
    auto&& scan = *find_prev<trelation::scan>(prepare);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& prepare_columns = prepare.columns();
    ASSERT_EQ(prepare_columns.size(), 1);
    EXPECT_EQ(prepare_columns[0].value(), (tscalar::binary {
            tscalar::binary_operator::add,
            vref(scan_columns[0].destination()),
            immediate(1),
    }));

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 1);
    EXPECT_EQ(grouping_columns[0], prepare_columns[0].variable());

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_asterisk));
        ASSERT_EQ(column.arguments().size(), 0);
    }

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 1);
    EXPECT_EQ(project_columns[0].value(), vref(aggregation_columns[0].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 1);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
}

TEST_F(analyze_query_expression_aggregate_test, group_by_expression_refer_top) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT k + 1, COUNT(*) FROM testing GROUP BY k + 1
            ast::query::query {
                    {
                            ast::query::select_column {
                                    ast::scalar::binary_expression {
                                            vref(id("k")),
                                            ast::scalar::binary_operator::plus,
                                            literal(number("1")),
                                    }
                            },
                            ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {},
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {},
                    ast::query::group_by_clause {
                            ast::query::grouping_column {
                                    ast::scalar::binary_expression {
                                            vref(id("k")),
                                            ast::scalar::binary_operator::plus,
                                            literal(number("1")),
                                    }
                            },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    // scan - project - aggregate - project -

    ASSERT_EQ(graph.size(), 4);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& prepare = *find_prev<trelation::project>(aggregate);
    auto&& scan = *find_prev<trelation::scan>(prepare);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& prepare_columns = prepare.columns();
    ASSERT_EQ(prepare_columns.size(), 1);
    EXPECT_EQ(prepare_columns[0].value(), (tscalar::binary {
            tscalar::binary_operator::add,
            vref(scan_columns[0].destination()),
            immediate(1),
    }));

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 1);
    EXPECT_EQ(grouping_columns[0], prepare_columns[0].variable());

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_asterisk));
        ASSERT_EQ(column.arguments().size(), 0);
    }

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 2);
    EXPECT_EQ(project_columns[0].value(), vref(grouping_columns[0]));
    EXPECT_EQ(project_columns[1].value(), vref(aggregation_columns[0].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 2);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
    EXPECT_EQ(relation_columns[1].variable(), project_columns[1].variable());
}

TEST_F(analyze_query_expression_aggregate_test, group_by_expression_refer_subexpression) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT (k + 1) * 2, COUNT(*) FROM testing GROUP BY k + 1
            ast::query::query {
                    {
                            ast::query::select_column {
                                    ast::scalar::binary_expression {
                                            ast::scalar::binary_expression {
                                                    vref(id("k")),
                                                    ast::scalar::binary_operator::plus,
                                                    literal(number("1")),
                                            },
                                            ast::scalar::binary_operator::asterisk,
                                            literal(number("2")),
                                    }
                            },
                            ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {},
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {},
                    ast::query::group_by_clause {
                            ast::query::grouping_column {
                                    ast::scalar::binary_expression {
                                            vref(id("k")),
                                            ast::scalar::binary_operator::plus,
                                            literal(number("1")),
                                    }
                            },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    // scan - project - aggregate - project -

    ASSERT_EQ(graph.size(), 4);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& prepare = *find_prev<trelation::project>(aggregate);
    auto&& scan = *find_prev<trelation::scan>(prepare);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& prepare_columns = prepare.columns();
    ASSERT_EQ(prepare_columns.size(), 1);
    EXPECT_EQ(prepare_columns[0].value(), (tscalar::binary {
            tscalar::binary_operator::add,
            vref(scan_columns[0].destination()),
            immediate(1),
    }));

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 1);
    EXPECT_EQ(grouping_columns[0], prepare_columns[0].variable());

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_asterisk));
        ASSERT_EQ(column.arguments().size(), 0);
    }

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 2);
    EXPECT_EQ(project_columns[0].value(), (tscalar::binary {
            tscalar::binary_operator::multiply,
            vref(grouping_columns[0]),
            immediate(2),
    }));
    EXPECT_EQ(project_columns[1].value(), vref(aggregation_columns[0].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 2);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
    EXPECT_EQ(relation_columns[1].variable(), project_columns[1].variable());
}

TEST_F(analyze_query_expression_aggregate_test, group_by_expression_refer_in_argument) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT COUNT(k + 1) FROM testing GROUP BY k + 1
            ast::query::query {
                    {
                        ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {
                                                    ast::scalar::binary_expression {
                                                            vref(id("k")),
                                                            ast::scalar::binary_operator::plus,
                                                            literal(number("1")),
                                                    }
                                            },
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {},
                    ast::query::group_by_clause {
                            ast::query::grouping_column {
                                    ast::scalar::binary_expression {
                                            vref(id("k")),
                                            ast::scalar::binary_operator::plus,
                                            literal(number("1")),
                                    }
                            },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    // scan - project - aggregate - project -

    ASSERT_EQ(graph.size(), 4);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& prepare = *find_prev<trelation::project>(aggregate);
    auto&& scan = *find_prev<trelation::scan>(prepare);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& prepare_columns = prepare.columns();
    ASSERT_EQ(prepare_columns.size(), 1);
    EXPECT_EQ(prepare_columns[0].value(), (tscalar::binary {
            tscalar::binary_operator::add,
            vref(scan_columns[0].destination()),
            immediate(1),
    }));

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 1);
    EXPECT_EQ(grouping_columns[0], prepare_columns[0].variable());

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_int));
        ASSERT_EQ(column.arguments().size(), 1);
        EXPECT_EQ(column.arguments()[0], prepare_columns[0].variable());
    }

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 1);
    EXPECT_EQ(project_columns[0].value(), vref(aggregation_columns[0].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 1);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
}

TEST_F(analyze_query_expression_aggregate_test, group_by_having) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT v FROM testing GROUP BY v HAVING COUNT(*) > 1
            ast::query::query {
                    {
                            ast::query::select_column {
                                    vref(id("v")),
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {},
                    ast::query::group_by_clause {
                            ast::query::grouping_column { id("v") },
                    },
                    {
                            ast::scalar::comparison_predicate {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {},
                                    },
                                    ast::scalar::comparison_operator::greater_than,
                                    literal(number("1")),
                            },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r);
    expect_no_error();

    // scan - aggregate - filter - project -

    ASSERT_EQ(graph.size(), 4);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& filter = *find_prev<trelation::filter>(project);
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(filter);
    auto&& scan = *find_prev<trelation::scan>(aggregate);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 1);
    EXPECT_EQ(grouping_columns[0], scan_columns[1].destination());

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_asterisk));
        ASSERT_EQ(column.arguments().size(), 0);
    }

    EXPECT_EQ(filter.condition(), (tscalar::compare {
            tscalar::comparison_operator::greater,
            vref(aggregation_columns[0].destination()),
            immediate(1),
    }));

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 1);
    EXPECT_EQ(project_columns[0].value(), vref(scan_columns[1].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 1);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
}

TEST_F(analyze_query_expression_aggregate_test, group_by_having_exists) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT v FROM testing GROUP BY v HAVING EXISTS(VALUES(1))
            ast::query::query {
                    {
                            ast::query::select_column {
                                    vref(id("v")),
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {},
                    ast::query::group_by_clause {
                            ast::query::grouping_column { id("v") },
                    },
                    {
                            ast::scalar::table_predicate {
                                    ast::scalar::table_operator::exists,
                                    ast::query::table_value_constructor {
                                            ast::scalar::value_constructor {
                                                    literal(number("1")),
                                            },
                                    },
                            },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    // scan - aggregate - filter - project -

    ASSERT_EQ(graph.size(), 4);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& filter = *find_prev<trelation::filter>(project);
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(filter);
    auto&& scan = *find_prev<trelation::scan>(aggregate);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 1);
    EXPECT_EQ(grouping_columns[0], scan_columns[1].destination());

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 0);

    auto&& exists = downcast<::yugawara::extension::scalar::exists>(filter.condition());
    EXPECT_EQ(exists.query_graph().size(), 1);

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 1);
    EXPECT_EQ(project_columns[0].value(), vref(scan_columns[1].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 1);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
}

TEST_F(analyze_query_expression_aggregate_test, group_by_having_in) {
    auto table = install_table("testing");
    auto s = install_table("s");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT k FROM testing GROUP BY k HAVING k IN (SELECT k FROM t)
            ast::query::query {
                    {
                            ast::query::select_column {
                                    vref(id("k")),
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {},
                    ast::query::group_by_clause {
                            ast::query::grouping_column { id("k") },
                    },
                    {
                            ast::scalar::in_predicate {
                                    vref(id("k")),
                                    ast::query::query {
                                            {
                                                    ast::query::select_column { vref(id("k")) },
                                            },
                                            {
                                                    ast::table::table_reference {
                                                            id("s"),
                                                    }
                                            },
                                    },
                            },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    // scan - aggregate - filter - project -

    ASSERT_EQ(graph.size(), 4);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& filter = *find_prev<trelation::filter>(project);
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(filter);
    auto&& scan = *find_prev<trelation::scan>(aggregate);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 1);
    EXPECT_EQ(grouping_columns[0], scan_columns[0].destination());

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 0);

    auto&& inq = downcast<::yugawara::extension::scalar::quantified_compare>(filter.condition());
    EXPECT_EQ(inq.operator_kind(), tscalar::comparison_operator::equal);
    EXPECT_EQ(inq.quantifier(), tscalar::quantifier::any);
    EXPECT_EQ(inq.left(), vref(scan_columns[0].destination()));
    EXPECT_EQ(inq.query_graph().size(), 2); //

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 1);
    EXPECT_EQ(project_columns[0].value(), vref(scan_columns[0].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 1);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
}

TEST_F(analyze_query_expression_aggregate_test, group_by_expression_having) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT k + 1 FROM testing GROUP BY k + 1 HAVING COUNT(*) > k + 1
            ast::query::query {
                    {
                            ast::query::select_column {
                                    ast::scalar::binary_expression {
                                            vref(id("k")),
                                            ast::scalar::binary_operator::plus,
                                            literal(number("1")),
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {},
                    ast::query::group_by_clause {
                            ast::query::grouping_column {
                                    ast::scalar::binary_expression {
                                            vref(id("k")),
                                            ast::scalar::binary_operator::plus,
                                            literal(number("1")),
                                    }
                            },
                    },
                    {
                            ast::scalar::comparison_predicate {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {},
                                    },
                                    ast::scalar::comparison_operator::greater_than,
                                    ast::scalar::binary_expression {
                                            vref(id("k")),
                                            ast::scalar::binary_operator::plus,
                                            literal(number("1")),
                                    },
                            },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r);
    expect_no_error();

    // scan - prepare - aggregate - filter - project -

    ASSERT_EQ(graph.size(), 5);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& filter = *find_prev<trelation::filter>(project);
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(filter);
    auto&& prepare = *find_prev<trelation::project>(aggregate);
    auto&& scan = *find_prev<trelation::scan>(prepare);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& prepare_columns = prepare.columns();
    ASSERT_EQ(prepare_columns.size(), 1);
    EXPECT_EQ(prepare_columns[0].value(), (tscalar::binary {
            tscalar::binary_operator::add,
            vref(scan_columns[0].destination()),
            immediate(1),
    }));

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 1);
    EXPECT_EQ(grouping_columns[0], prepare_columns[0].variable());

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_asterisk));
        ASSERT_EQ(column.arguments().size(), 0);
    }

    EXPECT_EQ(filter.condition(), (tscalar::compare {
            tscalar::comparison_operator::greater,
            vref(aggregation_columns[0].destination()),
            vref(grouping_columns[0]),
    }));

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 1);
    EXPECT_EQ(project_columns[0].value(), vref(grouping_columns[0]));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 1);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
}

TEST_F(analyze_query_expression_aggregate_test, group_by_order_by) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT v FROM testing GROUP BY v ORDER BY COUNT(*)
            ast::query::ordered_expression {
                    ast::query::query {
                            {
                                    ast::query::select_column {
                                            vref(id("v")),
                                    },
                            },
                            {
                                    ast::table::table_reference {
                                            id("testing"),
                                    }
                            },
                            {},
                            ast::query::group_by_clause {
                                    ast::query::grouping_column { id("v") },
                            },
                    },
                    {
                            ast::scalar::builtin_set_function_invocation {
                                    ast::scalar::builtin_set_function_kind::count,
                                    {},
                                    {},
                            },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r);
    expect_no_error();

    // scan - aggregate - project - project - limit -

    ASSERT_EQ(graph.size(), 5);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& limit = downcast<trelation::intermediate::limit>(r.output().owner());
    auto&& limitargs = *find_prev<trelation::project>(limit);
    auto&& project = *find_prev<trelation::project>(limitargs);
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& scan = *find_prev<trelation::scan>(aggregate);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 1);
    EXPECT_EQ(grouping_columns[0], scan_columns[1].destination());

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_asterisk));
        ASSERT_EQ(column.arguments().size(), 0);
    }

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 1);
    EXPECT_EQ(project_columns[0].value(), vref(scan_columns[1].destination()));

    auto&& limit_columns = limitargs.columns();
    ASSERT_EQ(limit_columns.size(), 1);
    EXPECT_EQ(limit_columns[0].value(), vref(aggregation_columns[0].destination()));

    EXPECT_FALSE(limit.row_slice());
    ASSERT_EQ(limit.group_keys().size(), 0);
    ASSERT_EQ(limit.sort_keys().size(), 1);
    EXPECT_EQ(limit.sort_keys()[0], limit_columns[0].variable());

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 1);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
}

TEST_F(analyze_query_expression_aggregate_test, group_by_where) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT v FROM testing WHERE k >= 0 GROUP BY v
            ast::query::query {
                    {
                            ast::query::select_column {
                                    vref(id("v")),
                            },
                            ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {},
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {
                            ast::scalar::comparison_predicate {
                                    vref(id("k")),
                                    ast::scalar::comparison_operator::greater_than_or_equals,
                                    literal(number("0")),
                            },
                    },
                    ast::query::group_by_clause {
                            ast::query::grouping_column { id("v") },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r);
    expect_no_error();

    // scan - filter - aggregate - project -

    ASSERT_EQ(graph.size(), 4);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& filter = *find_prev<trelation::filter>(aggregate);
    auto&& scan = *find_prev<trelation::scan>(filter);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    EXPECT_EQ(filter.condition(), (tscalar::compare {
            tscalar::comparison_operator::greater_equal,
            vref(scan_columns[0].destination()),
            immediate(0),

    }));

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 1);
    EXPECT_EQ(grouping_columns[0], scan_columns[1].destination());

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_asterisk));
        ASSERT_EQ(column.arguments().size(), 0);
    }

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 2);
    EXPECT_EQ(project_columns[0].value(), vref(scan_columns[1].destination()));
    EXPECT_EQ(project_columns[1].value(), vref(aggregation_columns[0].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 2);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
    EXPECT_EQ(relation_columns[1].variable(), project_columns[1].variable());
}

TEST_F(analyze_query_expression_aggregate_test, having_without_group_by) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT 1 FROM testing HAVING 1 < 2
            ast::query::query {
                    {
                            ast::query::select_column {
                                    literal(number("1")),
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {},
                    {},
                    {
                            ast::scalar::comparison_predicate {
                                    literal(number("1")),
                                    ast::scalar::comparison_operator::less_than,
                                    literal(number("2")),
                            },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r);
    expect_no_error();

    // scan - aggregate - filter - project -

    ASSERT_EQ(graph.size(), 4);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& filter = *find_prev<trelation::filter>(project);
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(filter);
    EXPECT_TRUE(find_prev<trelation::scan>(aggregate));

    // implicitly grouped by "()"
    EXPECT_EQ(aggregate.group_keys().size(), 0);
    EXPECT_EQ(aggregate.columns().size(), 0);

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 1);
    EXPECT_EQ(project_columns[0].value(), immediate(1));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 1);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
}

TEST_F(analyze_query_expression_aggregate_test, having_without_group_by_where) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT 1 FROM testing WHERE k >= 0 HAVING 1 < 2
            ast::query::query {
                    {
                            ast::query::select_column {
                                    literal(number("1")),
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {
                            ast::scalar::comparison_predicate {
                                    vref(id("k")),
                                    ast::scalar::comparison_operator::greater_than_or_equals,
                                    literal(number("0")),
                            },
                    },
                    {},
                    {
                            ast::scalar::comparison_predicate {
                                    literal(number("1")),
                                    ast::scalar::comparison_operator::less_than,
                                    literal(number("2")),
                            },
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r);
    expect_no_error();

    // scan - filter (WHERE) - aggregate - filter (HAVING) - project -

    ASSERT_EQ(graph.size(), 5);
    EXPECT_FALSE(r.output().opposite());

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& having = *find_prev<trelation::filter>(project);
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(having);
    auto&& where = *find_prev<trelation::filter>(aggregate);
    auto&& scan = *find_prev<trelation::scan>(where);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    EXPECT_EQ(where.condition(), (tscalar::compare {
            tscalar::comparison_operator::greater_equal,
            vref(scan_columns[0].destination()),
            immediate(0),
    }));

    // implicitly grouped by "()"
    EXPECT_EQ(aggregate.group_keys().size(), 0);
    EXPECT_EQ(aggregate.columns().size(), 0);
}

TEST_F(analyze_query_expression_aggregate_test, group_by_empty) {
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT 1 FROM testing GROUP BY ()
            ast::query::query {
                    {
                            ast::query::select_column {
                                    literal(number("1")),
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {},
                    ast::query::group_by_clause {
                            std::vector<std::unique_ptr<ast::query::grouping_element>> {},
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r);
    expect_no_error();

    // scan - aggregate - project -

    ASSERT_EQ(graph.size(), 3);
    EXPECT_FALSE(r.output().opposite());

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    EXPECT_TRUE(find_prev<trelation::scan>(aggregate));

    EXPECT_EQ(aggregate.group_keys().size(), 0);
    EXPECT_EQ(aggregate.columns().size(), 0);

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 1);
    EXPECT_EQ(project_columns[0].value(), immediate(1));
}

TEST_F(analyze_query_expression_aggregate_test, select_invalid_column) {
    auto table = install_table("testing");
    invalid(sql_analyzer_code::invalid_aggregation_column, ast::query::query {
            {
                    ast::query::select_column {
                            vref(id("k")),
                    },
            },
            {
                    ast::table::table_reference {
                            id("testing"),
                    }
            },
            {},
            ast::query::group_by_clause {
                    ast::query::grouping_column { id("v") },
            },
    });
}

TEST_F(analyze_query_expression_aggregate_test, group_by_collate) {
    auto table = install_table("testing");
    invalid(sql_analyzer_code::unsupported_feature, ast::query::query {
            {
                    ast::query::select_column {
                            vref(id("v")),
                    },
                    ast::query::select_column {
                            ast::scalar::builtin_set_function_invocation {
                                    ast::scalar::builtin_set_function_kind::count,
                                    {},
                                    {},
                            }
                    },
            },
            {
                    ast::table::table_reference {
                            id("testing"),
                    }
            },
            {},
            ast::query::group_by_clause {
                    ast::query::grouping_column {
                            id("v"),
                            id("col"),
                    },
            },
    });
}

TEST_F(analyze_query_expression_aggregate_test, group_by_invalid_column_expression) {
    auto table = install_table("testing");
    invalid(ast::query::query {
            {
                    ast::query::select_column {
                            vref(id("v")),
                    },
                    ast::query::select_column {
                            ast::scalar::builtin_set_function_invocation {
                                    ast::scalar::builtin_set_function_kind::count,
                                    {},
                                    {},
                            }
                    },
            },
            {
                    ast::table::table_reference {
                            id("testing"),
                    }
            },
            {},
            ast::query::group_by_clause {
                    ast::query::grouping_column { id("MISSING") },
            },
    });
}

TEST_F(analyze_query_expression_aggregate_test, group_by_invalid_column_aggregated) {
    auto table = install_table("testing");
    invalid(sql_analyzer_code::unsupported_feature, ast::query::query {
            {
                    ast::query::select_column {
                            vref(id("v")),
                    },
                    ast::query::select_column {
                            ast::scalar::builtin_set_function_invocation {
                                    ast::scalar::builtin_set_function_kind::count,
                                    {},
                                    {},
                            }
                    },
            },
            {
                    ast::table::table_reference {
                            id("testing"),
                    }
            },
            {},
            ast::query::group_by_clause {
                    ast::query::grouping_column {
                            ast::scalar::builtin_set_function_invocation {
                                    ast::scalar::builtin_set_function_kind::count,
                                    {},
                                    {},
                            }
                    },
            },
    });
}

TEST_F(analyze_query_expression_aggregate_test, group_by_invalid_column_literal) {
    auto table = install_table("testing");
    invalid(sql_analyzer_code::unsupported_feature, ast::query::query {
            {
                    ast::query::select_column {
                            vref(id("v")),
                    },
                    ast::query::select_column {
                            ast::scalar::builtin_set_function_invocation {
                                    ast::scalar::builtin_set_function_kind::count,
                                    {},
                                    {},
                            }
                    },
            },
            {
                    ast::table::table_reference {
                            id("testing"),
                    }
            },
            {},
            ast::query::group_by_clause {
                    ast::query::grouping_column { literal(number("1")) },
            },
    });
}

TEST_F(analyze_query_expression_aggregate_test, group_by_invalid_column_host_variable) {
    host_parameters_.add({
            "hv",
            ttype::int8 {},
    });
    auto table = install_table("testing");
    invalid(sql_analyzer_code::unsupported_feature, ast::query::query {
            {
                    ast::query::select_column {
                            vref(id("v")),
                    },
                    ast::query::select_column {
                            ast::scalar::builtin_set_function_invocation {
                                    ast::scalar::builtin_set_function_kind::count,
                                    {},
                                    {},
                            }
                    },
            },
            {
                    ast::table::table_reference {
                            id("testing"),
                    },
            },
            {},
            ast::query::group_by_clause {
                    ast::query::grouping_column {
                            ast::scalar::host_parameter_reference {
                                    id("hv"),
                            }
                    },
            },
    });
}

TEST_F(analyze_query_expression_aggregate_test, group_by_expression_invalid_column_expression) {
    auto table = install_table("testing");
    // SELECT k FROM testing GROUP BY k + 1
    invalid(sql_analyzer_code::invalid_aggregation_column, ast::query::query {
            {
                    ast::query::select_column {
                            vref(id("k")),
                    },
            },
            {
                    ast::table::table_reference {
                            id("testing"),
                    },
            },
            {},
            ast::query::group_by_clause {
                    ast::query::grouping_column {
                            ast::scalar::binary_expression {
                                    vref(id("k")),
                                    ast::scalar::binary_operator::plus,
                                    literal(number("1")),
                            }
                    },
            },
    });
}

TEST_F(analyze_query_expression_aggregate_test, having_invalid_column) {
    auto table = install_table("testing");
    invalid(sql_analyzer_code::invalid_aggregation_column, ast::query::query {
            {
                    ast::query::select_column {
                            vref(id("v")),
                    },
            },
            {
                    ast::table::table_reference {
                            id("testing"),
                    }
            },
            {},
            ast::query::group_by_clause {
                    ast::query::grouping_column { id("v") },
            },
            {
                    ast::scalar::comparison_predicate {
                            vref(id("k")),
                            ast::scalar::comparison_operator::greater_than,
                            literal(number("1")),
                    },
            },
    });
}

TEST_F(analyze_query_expression_aggregate_test, order_by_invalid_column) {
    auto table = install_table("testing");
    invalid(sql_analyzer_code::invalid_aggregation_column, ast::query::ordered_expression {
            ast::query::query {
                    {
                            ast::query::select_column {
                                    vref(id("v")),
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
                    {},
                    ast::query::group_by_clause {
                            ast::query::grouping_column { id("v") },
                    },
            },
            {
                    vref(id("k")),
            },
    });
}

TEST_F(analyze_query_expression_aggregate_test, where_aggregated) {
    auto table = install_table("testing");
    invalid(sql_analyzer_code::unsupported_feature, ast::query::query {
            {
                    ast::query::select_column {
                            vref(id("v")),
                    },
                    ast::query::select_column {
                            ast::scalar::builtin_set_function_invocation {
                                    ast::scalar::builtin_set_function_kind::count,
                                    {},
                                    {},
                            }
                    },
            },
            {
                    ast::table::table_reference {
                            id("testing"),
                    }
            },
            {
                    ast::scalar::comparison_predicate {
                            ast::scalar::builtin_set_function_invocation {
                                    ast::scalar::builtin_set_function_kind::count,
                                    {},
                                    {},
                            },
                            ast::scalar::comparison_operator::greater_than,
                            literal(number("1")),
                    },
            },
    });
}

TEST_F(analyze_query_expression_aggregate_test, host_variable_bare) {
    auto hv = host_parameters_.add({
            "hv",
            ttype::int8 {},
    });

    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT :hv, COUNT(*) FROM testing
            ast::query::query {
                    {
                            ast::query::select_column {
                                    ast::scalar::host_parameter_reference {
                                            id("hv"),
                                    }
                            },
                            ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {},
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    // scan - aggregate - project -

    ASSERT_EQ(graph.size(), 3);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& scan = *find_prev<trelation::scan>(aggregate);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 0);

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 2);
    EXPECT_EQ(project_columns[0].value(), vref(factory_(hv)));
    EXPECT_EQ(project_columns[1].value(), vref(aggregation_columns[0].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 2);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
    EXPECT_EQ(relation_columns[1].variable(), project_columns[1].variable());
}

TEST_F(analyze_query_expression_aggregate_test, host_variable_in_set_function) {
    auto hv = host_parameters_.add({
            "hv",
            ttype::character { ttype::varying },
    });
    auto table = install_table("testing");
    trelation::graph_type graph {};

    auto r = analyze_query_expression(
            context(),
            graph,
            // SELECT COUNT(:hv) FROM testing
            ast::query::query {
                    {
                            ast::query::select_column {
                                    ast::scalar::builtin_set_function_invocation {
                                            ast::scalar::builtin_set_function_kind::count,
                                            {},
                                            {
                                                    ast::scalar::host_parameter_reference {
                                                            id("hv"),
                                                    },
                                            },
                                    }
                            },
                    },
                    {
                            ast::table::table_reference {
                                    id("testing"),
                            }
                    },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r);
    expect_no_error();

    // scan - project - aggregate - project -

    ASSERT_EQ(graph.size(), 4);
    EXPECT_FALSE(r.output().opposite());

    auto&& relation = r.relation();

    auto&& project = downcast<trelation::project>(r.output().owner());
    auto&& aggregate = *find_prev<trelation::intermediate::aggregate>(project);
    auto&& aggregate_args = *find_prev<trelation::project>(aggregate);
    auto&& scan = *find_prev<trelation::scan>(aggregate_args);

    auto&& scan_columns = scan.columns();
    ASSERT_EQ(scan_columns.size(), 4);

    auto&& aggargs_columns = aggregate_args.columns();
    ASSERT_EQ(aggargs_columns.size(), 1);
    EXPECT_EQ(aggargs_columns[0].value(), vref(factory_(hv)));

    auto&& grouping_columns = aggregate.group_keys();
    ASSERT_EQ(grouping_columns.size(), 0);

    auto&& aggregation_columns = aggregate.columns();
    ASSERT_EQ(aggregation_columns.size(), 1);
    {
        auto&& column = aggregation_columns[0];
        EXPECT_EQ(column.function(), factory_(count_str));
        ASSERT_EQ(column.arguments().size(), 1);
        EXPECT_EQ(column.arguments()[0], aggargs_columns[0].variable());
    }

    auto&& project_columns = project.columns();
    ASSERT_EQ(project_columns.size(), 1);
    EXPECT_EQ(project_columns[0].value(), vref(aggregation_columns[0].destination()));

    // output

    auto relation_columns = relation.columns();
    ASSERT_EQ(relation_columns.size(), 1);
    EXPECT_EQ(relation_columns[0].variable(), project_columns[0].variable());
}

} // namespace mizugaki::analyzer::details
