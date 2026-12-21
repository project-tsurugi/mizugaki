#include <mizugaki/ast/literal/dispatch.h>

#include <cstddef>

#include <gtest/gtest.h>

#include <takatori/util/stack_guard.h>

#include "utils.h"

namespace mizugaki::ast::literal {

using namespace ::mizugaki::ast::testing;

class literal_dispatch_test : public ::testing::Test {};

TEST_F(literal_dispatch_test, simple) {
    struct cb {
        int operator()(boolean const&) { return 0; }
        int operator()(numeric const&) { return 1; }
        int operator()(literal const&) { return -1; }
    };
    cb c;
    EXPECT_EQ(dispatch(c, as_lvref<literal>(boolean { true })), 0);
    EXPECT_EQ(dispatch(c, as_lvref<literal>(numeric { kind::exact_numeric, "1" })), 1);
    EXPECT_EQ(dispatch(c, as_lvref<literal>(numeric { kind::approximate_numeric, "2" })), 1);
    EXPECT_EQ(dispatch(c, as_lvref<literal>(string { kind::character_string, "3" })), -1);
}

TEST_F(literal_dispatch_test, stack_guard) {
    // dispatches the same object again, so that the recursion goes only through dispatch()
    struct cb {
        std::size_t operator()(literal const& object) { // NOLINT(misc-no-recursion)
            // keeps a frame for each level, so that the recursion is not optimized into a loop
            volatile char frame[64] {}; // NOLINT(*-avoid-c-arrays)
            frame[0] = 1;
            return dispatch(*this, object) + static_cast<std::size_t>(frame[0]);
        }
    };
    if (!::takatori::util::run_with_stack_guard([] { return ::takatori::util::is_stack_guard_active(); })) {
        GTEST_SKIP() << "the stack guard is disabled (ENABLE_STACK_GUARD=OFF)";
    }
    boolean value { true };
    literal const& object = value;
    EXPECT_THROW(
            ::takatori::util::run_with_stack_guard([&] { return dispatch(cb {}, object); }, 256UL * 1024UL, 64UL * 1024UL),
            ::takatori::util::stack_guard_error);
}

} // namespace mizugaki::ast
