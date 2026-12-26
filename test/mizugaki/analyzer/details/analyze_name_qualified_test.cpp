#include <mizugaki/analyzer/details/analyze_name.h>

#include <gtest/gtest.h>

#include <yugawara/binding/factory.h>

#include "test_parent.h"

namespace mizugaki::analyzer::details {

using namespace ::mizugaki::analyzer::testing;

using ::takatori::util::optional_ptr;

class analyze_name_qualified_test : public test_parent {
protected:
    template<class T>
    void invalid(T const& result, sql_analyzer_code code) {
        EXPECT_FALSE(result);
        EXPECT_TRUE(find_error(code)) << code << " <=> " << diagnostics();
        clear_error();
    }

    void invalid(declared_relation const& result, sql_analyzer_code code) {
        if (std::holds_alternative<std::monostate>(result)) {
            EXPECT_TRUE(find_error(code)) << code << " <=> " << diagnostics();
            clear_error();
        } else {
            ADD_FAILURE() << "expect is not error: " << diagnostics();
        }
    }

    void validate(std::unique_ptr<tscalar::expression> const& result, ::takatori::descriptor::variable expect) {
        if (!result) {
            ADD_FAILURE() << "expect is empty: " << diagnostics();
        } else {
            EXPECT_EQ(*result, vref(std::move(expect))) << diagnostics();
            expect_no_error();
        }
    }

    void validate(
            std::unique_ptr<tscalar::expression> const& result,
            std::shared_ptr<::yugawara::variable::declaration const> const& expect) {
        if (!result) {
            ADD_FAILURE() << "expect is empty: " << diagnostics();
        } else {
            ::yugawara::binding::factory f {};
            EXPECT_EQ(*result, vref(f(expect))) << diagnostics();
            expect_no_error();
        }
    }

    template<class T>
    void validate(declared_relation const& result, std::shared_ptr<T> const& expect) {
        if (!expect) {
            ADD_FAILURE() << "expect is empty";
            return;
        }
        if (!std::holds_alternative<std::reference_wrapper<T const>>(result)) {
            ADD_FAILURE() << diagnostics();
            return;
        }
        auto& result_value = std::get<std::reference_wrapper<T const>>(result).get();
        EXPECT_EQ(result_value, *expect) << diagnostics();
        expect_no_error();
    }

    template<class T1, class T2>
    void validate(::takatori::util::optional_ptr<T1> result, find_element_result<T2> expect) {
        if (!expect.is_found()) {
            ADD_FAILURE() << "expect is " << expect.kind();
        } else {
            EXPECT_EQ(result.get(), std::addressof(expect.value())) << diagnostics();
            expect_no_error();
        }
    }

    template<class T1, class T2>
    void validate(::takatori::util::optional_ptr<T1> result, std::shared_ptr<T2> const& expect) {
        if (!expect) {
            ADD_FAILURE() << "expect is empty";
            return;
        }
        EXPECT_EQ(result.get(), expect.get()) << diagnostics();
        expect_no_error();
    }

    template<class T1, class T2>
    void validate(std::shared_ptr<T1> const& result, std::shared_ptr<T2> const& expect) {
        if (!expect) {
            ADD_FAILURE() << "expect is empty";
            return;
        }
        if (!result) {
            ADD_FAILURE() << diagnostics();
            return;
        }
        EXPECT_EQ(*result, *expect) << diagnostics();
        expect_no_error();
    }

    template<class T1, class T2>
    void validate(std::vector<std::shared_ptr<T1>> const& result, std::shared_ptr<T2> const& expect) {
        auto iter = std::find(result.begin(), result.end(), expect);
        if (iter == result.end()) {
            ADD_FAILURE() << "expected: " << *expect << "\n" << diagnostics();
            return;
        }
        expect_no_error();
    }

    template<class T>
    void validate(
            std::optional<schema_element<T>> result,
            ::yugawara::schema::declaration const& expect_schema,
            std::shared_ptr<T> const& expect_table) {
        if (!result) {
            ADD_FAILURE() << diagnostics();
            return;
        }
        EXPECT_EQ(*result->first, expect_schema);
        EXPECT_EQ(*result->second, *expect_table);
        expect_no_error();
    }
};

TEST_F(analyze_name_qualified_test, column_variable_in_relation_info) {
    auto v = vdesc();

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({ {}, "t0", });
    relation.add(column_info { {}, v, "c0", });

    auto r = analyze_variable_name(
            context(),
            id("t0", "c0"),
            scope);
    validate(r, v);
}

TEST_F(analyze_name_qualified_test, column_variable_in_relation_info_multiple) {
    auto v0 = vdesc("v0");
    auto v1 = vdesc("v1");
    auto v2 = vdesc("v2");

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({ {}, "t0", });
    relation.add(column_info { {}, v0, "c0", });
    relation.add(column_info { {}, v1, "c1", });
    relation.add(column_info { {}, v2, "c2", });

    auto r = analyze_variable_name(
            context(),
            id("t0", "c1"),
            scope);
    validate(r, v1);
}

TEST_F(analyze_name_qualified_test, column_variable_in_relation_info_missing) {
    auto v0 = vdesc("v0");
    auto v1 = vdesc("v1");
    auto v2 = vdesc("v2");

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({ {}, "t0", });
    relation.add(column_info { {}, v0, "c0", });
    relation.add(column_info { {}, v1, "c1", });
    relation.add(column_info { {}, v2, "c2", });

    auto r = analyze_variable_name(
            context(),
            id("t0", "MISSING"),
            scope);
    invalid(r, diagnostic_code::column_not_found);
}

TEST_F(analyze_name_qualified_test, column_variable_in_relation_info_ambiguous) {
    auto v0 = vdesc("v0");
    auto v1 = vdesc("v1");
    auto v2 = vdesc("v2");

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({ {}, "t0", });
    relation.add(column_info { {}, v0, "c0", });
    relation.add(column_info { {}, v1, "c1", });
    relation.add(column_info { {}, v2, "c0", });

    auto r = analyze_variable_name(
            context(),
            id("t0", "c0"),
            scope);
    invalid(r, diagnostic_code::column_ambiguous);
}

TEST_F(analyze_name_qualified_test, column_variable_in_relation_info_inaccessible) {
    auto v0 = vdesc("v0");
    auto v1 = vdesc("v1");
    auto v2 = vdesc("v2");

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({ {}, "t0", });
    relation.add(column_info { {}, v0, "c0", });
    relation.add(column_info { {}, v1, "c1", false, false, });
    relation.add(column_info { {}, v2, "c2", });

    auto r = analyze_variable_name(
            context(),
            id("t0", "c1"),
            scope);
    invalid(r, diagnostic_code::column_not_found);
}

TEST_F(analyze_name_qualified_test, column_variable_in_relation_info_not_exported) {
    auto v0 = vdesc("v0");
    auto v1 = vdesc("v1");
    auto v2 = vdesc("v2");

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({ {}, "t0", });
    relation.add(column_info { {}, v0, "c0", });
    relation.add(column_info { {}, v1, "c1", false, });
    relation.add(column_info { {}, v2, "c2", });

    // NOTE: not exported columns (e.g. hidden by JOIN USING) are still available via qualified names
    auto r = analyze_variable_name(
            context(),
            id("t0", "c1"),
            scope);
    validate(r, v1);
}

TEST_F(analyze_name_qualified_test, column_variable_in_relation_info_ambiguous_inaccessible) {
    auto v0 = vdesc("v0");
    auto v1 = vdesc("v1");
    auto v2 = vdesc("v2");

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({ {}, "t0", });
    relation.add(column_info { {}, v0, "c0", false, false, });
    relation.add(column_info { {}, v1, "c1", });
    relation.add(column_info { {}, v2, "c0", true, });

    auto r = analyze_variable_name(
            context(),
            id("t0", "c0"),
            scope);
    validate(r, v2);
}

TEST_F(analyze_name_qualified_test, column_variable_in_relation_info_missing_qualifier) {
    auto v = vdesc();

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({ {}, "r0", });
    relation.add(column_info { {}, v, "c0", });

    auto r = analyze_variable_name(
            context(),
            id("MISSING", "c0"),
            scope);
    invalid(r, diagnostic_code::symbol_not_found);
}

TEST_F(analyze_name_qualified_test, column_variable_in_relation_info_ambiguous_qualifier) {
    auto v = vdesc();

    query_scope query {};
    name_scope scope { query };
    auto&& r0 = scope.add({ {}, "r0", });
    r0.add(column_info { {}, v, "c0", });
    auto&& r1 = scope.add({ {}, "r0", });
    r1.add(column_info { {}, v, "c1", });

    auto r = analyze_variable_name(
            context(),
            id("r0", "c0"),
            scope);
    invalid(r, diagnostic_code::relation_ambiguous);
}

TEST_F(analyze_name_qualified_test, column_variable_in_relation_info_parent) {
    auto v = vdesc();

    query_scope main {};
    name_scope parent { main };
    auto&& relation = parent.add({ {}, "t0", });
    relation.add(column_info { {}, v, "c0", });

    query_scope subquery { main, query_scope_kind::correlated };
    name_scope scope { subquery, parent };

    auto r = analyze_variable_name(
            context(),
            id("t0", "c0"),
            scope);

    ASSERT_EQ(main.list_parameters().size(), 0);
    ASSERT_EQ(subquery.list_parameters().size(), 1);
    EXPECT_EQ(std::get<0>(subquery.list_parameters()[0]), v);
    auto&& p = std::get<1>(subquery.list_parameters()[0]);

    validate(r, p);
}

TEST_F(analyze_name_qualified_test, column_variable_in_nested_scopes_in_query) {
    auto v = vdesc();

    query_scope query {};
    name_scope parent { query };
    auto&& relation = parent.add({ {}, "t0", });
    relation.add(column_info { {}, v, "c0", });

    name_scope scope { query, parent };

    auto r = analyze_variable_name(
            context(),
            id("t0", "c0"),
            scope);
    validate(r, v);
    EXPECT_EQ(query.list_parameters().size(), 0);
}

TEST_F(analyze_name_qualified_test, column_variable_in_nested_subqueries) {
    /*
     * SELECT (
     *    SELECT *
     *    FROM (
     *        VALUES(t0.c) -- here
     *    ) AS t1(c)
     * )
     * FROM .. AS t0(c)
     */
    auto v = vdesc();

    query_scope main {};
    name_scope main_names { main };
    auto&& relation = main_names.add({ {}, "t0", });
    relation.add(column_info { {}, v, "c", });

    query_scope scalar_subquery { main, query_scope_kind::correlated };
    name_scope scalar_subquery_names { scalar_subquery, main_names };

    // NOTE: relation subqueries belong to the enclosing query
    name_scope relation_subquery_names { scalar_subquery, scalar_subquery_names };

    auto r = analyze_variable_name(
            context(),
            id("t0", "c"),
            relation_subquery_names);

    ASSERT_EQ(main.list_parameters().size(), 0);
    ASSERT_EQ(scalar_subquery.list_parameters().size(), 1);
    EXPECT_EQ(std::get<0>(scalar_subquery.list_parameters()[0]), v);
    auto&& p = std::get<1>(scalar_subquery.list_parameters()[0]);

    validate(r, p);
}

TEST_F(analyze_name_qualified_test, schema_variable_in_schema_decl) {
    auto sv0 = std::make_shared<::yugawara::variable::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, {}, sv0, });
    auto x0 = sv0->add({ "x0", ttype::int8 {} });

    query_scope query {};
    name_scope scope { query };
    auto r = analyze_variable_name(
            context(),
            id("s0", "x0"),
            scope);
    validate(r, x0);
}

TEST_F(analyze_name_qualified_test, schema_variable_in_schema_decl_multiple_variables) {
    auto sv0 = std::make_shared<::yugawara::variable::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, {}, sv0, });
    auto x0 = sv0->add({ "x0", ttype::int8 {} });
    auto x1 = sv0->add({ "x1", ttype::int8 {} });
    auto x2 = sv0->add({ "x2", ttype::int8 {} });

    query_scope query {};
    name_scope scope { query };
    auto r = analyze_variable_name(
            context(),
            id("s0", "x1"),
            scope);
    validate(r, x1);
}

TEST_F(analyze_name_qualified_test, schema_variable_in_schema_decl_missing) {
    auto sv0 = std::make_shared<::yugawara::variable::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, {}, sv0, });
    auto x0 = sv0->add({ "x0", ttype::int8 {} });
    auto x1 = sv0->add({ "x1", ttype::int8 {} });
    auto x2 = sv0->add({ "x2", ttype::int8 {} });

    query_scope query {};
    name_scope scope { query };
    auto r = analyze_variable_name(
            context(),
            id("s0", "MISSING"),
            scope);
    invalid(r, sql_analyzer_code::variable_not_found);
}

TEST_F(analyze_name_qualified_test, relation_info_in_schema_decl) {
    auto ss0 = std::make_shared<::yugawara::storage::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, ss0, });
    auto t0 = ss0->add_table({ "t0", {} });

    query_scope query {};
    name_scope scope { query };
    scope.add({ *t0 });

    auto r = analyze_relation_info_name(
            context(),
            id("s0", "t0"),
            scope);
    validate(r, scope.find("t0"));
}

TEST_F(analyze_name_qualified_test, relation_info_in_schema_decl_multiple) {
    auto ss0 = std::make_shared<::yugawara::storage::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, ss0, });
    auto t0 = ss0->add_table({ "t0", {} });
    auto t1 = ss0->add_table({ "t1", {} });
    auto t2 = ss0->add_table({ "t2", {} });

    query_scope query {};
    name_scope scope { query };
    scope.add({ *t0 });
    scope.add({ *t1 });
    scope.add({ *t2 });

    auto r = analyze_relation_info_name(
            context(),
            id("s0", "t1"),
            scope);
    validate(r, scope.find("t1"));
}

TEST_F(analyze_name_qualified_test, relation_info_in_schema_decl_not_in_scope) {
    auto ss0 = std::make_shared<::yugawara::storage::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, ss0, });
    auto t0 = ss0->add_table({ "t0", {} });
    auto t1 = ss0->add_table({ "t1", {} });
    auto t2 = ss0->add_table({ "t2", {} });

    query_scope query {};
    name_scope scope { query };
    auto r = analyze_relation_info_name(
            context(),
            id("s0", "t1"),
            scope);
    invalid(r, sql_analyzer_code::table_not_found);
}

TEST_F(analyze_name_qualified_test, relation_info_in_schema_decl_not_in_schema) {
    auto ss0 = std::make_shared<::yugawara::storage::configurable_provider>();
    auto t0 = ss0->add_table({ "t0", {} });
    auto t1 = ss0->add_table({ "t1", {} });
    auto t2 = ss0->add_table({ "t2", {} });

    auto s0 = schemas_->add({ "s0", {}, });

    query_scope query {};
    name_scope scope { query };
    scope.add({ *t0 });
    scope.add({ *t1 });
    scope.add({ *t2 });

    auto r = analyze_relation_info_name(
            context(),
            id("s0", "t1"),
            scope);
    invalid(r, sql_analyzer_code::table_not_found);
}

TEST_F(analyze_name_qualified_test, relation_decl_in_schema_decl) {
    auto ss0 = std::make_shared<::yugawara::storage::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, ss0, });
    auto t0 = ss0->add_table({ "t0", {} });

    query_scope query {};
    name_scope scope { query };
    auto r = analyze_relation_name(
            context(),
            id("s0", "T0"),
            scope);
    validate(r, t0);
}

TEST_F(analyze_name_qualified_test, relation_decl_in_schema_decl_multiple) {
    auto ss0 = std::make_shared<::yugawara::storage::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, ss0, });
    auto t0 = ss0->add_table({ "t0", {} });
    auto t1 = ss0->add_table({ "t1", {} });
    auto t2 = ss0->add_table({ "t2", {} });

    query_scope query {};
    name_scope scope { query };
    auto r = analyze_relation_name(
            context(),
            id("s0", "t1"),
            scope);
    validate(r, t1);
}

TEST_F(analyze_name_qualified_test, relation_decl_in_schema_decl_missing) {
    auto ss0 = std::make_shared<::yugawara::storage::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, ss0, });
    auto t0 = ss0->add_table({ "t0", {} });
    auto t1 = ss0->add_table({ "t1", {} });
    auto t2 = ss0->add_table({ "t2", {} });

    query_scope query {};
    name_scope scope { query };
    auto r = analyze_relation_name(
            context(),
            id("s0", "MISSING"),
            scope);
    invalid(r, sql_analyzer_code::table_not_found);
}

TEST_F(analyze_name_qualified_test, function_decl_in_schema_decl) {
    auto fs0 = std::make_shared<::yugawara::function::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, {}, {}, fs0, });

    auto f0 = fs0->add({
            ::yugawara::function::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {
                    ttype::int8 {},
            },
    });

    auto r = analyze_function_name(
            context(),
            id("s0", "f"),
            1);
    EXPECT_EQ(r.size(), 1);
    validate(r, f0);

    auto as = analyze_aggregation_name(
            context(),
            id("s0", "f"),
            1);
    EXPECT_EQ(as.size(), 0);
}

TEST_F(analyze_name_qualified_test, function_decl_in_schema_decl_multiple) {
    auto fs0 = std::make_shared<::yugawara::function::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, {}, {}, fs0, });

    auto f0 = fs0->add({
            ::yugawara::function::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {
                    ttype::int8 {},
            },
    });
    auto f1 = fs0->add({
            ::yugawara::function::declaration::minimum_user_function_id + 2,
            "f",
            ttype::int8 {},
            {
                    ttype::character { ttype::varying, {} },
            },
    });
    auto f2 = fs0->add({
            ::yugawara::function::declaration::minimum_user_function_id + 3,
            "f",
            ttype::int8 {},
            {
                    ttype::octet { ttype::varying, {} },
            },
    });

    auto r = analyze_function_name(
            context(),
            id("s0", "f"),
            1);
    EXPECT_EQ(r.size(), 3);
    validate(r, f0);
    validate(r, f1);
    validate(r, f2);
}

TEST_F(analyze_name_qualified_test, function_decl_in_schema_decl_missing) {
    auto fs0 = std::make_shared<::yugawara::function::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, {}, {}, fs0, });

    fs0->add({
            ::yugawara::function::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {
                    ttype::int8 {},
            },
    });

    auto r = analyze_function_name(
            context(),
            id("s0", "g"),
            1);
    EXPECT_EQ(r.size(), 0);
}

TEST_F(analyze_name_qualified_test, aggregation_decl_in_schema_decl) {
    auto fs0 = std::make_shared<::yugawara::aggregate::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, {}, {}, {}, fs0, });

    auto f0 = fs0->add({
            ::yugawara::aggregate::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {
                    ttype::int8 {},
            },
    });

    auto r = analyze_aggregation_name(
            context(),
            id("s0", "f"),
            1);
    EXPECT_EQ(r.size(), 1);
    validate(r, f0);

    auto as = analyze_function_name(
            context(),
            id("s0", "f"),
            1);
    EXPECT_EQ(as.size(), 0);
}

TEST_F(analyze_name_qualified_test, aggregation_decl_in_schema_decl_multiple) {
    auto fs0 = std::make_shared<::yugawara::aggregate::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, {}, {}, {}, fs0, });

    auto f0 = fs0->add({
            ::yugawara::aggregate::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {
                    ttype::int8 {},
            },
    });
    auto f1 = fs0->add({
            ::yugawara::aggregate::declaration::minimum_user_function_id + 2,
            "f",
            ttype::int8 {},
            {
                    ttype::character { ttype::varying, {} },
            },
    });
    auto f2 = fs0->add({
            ::yugawara::aggregate::declaration::minimum_user_function_id + 3,
            "f",
            ttype::int8 {},
            {
                    ttype::octet { ttype::varying, {} },
            },
    });

    auto r = analyze_aggregation_name(
            context(),
            id("s0", "f"),
            1);
    EXPECT_EQ(r.size(), 3);
    validate(r, f0);
    validate(r, f1);
    validate(r, f2);
}

TEST_F(analyze_name_qualified_test, aggregation_decl_in_schema_decl_missing) {
    auto fs0 = std::make_shared<::yugawara::aggregate::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, {}, {}, {}, fs0, });

    fs0->add({
            ::yugawara::aggregate::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {
                    ttype::int8 {},
            },
    });

    auto r = analyze_aggregation_name(
            context(),
            id("s0", "g"),
            1);
    EXPECT_EQ(r.size(), 0);
}

TEST_F(analyze_name_qualified_test, table_decl_in_schema_decl) {
    auto ss0 = std::make_shared<::yugawara::storage::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, ss0, });
    auto t0 = ss0->add_table({ "t0", {} });

    auto r = analyze_table_name(
            context(),
            id("s0", "T0"));
    validate(r, *s0, t0);
}

TEST_F(analyze_name_qualified_test, table_decl_in_schema_decl_multiple) {
    auto ss0 = std::make_shared<::yugawara::storage::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, ss0, });
    auto t0 = ss0->add_table({ "t0", {} });
    auto t1 = ss0->add_table({ "t1", {} });
    auto t2 = ss0->add_table({ "t2", {} });

    auto r = analyze_table_name(
            context(),
            id("s0", "t1"));
    validate(r, *s0, t1);
}

TEST_F(analyze_name_qualified_test, table_decl_in_schema_decl_missing) {
    auto ss0 = std::make_shared<::yugawara::storage::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, ss0, });
    auto t0 = ss0->add_table({ "t0", {} });
    auto t1 = ss0->add_table({ "t1", {} });
    auto t2 = ss0->add_table({ "t2", {} });

    auto r = analyze_table_name(
            context(),
            id("s0", "MISSING"));
    invalid(r, sql_analyzer_code::table_not_found);
}

TEST_F(analyze_name_qualified_test, index_decl_in_schema_decl) {
    auto ss0 = std::make_shared<::yugawara::storage::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, ss0, });
    auto t0 = ss0->add_table({ "t0", {} });
    auto i0 = ss0->add_index({ t0, "i0" });

    auto r = analyze_index_name(
            context(),
            id("s0", "I0"));
    validate(r, *s0, i0);
}

TEST_F(analyze_name_qualified_test, index_decl_in_schema_decl_multiple) {
    auto ss0 = std::make_shared<::yugawara::storage::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, ss0, });
    auto t0 = ss0->add_table({ "t0", {} });
    auto i0 = ss0->add_index({ t0, "i0" });
    auto i1 = ss0->add_index({ t0, "i1" });
    auto i2 = ss0->add_index({ t0, "i2" });

    auto r = analyze_index_name(
            context(),
            id("s0", "i1"));
    validate(r, *s0, i1);
}

TEST_F(analyze_name_qualified_test, index_decl_in_schema_decl_missing) {
    auto ss0 = std::make_shared<::yugawara::storage::configurable_provider>();
    auto s0 = schemas_->add({ "s0", {}, ss0, });
    auto t0 = ss0->add_table({ "t0", {} });
    auto i0 = ss0->add_index({ t0, "i0" });
    auto i1 = ss0->add_index({ t0, "i1" });
    auto i2 = ss0->add_index({ t0, "i2" });

    auto r = analyze_index_name(
            context(),
            id("s0", "MISSING"));
    invalid(r, sql_analyzer_code::index_not_found);
}

TEST_F(analyze_name_qualified_test, schema_in_catalog) {
    auto s0 = schemas_->add({ "s0" });

    auto r = analyze_schema_name(
            context(),
            id(catalog_->name(), "s0"));
    validate(r, s0);
}

TEST_F(analyze_name_qualified_test, schema_in_catalog_multiple) {
    auto s0 = schemas_->add({ "s0" });
    auto s1 = schemas_->add({ "s1" });
    auto s2 = schemas_->add({ "s2" });

    auto r = analyze_schema_name(
            context(),
            id(catalog_->name(), "s1"));
    validate(r, s1);
}

TEST_F(analyze_name_qualified_test, schema_in_catalog_missing) {
    auto s0 = schemas_->add({ "s0" });
    auto s1 = schemas_->add({ "s1" });
    auto s2 = schemas_->add({ "s2" });

    auto r = analyze_schema_name(
            context(),
            id(catalog_->name(), "MISSING"));
    invalid(r, sql_analyzer_code::schema_not_found);
}

TEST_F(analyze_name_qualified_test, schema_in_catalog_missing_catalog) {
    auto s0 = schemas_->add({ "s0" });
    auto s1 = schemas_->add({ "s1" });
    auto s2 = schemas_->add({ "s2" });

    auto r = analyze_schema_name(
            context(),
            id("MISSING", "s0"));
    invalid(r, sql_analyzer_code::catalog_not_found);
}

TEST_F(analyze_name_qualified_test, schema_in_external_catalog) {
    auto rs = std::make_shared<::yugawara::schema::configurable_provider>();
    auto rs0 = rs->add({ "s0" });
    options_.external_catalogs().emplace_back(std::make_shared<::yugawara::schema::catalog>("remote", std::nullopt, rs));

    auto r = analyze_schema_name(
            context(),
            id("remote", "s0"));
    validate(r, rs0);
}

TEST_F(analyze_name_qualified_test, schema_in_external_catalog_multiple) {
    auto rs0 = std::make_shared<::yugawara::schema::configurable_provider>();
    auto rs1 = std::make_shared<::yugawara::schema::configurable_provider>();
    auto rs2 = std::make_shared<::yugawara::schema::configurable_provider>();
    rs0->add({ "s0" });
    auto s1 = rs1->add({ "s0" });
    rs2->add({ "s0" });
    options_.external_catalogs().emplace_back(std::make_shared<::yugawara::schema::catalog>("r0", std::nullopt, rs0));
    options_.external_catalogs().emplace_back(std::make_shared<::yugawara::schema::catalog>("r1", std::nullopt, rs1));
    options_.external_catalogs().emplace_back(std::make_shared<::yugawara::schema::catalog>("r2", std::nullopt, rs2));

    auto r = analyze_schema_name(
            context(),
            id("r1", "s0"));
    ASSERT_TRUE(r) << diagnostics();
    EXPECT_EQ(r.get(), s1.get());
    expect_no_error();
}

TEST_F(analyze_name_qualified_test, schema_in_external_catalog_missing_catalog) {
    auto rs = std::make_shared<::yugawara::schema::configurable_provider>();
    rs->add({ "s0" });
    options_.external_catalogs().emplace_back(std::make_shared<::yugawara::schema::catalog>("remote", std::nullopt, rs));

    auto r = analyze_schema_name(
            context(),
            id("MISSING", "s0"));
    invalid(r, sql_analyzer_code::catalog_not_found);
}

TEST_F(analyze_name_qualified_test, table_decl_in_external_catalog) {
    auto rss = std::make_shared<::yugawara::storage::configurable_provider>();
    auto rs = std::make_shared<::yugawara::schema::configurable_provider>();
    auto rs0 = rs->add({ "public", {}, rss, });
    auto rt0 = rss->add_table({ "t0", {} });
    options_.external_catalogs().emplace_back(std::make_shared<::yugawara::schema::catalog>("remote", std::nullopt, rs));

    auto r = analyze_table_name(
            context(),
            id("remote", "public", "t0"));
    ASSERT_TRUE(r) << diagnostics();
    // the declarations in the external catalog must be used as is
    EXPECT_EQ(r->first.get(), rs0.get());
    EXPECT_EQ(r->second.get(), rt0.get());
    expect_no_error();
}

TEST_F(analyze_name_qualified_test, table_decl_in_external_catalog_not_qualified) {
    auto rss = std::make_shared<::yugawara::storage::configurable_provider>();
    auto rs = std::make_shared<::yugawara::schema::configurable_provider>();
    rs->add({ "public", {}, rss, });
    rss->add_table({ "t0", {} });
    options_.external_catalogs().emplace_back(std::make_shared<::yugawara::schema::catalog>("remote", std::nullopt, rs));

    // names without catalog names are not resolved in external catalogs
    auto r = analyze_table_name(
            context(),
            id("t0"));
    invalid(r, sql_analyzer_code::table_not_found);
}

TEST_F(analyze_name_qualified_test, table_decl_in_external_catalog_schema_qualified) {
    auto rss = std::make_shared<::yugawara::storage::configurable_provider>();
    auto rs = std::make_shared<::yugawara::schema::configurable_provider>();
    rs->add({ "public", {}, rss, });
    rss->add_table({ "t0", {} });
    options_.external_catalogs().emplace_back(std::make_shared<::yugawara::schema::catalog>("remote", std::nullopt, rs));

    // names without catalog names are not resolved in external catalogs
    auto r = analyze_table_name(
            context(),
            id("public", "t0"));
    invalid(r, sql_analyzer_code::table_not_found);
}

TEST_F(analyze_name_qualified_test, column_variable_in_external_catalog) {
    auto rss = std::make_shared<::yugawara::storage::configurable_provider>();
    auto rs = std::make_shared<::yugawara::schema::configurable_provider>();
    rs->add({ "public", {}, rss, });
    auto rt0 = rss->add_table({ "t0", {} });
    options_.external_catalogs().emplace_back(std::make_shared<::yugawara::schema::catalog>("remote", std::nullopt, rs));

    auto v = vdesc();
    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({ *rt0 });
    relation.add(column_info { {}, v, "c0", });

    auto r = analyze_variable_name(
            context(),
            id("remote", "public", "t0", "c0"),
            scope);
    validate(r, v);
}

} // namespace mizugaki::analyzer::details
