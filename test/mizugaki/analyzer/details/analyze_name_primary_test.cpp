#include <mizugaki/analyzer/details/analyze_name.h>

#include <gtest/gtest.h>

#include <takatori/relation/values.h>

#include "test_parent.h"

namespace mizugaki::analyzer::details {

using namespace ::mizugaki::analyzer::testing;

using ::takatori::util::optional_ptr;

class analyze_name_primary_test : public test_parent {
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

    template<class T1, class T2>
    void validate(::takatori::util::optional_ptr<T1> result, find_element_result<T2> expect) {
        if (!expect.is_found()) {
            ADD_FAILURE() << "expect is " << expect.kind();
        } else {
            EXPECT_EQ(result.get(), std::addressof(expect.value())) << diagnostics();
            expect_no_error();
        }
    }

    template<class T>
    void validate(declared_relation const& result, std::shared_ptr<T> const& expect) {
        if (!expect) {
            ADD_FAILURE() << "expect is empty";
            return;
        }
        if (auto v = std::get_if<std::reference_wrapper<T const>>(&result)) {
            EXPECT_EQ(&v->get(), expect.get()) << diagnostics();
            expect_no_error();
            return;
        }
        ADD_FAILURE() << diagnostics();
    }

    void validate(declared_relation const& result, std::shared_ptr<query_info> const& expect) {
        if (!expect) {
            ADD_FAILURE() << "expect is empty";
            return;
        }
        if (auto v = std::get_if<std::shared_ptr<query_info const>>(&result)) {
            EXPECT_EQ(v->get(), expect.get()) << diagnostics();
            expect_no_error();
            return;
        }
        ADD_FAILURE() << diagnostics();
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

TEST_F(analyze_name_primary_test, column_variable) {
    auto v = vdesc();

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({});
    relation.add({ {}, v, "c0", });

    auto r = analyze_variable_name(
            context(),
            id("c0"),
            scope);
    validate(r, v);
}

TEST_F(analyze_name_primary_test, column_variable_missing_variable) {
    query_scope query {};
    name_scope scope { query };
    auto r = analyze_variable_name(
            context(),
            id("c0"),
            scope);
    invalid(r, diagnostic_code::variable_not_found);
}

TEST_F(analyze_name_primary_test, column_variable_multiple_variables) {
    auto v0 = vdesc();
    auto v1 = vdesc();
    auto v2 = vdesc();

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({});
    relation.add({ {}, v0, "c0", });
    relation.add({ {}, v1, "c1", });
    relation.add({ {}, v2, "c2", });

    auto r = analyze_variable_name(
            context(),
            id("c1"),
            scope);
    validate(r, v1);
}

TEST_F(analyze_name_primary_test, column_variable_primary_relations) {
    auto v0 = vdesc();
    auto v1 = vdesc();
    auto v2 = vdesc();

    query_scope query {};
    name_scope scope { query };
    scope.add({ {}, "r0" });
    scope.add({ {}, "r1" });
    scope.add({ {}, "r2" });
    auto&& r0 = *scope.find("r0");
    auto&& r1 = *scope.find("r1");
    auto&& r2 = *scope.find("r2");

    r0.add({ {}, v0, "c0", });
    r1.add({ {}, v1, "c1", });
    r2.add({ {}, v2, "c2", });

    auto r = analyze_variable_name(
            context(),
            id("c1"),
            scope);
    validate(r, v1);
}

TEST_F(analyze_name_primary_test, column_variable_ambiguous_in_relation) {
    auto v0 = vdesc();
    auto v1 = vdesc();
    auto v2 = vdesc();

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({});
    relation.add({ {}, v0, "c0", });
    relation.add({ {}, v1, "c1", });
    relation.add({ {}, v2, "c0", });

    auto r0 = analyze_variable_name(
            context(),
            id("c0"),
            scope);
    invalid(r0, diagnostic_code::column_ambiguous);

    auto r1 = analyze_variable_name(
            context(),
            id("c1"),
            scope);
    validate(r1, v1);
}

TEST_F(analyze_name_primary_test, column_variable_ambiguous_over_relation) {
    auto v0 = vdesc();
    auto v1 = vdesc();
    auto v2 = vdesc();

    query_scope query {};
    name_scope scope { query };
    scope.reserve(3);
    auto&& q0 = scope.add({ {}, "r0" });
    auto&& q1 = scope.add({ {}, "r1" });
    auto&& q2 = scope.add({ {}, "r2" });
    q0.add({ {}, v0, "c0", });
    q1.add({ {}, v1, "c1", });
    q2.add({ {}, v2, "c0", });

    auto r0 = analyze_variable_name(
            context(),
            id("c0"),
            scope);
    invalid(r0, diagnostic_code::column_ambiguous);

    auto r1 = analyze_variable_name(
            context(),
            id("c1"),
            scope);
    validate(r1, v1);
}

TEST_F(analyze_name_primary_test, column_variable_ambiguous_but_unique_exported) {
    auto v0 = vdesc();
    auto v1 = vdesc();
    auto v2 = vdesc();

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({});
    relation.add({ {}, v0, "c0", false, });
    relation.add({ {}, v1, "c0", true, });
    relation.add({ {}, v2, "c0", false, });

    auto r = analyze_variable_name(
            context(),
            id("c0"),
            scope);
    validate(r, v1);
}

TEST_F(analyze_name_primary_test, column_variable_not_exported) {
    auto v = vdesc();

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({});
    relation.add({ {}, v, "c0", false, });

    auto r = analyze_variable_name(
            context(),
            id("c0"),
            scope);
    invalid(r, diagnostic_code::variable_not_found);
}

TEST_F(analyze_name_primary_test, column_variable_parameter) {
    auto v = vdesc();

    query_scope main {};
    name_scope parent { main };
    auto&& relation = parent.add({});
    relation.add({ {}, v, "c0", });

    query_scope subquery { main, query_scope_kind::correlated };
    name_scope scope { subquery, parent };

    auto r = analyze_variable_name(
            context(),
            id("c0"),
            scope);

    ASSERT_EQ(main.list_parameters().size(), 0);
    ASSERT_EQ(subquery.list_parameters().size(), 1);
    EXPECT_EQ(std::get<0>(subquery.list_parameters()[0]), v);
    auto&& p = std::get<1>(subquery.list_parameters()[0]);

    validate(r, p);
}

TEST_F(analyze_name_primary_test, column_variable_parameter_nested) {
    auto v = vdesc();

    query_scope main {};
    name_scope ancestor { main };
    auto&& relation = ancestor.add({});
    relation.add({ {}, v, "c0", });

    name_scope parent { main, ancestor };

    query_scope subquery { main, query_scope_kind::correlated };
    name_scope scope { subquery, parent };

    auto r = analyze_variable_name(
            context(),
            id("c0"),
            scope);

    ASSERT_EQ(main.list_parameters().size(), 0);
    ASSERT_EQ(subquery.list_parameters().size(), 1);
    EXPECT_EQ(std::get<0>(subquery.list_parameters()[0]), v);
    auto&& p = std::get<1>(subquery.list_parameters()[0]);

    validate(r, p);
}

TEST_F(analyze_name_primary_test, column_variable_parameter_nested_queries) {
    auto v = vdesc();

    query_scope main {};
    name_scope ancestor { main };
    auto&& relation = ancestor.add({});
    relation.add({ {}, v, "c0", });

    query_scope outer { main, query_scope_kind::correlated };
    name_scope parent { outer, ancestor };

    query_scope inner { outer, query_scope_kind::correlated };
    name_scope scope { inner, parent };

    auto r = analyze_variable_name(
            context(),
            id("c0"),
            scope);

    // main -> outer -> inner
    ASSERT_EQ(main.list_parameters().size(), 0);

    ASSERT_EQ(outer.list_parameters().size(), 1);
    EXPECT_EQ(std::get<0>(outer.list_parameters()[0]), v);
    auto&& p0 = std::get<1>(outer.list_parameters()[0]);

    ASSERT_EQ(inner.list_parameters().size(), 1);
    EXPECT_EQ(std::get<0>(inner.list_parameters()[0]), p0);
    auto&& p1 = std::get<1>(inner.list_parameters()[0]);

    validate(r, p1);
}

TEST_F(analyze_name_primary_test, column_variable_independent_query) {
    auto v = vdesc();

    query_scope main {};
    name_scope ancestor { main };
    auto&& relation = ancestor.add({});
    relation.add({ {}, v, "c0", });

    query_scope independent { main, query_scope_kind::independent };
    name_scope parent { independent, ancestor };

    query_scope subquery { independent, query_scope_kind::correlated };
    name_scope scope { subquery, parent };

    auto r = analyze_variable_name(
            context(),
            id("c0"),
            scope);

    invalid(r, diagnostic_code::variable_not_found);
}

TEST_F(analyze_name_primary_test, column_variable_parameter_in_independent_query) {
    auto v = vdesc();

    query_scope main {};
    name_scope ancestor { main };

    query_scope independent { main, query_scope_kind::independent };
    name_scope parent { independent, ancestor };
    auto&& relation = parent.add({});
    relation.add({ {}, v, "c0", });

    query_scope subquery { independent, query_scope_kind::correlated };
    name_scope scope { subquery, parent };

    auto r = analyze_variable_name(
            context(),
            id("c0"),
            scope);

    // the variable is available because it is declared in the independent query, not out of it
    ASSERT_EQ(subquery.list_parameters().size(), 1);
    EXPECT_EQ(std::get<0>(subquery.list_parameters()[0]), v);
    auto&& p = std::get<1>(subquery.list_parameters()[0]);

    validate(r, p);
}

TEST_F(analyze_name_primary_test, column_variable_nested_scopes_in_query) {
    auto v0 = vdesc();
    auto v1 = vdesc();
    auto v2 = vdesc();

    query_scope query {};
    name_scope parent { query };
    auto&& r0 = parent.add({});
    r0.add({ {}, v0, "c0", });
    r0.add({ {}, v1, "c1", });

    name_scope scope { query, parent };
    auto&& r1 = scope.add({});
    r1.add({ {}, v2, "c0", });

    // the inner scope hides the outer one
    validate(analyze_variable_name(context(), id("c0"), scope), v2);
    // or, the outer one is still available without query parameters
    validate(analyze_variable_name(context(), id("c1"), scope), v1);
    EXPECT_EQ(query.list_parameters().size(), 0);
}

TEST_F(analyze_name_primary_test, schema_variable) {
    auto sv0 = std::make_shared<::yugawara::variable::configurable_provider>();
    ::yugawara::schema::declaration s0 { "s0", {}, {}, sv0, };
    search_path_->elements().emplace_back(&s0);

    auto x0 = sv0->add({ "x0", ttype::int8 {} });

    query_scope query {};
    name_scope scope { query };
    auto r = analyze_variable_name(
            context(),
            id("x0"),
            scope);
    validate(r, x0);
}

TEST_F(analyze_name_primary_test, schema_variable_multiple_variables) {
    auto sv0 = std::make_shared<::yugawara::variable::configurable_provider>();
    ::yugawara::schema::declaration s0 { "s0", {}, {}, sv0, };
    search_path_->elements().emplace_back(&s0);

    auto x0 = sv0->add({ "x0", ttype::int8 {} });
    auto x1 = sv0->add({ "x1", ttype::int8 {} });
    auto x2 = sv0->add({ "x2", ttype::int8 {} });

    query_scope query {};
    name_scope scope { query };
    auto r = analyze_variable_name(
            context(),
            id("x1"),
            scope);
    validate(r, x1);
}

TEST_F(analyze_name_primary_test, schema_variable_multiple_schemas) {
    auto sv0 = std::make_shared<::yugawara::variable::configurable_provider>();
    auto sv1 = std::make_shared<::yugawara::variable::configurable_provider>();
    auto sv2 = std::make_shared<::yugawara::variable::configurable_provider>();

    ::yugawara::schema::declaration s0 { "s0", {}, {}, sv0, };
    ::yugawara::schema::declaration s1 { "s1", {}, {}, sv1, };
    ::yugawara::schema::declaration s2 { "s2", {}, {}, sv2, };

    search_path_->elements().emplace_back(&s0);
    search_path_->elements().emplace_back(&s1);
    search_path_->elements().emplace_back(&s2);

    auto x0 = sv0->add({ "x0", ttype::int8 {} });
    auto x1 = sv1->add({ "x1", ttype::int8 {} });
    auto x2 = sv2->add({ "x2", ttype::int8 {} });

    query_scope query {};
    name_scope scope { query };
    auto r = analyze_variable_name(
            context(),
            id("x1"),
            scope);
    validate(r, x1);
}

TEST_F(analyze_name_primary_test, schema_variable_multiple_schemas_override) {
    auto sv0 = std::make_shared<::yugawara::variable::configurable_provider>();
    auto sv1 = std::make_shared<::yugawara::variable::configurable_provider>();
    auto sv2 = std::make_shared<::yugawara::variable::configurable_provider>();

    ::yugawara::schema::declaration s0 { "s0", {}, {}, sv0, };
    ::yugawara::schema::declaration s1 { "s1", {}, {}, sv1, };
    ::yugawara::schema::declaration s2 { "s2", {}, {}, sv2, };

    search_path_->elements().emplace_back(&s0);
    search_path_->elements().emplace_back(&s1);
    search_path_->elements().emplace_back(&s2);

    auto x0 = sv0->add({ "x0", ttype::int8 {} });
    auto x1 = sv1->add({ "x1", ttype::int8 {} });
    auto x2 = sv2->add({ "x1", ttype::int8 {} });

    query_scope query {};
    name_scope scope { query };
    auto r = analyze_variable_name(
            context(),
            id("x1"),
            scope);
    validate(r, x1);
}

TEST_F(analyze_name_primary_test, relation_info_relation) {
    auto t = storages_->add_table({ "t", {} });

    query_scope query {};
    name_scope scope { query };
    scope.add({ *t });

    auto r = analyze_relation_info_name(
            context(),
            id("t"),
            scope);
    validate(r, scope.find("t"));
}

TEST_F(analyze_name_primary_test, relation_info_correlation) {
    auto v = vdesc();

    query_scope query {};
    name_scope scope { query };
    scope.add({ {}, "r" });

    auto r = analyze_relation_info_name(
            context(),
            id("r"),
            scope);
    validate(r, scope.find("r"));
}

TEST_F(analyze_name_primary_test, relation_info_multiple) {
    auto v = vdesc();

    query_scope query {};
    name_scope scope { query };
    scope.reserve(3);
    scope.add({ {}, "r0" });
    scope.add({ {}, "r1" });
    scope.add({ {}, "r2" });

    auto r = analyze_relation_info_name(
            context(),
            id("r1"),
            scope);
    validate(r, scope.find("r1"));
}

TEST_F(analyze_name_primary_test, relation_info_missing) {
    auto v = vdesc();

    query_scope query {};
    name_scope scope { query };
    scope.add({ {}, "r0" });
    scope.add({ {}, "r1" });
    scope.add({ {}, "r2" });

    auto r = analyze_relation_info_name(
            context(),
            id("MISSING"),
            scope);
    invalid(r, diagnostic_code::table_not_found);
}

TEST_F(analyze_name_primary_test, relation_info_ambiguous) {
    auto v = vdesc();

    query_scope query {};
    name_scope scope { query };
    scope.add({ {}, "r" });
    scope.add({ {}, "r" });

    auto r = analyze_relation_info_name(
            context(),
            id("r"),
            scope);
    invalid(r, diagnostic_code::relation_ambiguous);
}

TEST_F(analyze_name_primary_test, relation_info_parent) {
    auto t = storages_->add_table({ "t", {} });

    query_scope query {};
    name_scope parent { query };
    parent.add({ *t });

    name_scope scope { query, parent };

    auto r = analyze_relation_info_name(
            context(),
            id("t"),
            scope);
    invalid(r, diagnostic_code::table_not_found);
}

TEST_F(analyze_name_primary_test, relation_decl) {
    auto r0 = storages_->add_table({ "r0", {} });
    auto schema = schemas_->add(::yugawara::schema::declaration {
            "s",
            {},
            storages_,
    });
    ::yugawara::schema::search_path path { schema };
    options_ = { {}, share(path), {} };

    query_scope query {};
    name_scope scope { query };
    auto r = analyze_relation_name(
            context(),
            id("r0"),
            scope);
    validate(r, r0);
}

TEST_F(analyze_name_primary_test, relation_decl_subquery) {
    auto c0 = vdesc();

    trelation::graph_type graph;
    graph.insert(trelation::values {
            {
                    c0,
            },
            {},
    });
    auto info = std::make_shared<query_info>(
            std::make_shared<trelation::graph_type const>(std::move(graph)),
            std::vector { c0, },
            std::vector<std::optional<std::string>> { "c0" });

    query_scope query {};
    name_scope scope { query };
    auto added = scope.add("q", info);
    ASSERT_TRUE(added);

    auto r = analyze_relation_name(
            context(),
            id("q"),
            scope);
    validate(r, info);
}

TEST_F(analyze_name_primary_test, relation_decl_missing) {
    options_ = { {}, {}, {} };

    query_scope query {};
    name_scope scope { query };
    auto r = analyze_relation_name(
            context(),
            id("r0"),
            scope);
    invalid(r, diagnostic_code::table_not_found);
}

TEST_F(analyze_name_primary_test, function_decl) {
    auto functions = std::make_shared<::yugawara::function::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            {},
            {},
            functions,
    };
    auto f0 = functions->add({
            ::yugawara::function::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {},
    });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_function_name(
            context(),
            id("f"),
            0);
    EXPECT_EQ(r.size(), 1);
    validate(r, f0);

    auto as = analyze_aggregation_name(
            context(),
            id("f"),
            0);
    EXPECT_EQ(as.size(), 0);
}

TEST_F(analyze_name_primary_test, function_decl_multiple) {
    auto functions = std::make_shared<::yugawara::function::configurable_provider>();
    ::yugawara::schema::declaration s {
        "s",
        {},
        {},
        {},
        functions,
    };
    auto f0 = functions->add({
            ::yugawara::function::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {
                    ttype::int8 {},
            },
    });
    auto f1 = functions->add({
            ::yugawara::function::declaration::minimum_user_function_id + 2,
            "f",
            ttype::int8 {},
            {
                    ttype::character { ttype::varying, {} },
            },
    });
    auto f2 = functions->add({
            ::yugawara::function::declaration::minimum_user_function_id + 3,
            "f",
            ttype::int8 {},
            {
                    ttype::octet { ttype::varying, {} },
            },
    });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_function_name(
            context(),
            id("f"),
            1);
    EXPECT_EQ(r.size(), 3);
    validate(r, f0);
    validate(r, f1);
    validate(r, f2);
}

TEST_F(analyze_name_primary_test, function_decl_mismatch_name) {
    auto functions = std::make_shared<::yugawara::function::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            {},
            {},
            functions,
    };
    auto f0 = functions->add({
            ::yugawara::function::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {},
    });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_function_name(
            context(),
            id("g"),
            0);
    EXPECT_EQ(r.size(), 0);
}

TEST_F(analyze_name_primary_test, function_decl_mismatch_argument_count) {
    auto functions = std::make_shared<::yugawara::function::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            {},
            {},
            functions,
    };
    auto f0 = functions->add({
            ::yugawara::function::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {
                    ttype::int8 {},
            },
    });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_function_name(
            context(),
            id("f"),
            0);
    EXPECT_EQ(r.size(), 0);
}

TEST_F(analyze_name_primary_test, function_decl_case_sensitive) {
    options_.lowercase_regular_identifiers() = false;
    auto functions = std::make_shared<::yugawara::function::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            {},
            {},
            functions,
    };
    auto f0 = functions->add({
            ::yugawara::function::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {},
    });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_function_name(
            context(),
            id("F"),
            0);
    EXPECT_EQ(r.size(), 0);
}

TEST_F(analyze_name_primary_test, function_decl_case_insensitive_default) {
    options_.lowercase_regular_identifiers() = true;
    auto functions = std::make_shared<::yugawara::function::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            {},
            {},
            functions,
    };
    auto f0 = functions->add({
            ::yugawara::function::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {},
    });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_function_name(
            context(),
            id("F"),
            0);
    EXPECT_EQ(r.size(), 1);
    validate(r, f0);
}

TEST_F(analyze_name_primary_test, function_decl_case_insensitive_individual) {
    options_.lowercase_regular_identifiers() = false;
    options_.lowercase_function_regular_identifiers() = true;
    auto functions = std::make_shared<::yugawara::function::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            {},
            {},
            functions,
    };
    auto f0 = functions->add({
            ::yugawara::function::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {},
    });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_function_name(
            context(),
            id("F"),
            0);
    EXPECT_EQ(r.size(), 1);
    validate(r, f0);
}

TEST_F(analyze_name_primary_test, aggregation_decl) {
    auto functions = std::make_shared<::yugawara::aggregate::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            {},
            {},
            {},
            functions,
    };
    auto f0 = functions->add({
            ::yugawara::aggregate::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {},
    });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_aggregation_name(
            context(),
            id("f"),
            0);
    EXPECT_EQ(r.size(), 1);
    validate(r, f0);

    auto fs = analyze_function_name(
            context(),
            id("f"),
            0);
    EXPECT_EQ(fs.size(), 0);
}

TEST_F(analyze_name_primary_test, aggregation_decl_multiple) {
    auto functions = std::make_shared<::yugawara::aggregate::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            {},
            {},
            {},
            functions,
    };
    auto f0 = functions->add({
            ::yugawara::aggregate::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {
                    ttype::int8 {},
            },
    });
    auto f1 = functions->add({
            ::yugawara::aggregate::declaration::minimum_user_function_id + 2,
            "f",
            ttype::int8 {},
            {
                    ttype::character { ttype::varying, {} },
            },
    });
    auto f2 = functions->add({
            ::yugawara::aggregate::declaration::minimum_user_function_id + 3,
            "f",
            ttype::int8 {},
            {
                    ttype::octet { ttype::varying, {} },
            },
    });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_aggregation_name(
            context(),
            id("f"),
            1);
    EXPECT_EQ(r.size(), 3);
    validate(r, f0);
    validate(r, f1);
    validate(r, f2);
}

TEST_F(analyze_name_primary_test, aggregation_decl_mismatch_name) {
    auto functions = std::make_shared<::yugawara::aggregate::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            {},
            {},
            {},
            functions,
    };
    auto f0 = functions->add({
            ::yugawara::aggregate::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {},
    });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_aggregation_name(
            context(),
            id("g"),
            0);
    EXPECT_EQ(r.size(), 0);
}

TEST_F(analyze_name_primary_test, aggregation_decl_mismatch_argument_count) {
    auto functions = std::make_shared<::yugawara::aggregate::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            {},
            {},
            {},
            functions,
    };
    auto f0 = functions->add({
            ::yugawara::aggregate::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {
                    ttype::int8 {},
            },
    });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_aggregation_name(
            context(),
            id("f"),
            0);
    EXPECT_EQ(r.size(), 0);
}

TEST_F(analyze_name_primary_test, aggregation_decl_case_sensitive) {
    options_.lowercase_regular_identifiers() = false;
    auto functions = std::make_shared<::yugawara::aggregate::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            {},
            {},
            {},
            functions,
    };
    auto f0 = functions->add({
            ::yugawara::aggregate::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {},
    });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_aggregation_name(
            context(),
            id("F"),
            0);
    EXPECT_EQ(r.size(), 0);
}

TEST_F(analyze_name_primary_test, aggregation_decl_case_insensitive_default) {
    options_.lowercase_regular_identifiers() = true;
    auto functions = std::make_shared<::yugawara::aggregate::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            {},
            {},
            {},
            functions,
    };
    auto f0 = functions->add({
            ::yugawara::aggregate::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {},
    });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_aggregation_name(
            context(),
            id("F"),
            0);
    EXPECT_EQ(r.size(), 1);
    validate(r, f0);
}

TEST_F(analyze_name_primary_test, aggregation_decl_case_insensitive_individual) {
    options_.lowercase_regular_identifiers() = false;
    options_.lowercase_function_regular_identifiers() = true;
    auto functions = std::make_shared<::yugawara::aggregate::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            {},
            {},
            {},
            functions,
    };
    auto f0 = functions->add({
            ::yugawara::aggregate::declaration::minimum_user_function_id + 1,
            "f",
            ttype::int8 {},
            {},
    });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_aggregation_name(
            context(),
            id("F"),
            0);
    EXPECT_EQ(r.size(), 1);
    validate(r, f0);
}

TEST_F(analyze_name_primary_test, table_decl) {
    auto storage = std::make_shared<::yugawara::storage::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            storage,
    };
    auto t0 = storage->add_table({ "t0", {} });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_table_name(
            context(),
            id("T0"));
    validate(r, s, t0);
}

TEST_F(analyze_name_primary_test, table_decl_missing_mandatory) {
    auto r = analyze_table_name(
            context(),
            id("t0"),
            true);
    invalid(r, sql_analyzer_code::table_not_found);
}

TEST_F(analyze_name_primary_test, table_decl_missing_optional) {
    auto r = analyze_table_name(
            context(),
            id("t0"),
            false);
    EXPECT_FALSE(r);
    expect_no_error();
}

TEST_F(analyze_name_primary_test, table_decl_case_sensitive) {
    options_.lowercase_regular_identifiers() = false;
    auto storage = std::make_shared<::yugawara::storage::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            storage,
    };
    auto t0 = storage->add_table({ "t0", {} });
    search_path_->elements().emplace_back(&s);

    auto r = analyze_table_name(
            context(),
            id("T0"),
            true);
    invalid(r, sql_analyzer_code::table_not_found);
}

TEST_F(analyze_name_primary_test, index_decl) {
    auto storage = std::make_shared<::yugawara::storage::configurable_provider>();
    ::yugawara::schema::declaration s {
            "s",
            {},
            storage,
    };
    search_path_->elements().emplace_back(&s);

    auto t0 = storage->add_table({ "t0", {} });
    auto i0 = storage->add_index({ t0, "i0" });

    auto r = analyze_index_name(
            context(),
            id("I0"));
    validate(r, s, i0);
}

TEST_F(analyze_name_primary_test, index_decl_missing_mandatory) {
    auto r = analyze_index_name(
            context(),
            id("i0"),
            true);
    invalid(r, sql_analyzer_code::index_not_found);
}

TEST_F(analyze_name_primary_test, index_decl_missing_optional) {
    auto r = analyze_index_name(
            context(),
            id("i0"),
            false);
    EXPECT_FALSE(r);
    expect_no_error();
}

TEST_F(analyze_name_primary_test, schema_decl) {
    auto s0 = schemas_->add({ "s0" });
    auto r = analyze_schema_name(
            context(),
            id("S0"));
    validate(r, s0);
}

TEST_F(analyze_name_primary_test, schema_decl_missing_mandatory) {
    auto r = analyze_schema_name(
            context(),
            id("s0"),
            true);
    invalid(r, sql_analyzer_code::schema_not_found);
}

TEST_F(analyze_name_primary_test, schema_decl_missing_optional) {
    auto r = analyze_schema_name(
            context(),
            id("s0"),
            false);
    EXPECT_FALSE(r);
    expect_no_error();
}

TEST_F(analyze_name_primary_test, regular_to_lowercase_enabled) {
    options_.lowercase_regular_identifiers() = true;
    auto v = vdesc();

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({});
    relation.add({ {}, v, "c0", });

    auto r = analyze_variable_name(
            context(),
            id("C0"),
            scope);
    validate(r, v);
}

TEST_F(analyze_name_primary_test, regular_to_lowercase_disabled) {
    options_.lowercase_regular_identifiers() = false;
    auto v = vdesc();

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({});
    relation.add({ {}, v, "c0", });

    auto r = analyze_variable_name(
            context(),
            id("C0"),
            scope);
    invalid(r, diagnostic_code::variable_not_found);
}

TEST_F(analyze_name_primary_test, delimited_to_lowercase) {
    options_.lowercase_regular_identifiers() = true;
    auto v = vdesc();

    query_scope query {};
    name_scope scope { query };
    auto&& relation = scope.add({});
    relation.add({ {}, v, "c0", });

    auto r = analyze_variable_name(
            context(),
            ast::name::simple {
                    "C0",
                    ast::name::identifier_kind::delimited,
            },
            scope);
    invalid(r, diagnostic_code::variable_not_found);
}

} // namespace mizugaki::analyzer::details
