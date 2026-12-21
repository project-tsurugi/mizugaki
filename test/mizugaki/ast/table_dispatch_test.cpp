#include <mizugaki/ast/table/dispatch.h>

#include <cstddef>

#include <gtest/gtest.h>

#include <takatori/util/stack_guard.h>

#include <mizugaki/ast/table/subquery.h>
#include <mizugaki/ast/query/table_reference.h>

#include "utils.h"

namespace mizugaki::ast::table {

using namespace ::mizugaki::ast::testing;

class table_dispatch_test : public ::testing::Test {};

TEST_F(table_dispatch_test, expression) {
    struct cb {
        int operator()(table_reference const&) { return 0; }
        int operator()(subquery const&) { return 1; }
        int operator()(expression const&) { return -1; }
    };
    cb c;
    EXPECT_EQ(dispatch(c, as_lvref<expression>(table_reference { id() })), 0);
    EXPECT_EQ(dispatch(c, as_lvref<expression>(subquery { query::table_reference { id() }, correlation_clause { id() }  })), 1);
    EXPECT_EQ(dispatch(c, as_lvref<expression>(unnest { vref(), correlation_clause { id() } })), -1);
}

TEST_F(table_dispatch_test, join_specification) {
    struct cb {
        int operator()(join_condition const&) { return 0; }
        int operator()(join_specification const&) { return -1; }
    };
    cb c;
    EXPECT_EQ(dispatch(c, as_lvref<join_specification>(join_condition { vref() })), 0);
    EXPECT_EQ(dispatch(c, as_lvref<join_specification>(join_columns {})), -1);
}

TEST_F(table_dispatch_test, stack_guard) {
    // dispatches the same object again, so that the recursion goes only through dispatch()
    struct cb {
        std::size_t operator()(expression const& object) { // NOLINT(misc-no-recursion)
            // keeps a frame for each level, so that the recursion is not optimized into a loop
            volatile char frame[64] {}; // NOLINT(*-avoid-c-arrays)
            frame[0] = 1;
            return dispatch(*this, object) + static_cast<std::size_t>(frame[0]);
        }
    };
    if (!::takatori::util::run_with_stack_guard([] { return ::takatori::util::is_stack_guard_active(); })) {
        GTEST_SKIP() << "the stack guard is disabled (ENABLE_STACK_GUARD=OFF)";
    }
    table_reference value { id() };
    expression const& object = value;
    EXPECT_THROW(
            ::takatori::util::run_with_stack_guard([&] { return dispatch(cb {}, object); }, 256UL * 1024UL, 64UL * 1024UL),
            ::takatori::util::stack_guard_error);
}

} // namespace mizugaki::ast
