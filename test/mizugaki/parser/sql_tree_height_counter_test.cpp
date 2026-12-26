#include <mizugaki/parser/sql_tree_height_counter.h>

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <mizugaki/ast/common/sort_element.h>
#include <mizugaki/ast/common/target_element.h>

#include <mizugaki/ast/statement/select_statement.h>

#include <mizugaki/ast/query/ordered_expression.h>
#include <mizugaki/ast/query/query.h>
#include <mizugaki/ast/query/select_column.h>
#include <mizugaki/ast/query/table_reference.h>

#include <mizugaki/ast/table/table_reference.h>
#include <mizugaki/ast/table/apply.h>
#include <mizugaki/ast/table/correlation_clause.h>

#include <mizugaki/ast/scalar/binary_expression.h>
#include <mizugaki/ast/scalar/variable_reference.h>

#include <mizugaki/ast/name/simple.h>
#include <mizugaki/ast/name/qualified.h>

namespace mizugaki::parser {

class sql_tree_height_counter_test : public ::testing::Test {
public:
    // creates a node, and accepts it like the parser does
    template<class T, class... Args>
    std::unique_ptr<T> make(Args&&... args) {
        auto result = std::make_unique<T>(std::forward<Args>(args)...);
        if (counter_ && !error_) {
            error_ = counter_->accept(*result);
        }
        return result;
    }

    // x
    std::unique_ptr<ast::scalar::expression> leaf() {
        return make<ast::scalar::variable_reference>(make<ast::name::simple>("x"));
    }

    // x + x + ... + x
    std::unique_ptr<ast::scalar::expression> chain(std::size_t leafs) {
        std::unique_ptr<ast::scalar::expression> expr = leaf();
        for (std::size_t index = 1; index < leafs; ++index) {
            expr = make<ast::scalar::binary_expression>(
                    std::move(expr),
                    ast::scalar::binary_operator::plus,
                    leaf());
        }
        return expr;
    }

    // a.a. ... .a
    std::unique_ptr<ast::name::name> qualified_name(std::size_t count) {
        std::unique_ptr<ast::name::name> name = make<ast::name::simple>("a");
        for (std::size_t index = 1; index < count; ++index) {
            name = make<ast::name::qualified>(std::move(name), make<ast::name::simple>("a"));
        }
        return name;
    }

    // SELECT <expr> FROM t [INTO <targets>]
    std::unique_ptr<ast::statement::statement> select(
            std::unique_ptr<ast::scalar::expression> expr,
            std::vector<ast::common::target_element> targets = {}) {
        std::vector<std::unique_ptr<ast::query::select_element>> columns {};
        columns.emplace_back(make<ast::query::select_column>(std::move(expr)));
        std::vector<std::unique_ptr<ast::table::expression>> from {};
        from.emplace_back(make<ast::table::table_reference>(false, make<ast::name::simple>("t")));
        auto query = make<ast::query::query>(std::nullopt, std::move(columns), std::move(from));
        return make<ast::statement::select_statement>(std::move(query), std::move(targets));
    }

    std::optional<sql_tree_height_counter> counter_ {};
    std::optional<sql_parser_diagnostic> error_ {};
};

TEST_F(sql_tree_height_counter_test, simple) {
    // SELECT x FROM t: select_statement > query > select_column > variable_reference > simple
    counter_.emplace(100, 100);
    auto statement = select(leaf());
    ASSERT_FALSE(error_);

    EXPECT_EQ(counter_->max_height(), 5);
}

TEST_F(sql_tree_height_counter_test, chain) {
    // SELECT x + x + ... + x FROM t: the 1st x is under 99 binary_expressions
    counter_.emplace(10'000, 10'000);
    auto statement = select(chain(100));
    ASSERT_FALSE(error_);

    EXPECT_EQ(counter_->max_height(), 5 + 99);
}

TEST_F(sql_tree_height_counter_test, element_not_node) {
    // SELECT x FROM t INTO a.a.a.a.a.a: target_element is not a node, and qualified names make a chain of 6
    counter_.emplace(100, 100);
    std::vector<ast::common::target_element> targets {};
    targets.emplace_back(qualified_name(6));
    auto statement = select(leaf(), std::move(targets));
    ASSERT_FALSE(error_);

    EXPECT_EQ(counter_->max_height(), 1 + 6);
}

TEST_F(sql_tree_height_counter_test, ordered_expression) {
    // counts all of the body, the sort keys, and the max number of rows
    auto height = [&](std::size_t body, std::size_t key, std::size_t collation, std::size_t fetch_first) {
        counter_.emplace(100, 100);
        std::vector<ast::common::sort_element> order_by {};
        order_by.emplace_back(chain(key), qualified_name(collation));
        auto expr = make<ast::query::ordered_expression>(
                make<ast::query::table_reference>(qualified_name(body)),
                std::move(order_by),
                chain(fetch_first));
        EXPECT_FALSE(error_);
        return counter_->max_height();
    };
    EXPECT_EQ(height(20, 1, 1, 1), 1 + 1 + 20); // ordered_expression > table_reference > name
    EXPECT_EQ(height(1, 20, 1, 1), 1 + 21); // ordered_expression > chain
    EXPECT_EQ(height(1, 1, 20, 1), 1 + 20); // ordered_expression > name
    EXPECT_EQ(height(1, 1, 1, 20), 1 + 21); // ordered_expression > chain
}

TEST_F(sql_tree_height_counter_test, apply) {
    // t CROSS APPLY f() x0 CROSS APPLY f() x1 ...: the operand of APPLY makes a chain
    counter_.emplace(100, 100);
    std::unique_ptr<ast::table::expression> from = make<ast::table::table_reference>(
            false,
            make<ast::name::simple>("t"));
    for (std::size_t index = 0; index < 5; ++index) {
        from = make<ast::table::apply>(
                std::move(from),
                std::nullopt,
                make<ast::name::simple>("f"),
                std::vector<std::unique_ptr<ast::scalar::expression>> {},
                ast::table::correlation_clause { make<ast::name::simple>("x") });
    }
    ASSERT_FALSE(error_);

    // table_reference > simple, and 5 applies over it
    EXPECT_EQ(counter_->max_height(), 2 + 5);
}

TEST_F(sql_tree_height_counter_test, disabled) {
    counter_.emplace(0, 0);
    auto statement = select(chain(100));
    EXPECT_FALSE(error_);

    EXPECT_EQ(counter_->node_count(), 0);
    EXPECT_EQ(counter_->max_height(), 0);
}

TEST_F(sql_tree_height_counter_test, depth_limit) {
    counter_.emplace(10'000, 5 + 99);
    auto statement = select(chain(100));
    EXPECT_FALSE(error_);
}

TEST_F(sql_tree_height_counter_test, depth_limit_exceed) {
    counter_.emplace(10'000, 5 + 99 - 1);
    auto statement = select(chain(100));
    ASSERT_TRUE(error_);
    EXPECT_EQ(error_->code(), sql_parser_code::exceed_number_of_elements);
}

TEST_F(sql_tree_height_counter_test, node_limit) {
    counter_.emplace(3, 0);
    auto expr = leaf();
    auto other = make<ast::name::simple>("y");
    EXPECT_FALSE(error_);

    auto last = make<ast::name::simple>("z");
    ASSERT_TRUE(error_);
    EXPECT_EQ(error_->code(), sql_parser_code::exceed_number_of_elements);
}

TEST_F(sql_tree_height_counter_test, not_accepted_children) {
    // accepts only the select_column and its ancestors
    auto expr = chain(100);
    counter_.emplace(10'000, 10'000);
    auto statement = select(std::move(expr));
    ASSERT_FALSE(error_);

    EXPECT_EQ(counter_->max_height(), 5 + 99);
}

TEST_F(sql_tree_height_counter_test, not_accepted_children_exceed) {
    // the not accepted children are deeper than the limit
    auto expr = chain(5'000);
    counter_.emplace(10'000, 100);
    auto column = make<ast::query::select_column>(std::move(expr));
    ASSERT_TRUE(error_);
    EXPECT_EQ(error_->code(), sql_parser_code::exceed_number_of_elements);
}

TEST_F(sql_tree_height_counter_test, diagnostic_region) {
    // the diagnostic points to the accepted node, which exceeds the limit
    auto expr = chain(100);
    counter_.emplace(10'000, 10);
    ast::node_region region { 3, 5 };
    auto column = make<ast::query::select_column>(std::move(expr), std::unique_ptr<ast::name::simple> {}, region);
    ASSERT_TRUE(error_);
    EXPECT_EQ(error_->region(), region);
}

TEST_F(sql_tree_height_counter_test, accept_again) {
    counter_.emplace(100, 100);
    auto expr = make<ast::scalar::variable_reference>(qualified_name(1));
    ASSERT_FALSE(error_);
    EXPECT_EQ(counter_->max_height(), 2);

    // replaces the child with a deeper one, and accepts the parent again
    expr->name() = qualified_name(5);
    error_ = counter_->accept(*expr);
    ASSERT_FALSE(error_);
    EXPECT_EQ(counter_->max_height(), 1 + 5);
}

} // namespace mizugaki::parser
