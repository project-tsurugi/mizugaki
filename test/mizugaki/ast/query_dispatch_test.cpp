#include <mizugaki/ast/query/dispatch.h>

#include <cstddef>

#include <gtest/gtest.h>

#include <takatori/util/stack_guard.h>

#include "utils.h"

namespace mizugaki::ast::query {

using namespace ::mizugaki::ast::testing;

class query_dispatch_test : public ::testing::Test {};

TEST_F(query_dispatch_test, expression) {
    struct cb {
        int operator()(table_reference const&) { return 0; }
        int operator()(table_value_constructor const&) { return 1; }
        int operator()(ordered_expression const&) { return 2; }
        int operator()(expression const&) { return -1; }
    };
    cb c;
    EXPECT_EQ(dispatch(c, as_lvref<expression>(table_reference { id() })), 0);
    EXPECT_EQ(dispatch(c, as_lvref<expression>(table_value_constructor {})), 1);
    EXPECT_EQ(dispatch(c, as_lvref<expression>(ordered_expression { table_value_constructor {}, { vref() } })), 2);
}

TEST_F(query_dispatch_test, grouping_element) {
    struct cb {
        int operator()(grouping_column const&) { return 0; }
        int operator()(grouping_element const&) { return -1; }
    };
    cb c;
    EXPECT_EQ(dispatch(c, as_lvref<grouping_element>(grouping_column { id() })), 0);
}

TEST_F(query_dispatch_test, select_element) {
    struct cb {
        int operator()(select_column const&) { return 0; }
        int operator()(select_asterisk const&) { return 1; }
        int operator()(select_element const&) { return -1; }
    };
    cb c;
    EXPECT_EQ(dispatch(c, as_lvref<select_element>(select_column { vref() })), 0);
    EXPECT_EQ(dispatch(c, as_lvref<select_element>(select_asterisk { vref() })), 1);
}

TEST_F(query_dispatch_test, stack_guard) {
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
    table_value_constructor value {};
    expression const& object = value;
    EXPECT_THROW(
            ::takatori::util::run_with_stack_guard([&] { return dispatch(cb {}, object); }, 256UL * 1024UL, 64UL * 1024UL),
            ::takatori::util::stack_guard_error);
}

} // namespace mizugaki::ast
