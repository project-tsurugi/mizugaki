#include <mizugaki/ast/scalar/dispatch.h>

#include <cstddef>

#include <gtest/gtest.h>

#include <takatori/util/stack_guard.h>

#include "utils.h"

namespace mizugaki::ast::scalar {

using namespace ::mizugaki::ast::testing;

class scalar_dispatch_test : public ::testing::Test {};

TEST_F(scalar_dispatch_test, expression) {
    struct cb {
        int operator()(variable_reference const&) { return 0; }
        int operator()(unary_expression const&) { return 1; }
        int operator()(expression const&) { return -1; }
    };
    cb c;
    EXPECT_EQ(dispatch(c, as_lvref<expression>(variable_reference { id() })), 0);
    EXPECT_EQ(dispatch(c, as_lvref<expression>(unary_expression { unary_operator::plus, vref() })), 1);
    EXPECT_EQ(dispatch(c, as_lvref<expression>(comparison_predicate { vref(), comparison_operator::equals, vref() })), -1);
}

TEST_F(scalar_dispatch_test, stack_guard) {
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
    variable_reference value { id() };
    expression const& object = value;
    EXPECT_THROW(
            ::takatori::util::run_with_stack_guard([&] { return dispatch(cb {}, object); }, 256UL * 1024UL, 64UL * 1024UL),
            ::takatori::util::stack_guard_error);
}

} // scalarspace mizugaki::ast
