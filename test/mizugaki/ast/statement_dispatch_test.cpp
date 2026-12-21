#include <mizugaki/ast/statement/dispatch.h>

#include <cstddef>

#include <gtest/gtest.h>

#include <takatori/util/stack_guard.h>

#include <mizugaki/ast/type/simple.h>
#include <mizugaki/ast/query/table_reference.h>

#include "utils.h"

namespace mizugaki::ast::statement {

using namespace ::mizugaki::ast::testing;

class statement_dispatch_test : public ::testing::Test {};

TEST_F(statement_dispatch_test, statement) {
    struct cb {
        int operator()(empty_statement const&) { return 0; }
        int operator()(select_statement const&) { return 1; }
        int operator()(statement const&) { return -1; }
    };
    cb c;
    EXPECT_EQ(dispatch(c, as_lvref<statement>(empty_statement {})), 0);
    EXPECT_EQ(dispatch(c, as_lvref<statement>(select_statement { query::table_reference { id() } })), 1);
    EXPECT_EQ(dispatch(c, as_lvref<statement>(delete_statement { id() })), -1);
}

TEST_F(statement_dispatch_test, table_element) {
    struct cb {
        int operator()(column_definition const&) { return 0; }
        int operator()(table_constraint_definition const&) { return 1; }
        int operator()(table_element const&) { return -1; }
    };
    cb c;
    EXPECT_EQ(dispatch(c, as_lvref<table_element>(column_definition { id(), type::simple { type::kind::integer } })), 0);
    EXPECT_EQ(dispatch(c, as_lvref<table_element>(table_constraint_definition { simple_constraint { constraint_kind::not_null } })), 1);
}

TEST_F(statement_dispatch_test, constraint) {
    struct cb {
        int operator()(simple_constraint const&) { return 0; }
        int operator()(expression_constraint const&) { return 1; }
        int operator()(constraint const&) { return -1; }
    };
    cb c;
    EXPECT_EQ(dispatch(c, as_lvref<constraint>(simple_constraint { constraint_kind::not_null })), 0);
    EXPECT_EQ(dispatch(c, as_lvref<constraint>(expression_constraint { constraint_kind::check, vref() })), 1);
    EXPECT_EQ(dispatch(c, as_lvref<constraint>(key_constraint { constraint_kind::primary_key, {} })), -1);
}

TEST_F(statement_dispatch_test, stack_guard) {
    // dispatches the same object again, so that the recursion goes only through dispatch()
    struct cb {
        std::size_t operator()(statement const& object) { // NOLINT(misc-no-recursion)
            // keeps a frame for each level, so that the recursion is not optimized into a loop
            volatile char frame[64] {}; // NOLINT(*-avoid-c-arrays)
            frame[0] = 1;
            return dispatch(*this, object) + static_cast<std::size_t>(frame[0]);
        }
    };
    if (!::takatori::util::run_with_stack_guard([] { return ::takatori::util::is_stack_guard_active(); })) {
        GTEST_SKIP() << "the stack guard is disabled (ENABLE_STACK_GUARD=OFF)";
    }
    empty_statement value {};
    statement const& object = value;
    EXPECT_THROW(
            ::takatori::util::run_with_stack_guard([&] { return dispatch(cb {}, object); }, 256UL * 1024UL, 64UL * 1024UL),
            ::takatori::util::stack_guard_error);
}

} // namespace mizugaki::ast
