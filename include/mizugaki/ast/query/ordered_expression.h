#pragma once

#include <takatori/util/clone_tag.h>
#include <takatori/util/rvalue_ptr.h>

#include <mizugaki/ast/common/sort_element.h>
#include <mizugaki/ast/common/vector.h>
#include <mizugaki/ast/scalar/expression.h>

#include "expression.h"

namespace mizugaki::ast::query {

/**
 * @brief orders and/or limits the rows of a query expression (`ORDER BY`, `LIMIT`).
 * @details At least one of the two clauses should be specified.
 * @note `14.1 <declare cursor>` - `<cursor specification>`
 */
class ordered_expression final : public expression {

    using super = expression;

public:
    /// @brief the node kind of this.
    static constexpr node_kind_type tag = node_kind_type::ordered_expression;

    /**
     * @brief creates a new instance.
     * @param expression the body expression
     * @param order_by the sort keys, or empty if `ORDER BY` is not specified
     * @param fetch_first the max number of rows, or empty if `LIMIT` is not specified
     * @param region the node region
     */
    explicit ordered_expression(
            std::unique_ptr<ast::query::expression> expression,
            std::vector<common::sort_element> order_by,
            std::unique_ptr<scalar::expression> fetch_first,
            region_type region = {}) noexcept;

    /**
     * @brief creates a new instance.
     * @param expression the body expression
     * @param order_by the sort keys, or empty if `ORDER BY` is not specified
     * @param fetch_first the max number of rows, or empty if `LIMIT` is not specified
     * @param region the node region
     * @attention this will take copy of arguments
     */
    explicit ordered_expression(
            ast::query::expression&& expression,
            std::initializer_list<common::sort_element> order_by,
            ::takatori::util::rvalue_ptr<scalar::expression> fetch_first = {},
            region_type region = {});

    /**
     * @brief creates a new instance.
     * @param other the copy source
     */
    explicit ordered_expression(::takatori::util::clone_tag_t, ordered_expression const& other);

    /**
     * @brief creates a new instance.
     * @param other the move source
     */
    explicit ordered_expression(::takatori::util::clone_tag_t, ordered_expression&& other);

    [[nodiscard]] ordered_expression* clone() const& override;
    [[nodiscard]] ordered_expression* clone() && override;

    [[nodiscard]] node_kind_type node_kind() const noexcept override;

    /**
     * @brief returns the body expression.
     * @return the body expression
     */
    [[nodiscard]] std::unique_ptr<ast::query::expression>& expression() noexcept;

    /// @copydoc expression()
    [[nodiscard]] std::unique_ptr<ast::query::expression> const& expression() const noexcept;

    /**
     * @brief returns the sort keys of the `ORDER BY` clause.
     * @return the sort keys
     * @return empty if it is not declared
     */
    [[nodiscard]] std::vector<common::sort_element>& order_by() noexcept;

    /// @copydoc order_by()
    [[nodiscard]] std::vector<common::sort_element> const& order_by() const noexcept;

    /**
     * @brief returns the max number of rows (`LIMIT`).
     * @return the max number of rows
     * @return empty if it is not declared
     * @note this corresponds to `<fetch first clause>` in SQL:2008 or later. `LIMIT` is a common extension for SQL.
     */
    [[nodiscard]] std::unique_ptr<scalar::expression>& fetch_first() noexcept;

    /// @copydoc fetch_first()
    [[nodiscard]] std::unique_ptr<scalar::expression> const& fetch_first() const noexcept;

    /**
     * @brief compares two values.
     * @param a the first value
     * @param b the second value
     * @return true if the both are equivalent
     * @return false otherwise
     */
    friend bool operator==(ordered_expression const& a, ordered_expression const& b) noexcept;

    /**
     * @brief compares two values.
     * @param a the first value
     * @param b the second value
     * @return true if the both are different
     * @return false otherwise
     */
    friend bool operator!=(ordered_expression const& a, ordered_expression const& b) noexcept;

protected:
    [[nodiscard]] bool equals(ast::query::expression const& other) const noexcept override;
    void serialize(::takatori::serializer::object_acceptor& acceptor) const override;

private:
    std::unique_ptr<ast::query::expression> expression_;
    std::vector<common::sort_element> order_by_;
    std::unique_ptr<scalar::expression> fetch_first_;
};

/**
 * @brief appends string representation of the given value.
 * @param out the target output
 * @param value the target value
 * @return the output
 */
std::ostream& operator<<(std::ostream& out, ordered_expression const& value);

} // namespace mizugaki::ast::query
