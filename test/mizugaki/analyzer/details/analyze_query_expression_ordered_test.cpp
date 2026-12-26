#include <mizugaki/analyzer/details/analyze_query_expression.h>

#include <stdexcept>

#include <gtest/gtest.h>

#include <takatori/type/primitive.h>

#include <takatori/scalar/binary.h>

#include <takatori/relation/scan.h>
#include <takatori/relation/values.h>
#include <takatori/relation/project.h>
#include <takatori/relation/intermediate/difference.h>
#include <takatori/relation/intermediate/limit.h>
#include <takatori/relation/intermediate/union.h>

#include <yugawara/binding/extract.h>

#include <yugawara/storage/column.h>
#include <yugawara/storage/table.h>

#include <mizugaki/ast/name/qualified.h>

#include <mizugaki/ast/scalar/binary_expression.h>
#include <mizugaki/ast/scalar/builtin_set_function_invocation.h>
#include <mizugaki/ast/scalar/comparison_predicate.h>
#include <mizugaki/ast/scalar/subquery.h>
#include <mizugaki/ast/scalar/value_constructor.h>

#include <mizugaki/ast/query/binary_expression.h>
#include <mizugaki/ast/query/grouping_column.h>
#include <mizugaki/ast/query/ordered_expression.h>
#include <mizugaki/ast/query/query.h>
#include <mizugaki/ast/query/select_asterisk.h>
#include <mizugaki/ast/query/select_column.h>
#include <mizugaki/ast/query/table_reference.h>
#include <mizugaki/ast/query/table_value_constructor.h>

#include <mizugaki/ast/table/table_reference.h>

#include "test_parent.h"

namespace mizugaki::analyzer::details {

using namespace ::mizugaki::analyzer::testing;

using ::yugawara::binding::extract;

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

    // SELECT v FROM other WHERE v = <operand>
    static ast::query::query select_v_where(ast::name::name&& operand) {
        return ast::query::query {
                { ast::query::select_column { vref(id("v")) } },
                { ast::table::table_reference { id("other") } },
                ast::scalar::comparison_predicate {
                        vref(id("v")),
                        ast::scalar::comparison_operator::equals,
                        vref(std::move(operand)),
                },
        };
    }

    // <left> || <right>
    static ast::scalar::binary_expression concat(ast::scalar::expression&& left, ast::scalar::expression&& right) {
        return ast::scalar::binary_expression {
                std::move(left),
                ast::scalar::binary_operator::concatenation,
                std::move(right),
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

    // returns the sort key in the following query:
    // SELECT <elements> FROM testing ORDER BY <key>
    tscalar::expression const& sort_key(
            trelation::graph_type& graph,
            ast::common::rvalue_list<ast::query::select_element> elements,
            ast::scalar::expression&& key) {
        auto r = analyze_query_expression(
                context(),
                graph,
                ast::query::ordered_expression {
                        ast::query::query {
                                elements,
                                {
                                        ast::table::table_reference { id("testing") },
                                },
                        },
                        { std::move(key) },
                },
                main_scope_,
                {});
        if (!r) {
            throw std::runtime_error(diagnostics());
        }
        auto&& limit = downcast<trelation::intermediate::limit>(r.output().owner());
        auto&& prepare = *find_prev<trelation::project>(limit);
        select_ = *find_prev<trelation::project>(prepare);
        scan_ = find_prev<trelation::scan>(*select_); // or empty if there are set functions
        return prepare.columns().at(0).value();
    }

    // returns the reference to the result column of the last sort_key()
    tscalar::variable_reference result_column(std::size_t position) const {
        return vref(select_->columns().at(position).variable());
    }

    // returns the reference to the table column in the last sort_key()
    tscalar::variable_reference column_of(
            std::shared_ptr<::yugawara::storage::table> const& table,
            std::string_view name) const {
        for (auto&& column : scan_->columns()) {
            auto&& source = extract<::yugawara::storage::column>(column.source());
            if (std::addressof(source.owner()) == table.get() && source.simple_name() == name) {
                return vref(column.destination());
            }
        }
        throw std::out_of_range { std::string { name } };
    }

    // the operators of the last sort_key()
    ::takatori::util::optional_ptr<trelation::project const> select_ {};
    ::takatori::util::optional_ptr<trelation::scan const> scan_ {};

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

TEST_F(analyze_query_expression_ordered_test, name_alias) {
    install_table("testing");
    trelation::graph_type graph {};
    // SELECT v AS q FROM testing ORDER BY q
    auto&& key = sort_key(
            graph,
            { ast::query::select_column { vref(id("v")), id("q") } },
            vref(id("q")));
    EXPECT_EQ(key, result_column(0));
}

TEST_F(analyze_query_expression_ordered_test, name_alias_hides_relation_column) {
    install_table("testing");
    trelation::graph_type graph {};
    // SELECT v AS w FROM testing ORDER BY w
    auto&& key = sort_key(
            graph,
            { ast::query::select_column { vref(id("v")), id("w") } },
            vref(id("w")));
    EXPECT_EQ(key, result_column(0));
}

TEST_F(analyze_query_expression_ordered_test, name_implicit) {
    install_table("testing");
    trelation::graph_type graph {};
    // SELECT testing.w FROM testing ORDER BY w: result columns take precedence, even if they do not have an AS clause
    auto&& key = sort_key(
            graph,
            { ast::query::select_column { vref(ast::name::qualified { id("testing"), id("w") }) } },
            vref(id("w")));
    EXPECT_EQ(key, result_column(0));
}

TEST_F(analyze_query_expression_ordered_test, name_alias_set_function) {
    install_table("testing");
    set_functions_->add(::yugawara::aggregate::declaration {
            ::yugawara::aggregate::declaration::minimum_builtin_function_id + 1,
            "count",
            ttype::int8 {},
            {},
            true,
    });
    trelation::graph_type graph {};
    // SELECT COUNT(*) AS q FROM testing ORDER BY q
    auto&& key = sort_key(
            graph,
            {
                    ast::query::select_column {
                            ast::scalar::builtin_set_function_invocation {
                                    ast::scalar::builtin_set_function_kind::count,
                                    {},
                                    {},
                            },
                            id("q"),
                    },
            },
            vref(id("q")));
    EXPECT_EQ(key, result_column(0));
}

TEST_F(analyze_query_expression_ordered_test, name_alias_precedes_implicit_name) {
    install_table("testing");
    trelation::graph_type graph {};
    // SELECT w, v AS w FROM testing ORDER BY w
    auto&& key = sort_key(
            graph,
            {
                    ast::query::select_column { vref(id("w")) },
                    ast::query::select_column { vref(id("v")), id("w") },
            },
            vref(id("w")));
    EXPECT_EQ(key, result_column(1));
}

TEST_F(analyze_query_expression_ordered_test, name_implicit_duplicated) {
    auto table = install_table("testing");
    trelation::graph_type graph {};
    // SELECT *, w FROM testing ORDER BY w
    auto&& key = sort_key(
            graph,
            {
                    ast::query::select_asterisk {},
                    ast::query::select_column { vref(id("w")) },
            },
            vref(id("w")));
    EXPECT_EQ(key, column_of(table, "w"));
}

TEST_F(analyze_query_expression_ordered_test, name_qualified) {
    auto table = install_table("testing");
    trelation::graph_type graph {};
    // SELECT v AS w FROM testing ORDER BY testing.w: refers to the relation
    auto&& key = sort_key(
            graph,
            { ast::query::select_column { vref(id("v")), id("w") } },
            vref(ast::name::qualified { id("testing"), id("w") }));
    EXPECT_EQ(key, column_of(table, "w"));
}

TEST_F(analyze_query_expression_ordered_test, name_in_expression) {
    auto table = install_table("testing");
    trelation::graph_type graph {};
    // SELECT v AS w FROM testing ORDER BY w || w: refers to the relation
    auto&& key = sort_key(
            graph,
            { ast::query::select_column { vref(id("v")), id("w") } },
            ast::scalar::binary_expression {
                    vref(id("w")),
                    ast::scalar::binary_operator::concatenation,
                    vref(id("w")),
            });
    auto&& binary = downcast<tscalar::binary>(key);
    EXPECT_EQ(binary.left(), column_of(table, "w"));
    EXPECT_EQ(binary.right(), column_of(table, "w"));
}

TEST_F(analyze_query_expression_ordered_test, name_without_from) {
    trelation::graph_type graph {};
    // SELECT 1 AS q ORDER BY q
    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::ordered_expression {
                    ast::query::query {
                            { ast::query::select_column { literal(number("1")), id("q") } },
                    },
                    { vref(id("q")) },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();
    EXPECT_TRUE(r.explicitly_ordered());
}

TEST_F(analyze_query_expression_ordered_test, invalid_name_ambiguous) {
    install_table("testing");
    // SELECT v AS q, w AS q FROM testing ORDER BY q
    invalid(sql_analyzer_code::column_ambiguous, ast::query::ordered_expression {
            ast::query::query {
                    {
                            ast::query::select_column { vref(id("v")), id("q") },
                            ast::query::select_column { vref(id("w")), id("q") },
                    },
                    { ast::table::table_reference { id("testing") } },
            },
            { vref(id("q")) },
    });
}

TEST_F(analyze_query_expression_ordered_test, invalid_name_alias_in_expression) {
    install_table("testing");
    // SELECT v AS q FROM testing ORDER BY q || q
    invalid(sql_analyzer_code::variable_not_found, ast::query::ordered_expression {
            ast::query::query {
                    { ast::query::select_column { vref(id("v")), id("q") } },
                    { ast::table::table_reference { id("testing") } },
            },
            {
                    ast::scalar::binary_expression {
                            vref(id("q")),
                            ast::scalar::binary_operator::concatenation,
                            vref(id("q")),
                    },
            },
    });
}

TEST_F(analyze_query_expression_ordered_test, distinct) {
    install_table("testing");
    install_table("other");
    // SELECT DISTINCT v, v || w AS q FROM testing ORDER BY <key>
    auto create = [](ast::scalar::expression&& key) {
        return ast::query::ordered_expression {
                ast::query::query {
                        ast::query::set_quantifier::distinct,
                        {
                                ast::query::select_column { vref(id("v")) },
                                ast::query::select_column { concat(vref(id("v")), vref(id("w"))), id("q") },
                        },
                        { ast::table::table_reference { id("testing") } },
                },
                { std::move(key) },
        };
    };
    // the result columns, and expressions only of them
    for (auto&& expr : {
            create(vref(id("v"))),
            create(vref(id("q"))),
            create(vref(ast::name::qualified { id("testing"), id("v") })),
            create(concat(vref(id("v")), vref(id("v")))),
            create(concat(vref(id("v")), literal(string("'x'")))),
            create(concat(concat(vref(id("v")), vref(id("w"))), vref(id("v")))),
            create(ast::scalar::subquery { select_v_where(ast::name::qualified { id("testing"), id("v") }) }),
    }) {
        trelation::graph_type graph {};
        auto r = analyze_query_expression(context(), graph, expr, main_scope_, {});
        EXPECT_TRUE(r) << expr << diagnostics();
        expect_no_error();
        clear_error();
    }
    // w is not in the result columns
    invalid(sql_analyzer_code::invalid_aggregation_column, create(vref(id("w"))));
    invalid(sql_analyzer_code::invalid_aggregation_column, create(concat(vref(id("w")), vref(id("v")))));
    invalid(sql_analyzer_code::invalid_aggregation_column, create(
            ast::scalar::subquery { select_v_where(ast::name::qualified { id("testing"), id("w") }) }));
}

TEST_F(analyze_query_expression_ordered_test, distinct_same_expression) {
    install_table("testing");
    trelation::graph_type graph {};
    // SELECT DISTINCT v || w FROM testing ORDER BY v || w: refers to the result column
    auto r = analyze_query_expression(
            context(),
            graph,
            ast::query::ordered_expression {
                    ast::query::query {
                            ast::query::set_quantifier::distinct,
                            { ast::query::select_column { concat(vref(id("v")), vref(id("w"))) } },
                            { ast::table::table_reference { id("testing") } },
                    },
                    { concat(vref(id("v")), vref(id("w"))) },
            },
            main_scope_,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    auto&& limit = downcast<trelation::intermediate::limit>(r.output().owner());
    auto&& prepare = *find_prev<trelation::project>(limit);
    ASSERT_EQ(prepare.columns().size(), 1);
    EXPECT_EQ(prepare.columns()[0].value(), vref(r.relation().columns()[0].variable()));
}

TEST_F(analyze_query_expression_ordered_test, invalid_distinct_literal) {
    install_table("testing");
    // SELECT DISTINCT 1 FROM testing ORDER BY 1: the same as without DISTINCT
    invalid(sql_analyzer_code::unsupported_feature, ast::query::ordered_expression {
            ast::query::query {
                    ast::query::set_quantifier::distinct,
                    { ast::query::select_column { literal(number("1")) } },
                    { ast::table::table_reference { id("testing") } },
            },
            { literal(number("1")) },
    });
}

TEST_F(analyze_query_expression_ordered_test, invalid_distinct_set_function) {
    install_table("testing");
    set_functions_->add(::yugawara::aggregate::declaration {
            ::yugawara::aggregate::declaration::minimum_builtin_function_id + 1,
            "count",
            ttype::int8 {},
            {},
            true,
    });
    // SELECT DISTINCT v FROM testing GROUP BY v, w ORDER BY COUNT(*)
    invalid(sql_analyzer_code::invalid_aggregation_column, ast::query::ordered_expression {
            ast::query::query {
                    ast::query::set_quantifier::distinct,
                    { ast::query::select_column { vref(id("v")) } },
                    { ast::table::table_reference { id("testing") } },
                    {},
                    ast::query::group_by_clause {
                            ast::query::grouping_column { id("v") },
                            ast::query::grouping_column { id("w") },
                    },
            },
            {
                    ast::scalar::builtin_set_function_invocation {
                            ast::scalar::builtin_set_function_kind::count,
                            {},
                            {},
                    },
            },
    });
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

TEST_F(analyze_query_expression_ordered_test, region) {
    install_table("testing");
    auto name = add_comment("v");
    auto direction = add_comment("DESC");
    auto count = add_comment("10");

    // SELECT v FROM testing ORDER BY v DESC [LIMIT 10]
    auto region = [&](bool limit) {
        trelation::graph_type graph {};
        ast::query::ordered_expression expr {
                select_v(),
                {
                        {
                                vref(id("v")),
                                {},
                                ast::common::ordering_specification::desc,
                                {},
                                name | direction,
                        },
                },
        };
        if (limit) {
            expr.fetch_first() = std::make_unique<ast::scalar::literal_expression>(number("10"), count);
        }
        auto r = analyze_query_expression(context(), graph, expr, main_scope_, {});
        EXPECT_TRUE(r) << diagnostics();
        return r.output().owner().region();
    };
    EXPECT_EQ(region(false), context().convert(name | direction));
    EXPECT_EQ(region(true), context().convert(name | count));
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
