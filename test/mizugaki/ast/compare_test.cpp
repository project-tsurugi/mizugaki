#include <gtest/gtest.h>

#include <mizugaki/ast/common/sort_element.h>

#include <mizugaki/ast/name/simple.h>

#include <mizugaki/ast/query/query.h>
#include <mizugaki/ast/query/select_column.h>
#include <mizugaki/ast/query/table_reference.h>

#include <mizugaki/ast/scalar/variable_reference.h>

#include <mizugaki/ast/statement/select_statement.h>
#include <mizugaki/ast/statement/truncate_table_statement.h>

#include <mizugaki/ast/table/apply.h>
#include <mizugaki/ast/table/table_reference.h>

#include <mizugaki/ast/type/simple.h>

#include "utils.h"

namespace mizugaki::ast {

using namespace ::mizugaki::ast::testing;

class compare_test : public ::testing::Test {
protected:
    // checks the operator== as the individual node type, and also as its base type
    template<class Base, class T>
    static void check_same_object(T const& value) {
        EXPECT_TRUE(value == value); // NOLINT(misc-redundant-expression)
        EXPECT_FALSE(value != value); // NOLINT(misc-redundant-expression)
        Base const& base = value;
        EXPECT_TRUE(base == base); // NOLINT(misc-redundant-expression)
    }
};

TEST_F(compare_test, same_object) {
    check_same_object<name::name>(id());
    check_same_object<type::type>(type::simple { type::kind::integer });
    check_same_object<scalar::expression>(vref());
    check_same_object<table::expression>(table::table_reference { id() });
    check_same_object<query::expression>(query::query {
            { query::select_column { vref() } },
            { table::table_reference { id() } },
    });
    check_same_object<statement::statement>(statement::select_statement { query::table_reference { id() } });

    common::sort_element element { vref() };
    EXPECT_TRUE(element == element); // NOLINT(misc-redundant-expression)
}

TEST_F(compare_test, table_reference_only) {
    auto create = [](bool is_only) {
        return table::table_reference { is_only, std::make_unique<name::simple>("t") };
    };
    EXPECT_EQ(create(true), create(true));
    EXPECT_NE(create(true), create(false));
}

TEST_F(compare_test, apply_operand) {
    auto create = [](std::string_view operand) {
        return table::apply {
                table::table_reference { id(operand) },
                id("f"),
                {},
                { id("x") },
        };
    };
    EXPECT_EQ(create("t"), create("t"));
    EXPECT_NE(create("t"), create("u"));
}

TEST_F(compare_test, truncate_table_clone_region) {
    // operator== does not compare regions
    statement::truncate_table_statement value { id("t"), {}, node_region { 10, 20 } };
    std::unique_ptr<statement::statement> copy { value.clone() };
    EXPECT_EQ(copy->region(), value.region());
    std::unique_ptr<statement::statement> moved { std::move(value).clone() };
    EXPECT_EQ(moved->region(), copy->region());
}

} // namespace mizugaki::ast
