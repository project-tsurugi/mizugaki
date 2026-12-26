#pragma once

#include <tuple>
#include <vector>

#include <takatori/descriptor/variable.h>

#include <takatori/util/optional_ptr.h>

namespace mizugaki::analyzer::details {

/**
 * @brief represents how a query relates to its outer query.
 */
enum class query_scope_kind {
    /// @brief the query can refer variables of the outer query, through its parameters (e.g. scalar subqueries).
    correlated,
    /// @brief the query cannot refer any variables of the outer query, if it exists (e.g. common table expressions).
    independent,
};

/**
 * @brief represents a query, which corresponds to an individual operator graph.
 * @details The main query, scalar subqueries, and common table expressions have their own query scopes.
 *      On the other hand, query expressions sharing the operator graph with the enclosing query, such as
 *      table subqueries or operands of UNION, belong to the query scope of the enclosing query.
 *      Expressions out of queries (e.g. default values of columns) just use an empty main query.
 * @note This only decides whether or not variables are available beyond queries, and does not manage any names.
 *      Please see name_scope for them.
 */
class query_scope {
public:
    /// @brief a pair of a variable of the outer query, and the corresponding parameter of this query.
    using parameter_type = std::tuple<::takatori::descriptor::variable, ::takatori::descriptor::variable>;

    /**
     * @brief creates a new instance for the main query.
     */
    query_scope() = default;

    /**
     * @brief creates a new instance for the query in the other query.
     * @param outer the outer query
     * @param kind how the query relates to the outer query
     */
    explicit query_scope(query_scope& outer, query_scope_kind kind) noexcept;

    ~query_scope() = default;
    query_scope(query_scope const&) = delete;
    query_scope(query_scope&&) = delete;
    query_scope& operator=(query_scope const&) = delete;
    query_scope& operator=(query_scope&&) = delete;

    /**
     * @brief returns the outer query.
     * @return the outer query
     * @return empty if this is the main query
     */
    [[nodiscard]] ::takatori::util::optional_ptr<query_scope> outer() noexcept;

    /**
     * @brief returns how this query relates to the outer query.
     * @return the kind of this query
     * @return query_scope_kind::independent if this is the main query
     */
    [[nodiscard]] query_scope_kind kind() const noexcept;

    /**
     * @brief returns the parameters of this query.
     * @return pairs of the variable of the outer query, and its corresponding parameter
     */
    [[nodiscard]] std::vector<parameter_type>& list_parameters() noexcept;

    /// @copydoc list_parameters()
    [[nodiscard]] std::vector<parameter_type> const& list_parameters() const noexcept;

    /**
     * @brief adds a parameter for the given variable of the outer query.
     * @details if this query already has the parameter for the variable, this returns the existing one.
     * @param variable the variable of the outer query
     * @return the parameter for the variable
     */
    [[nodiscard]] ::takatori::descriptor::variable& add_parameter(::takatori::descriptor::variable const& variable);

private:
    ::takatori::util::optional_ptr<query_scope> outer_ {};
    query_scope_kind kind_ { query_scope_kind::independent };
    std::vector<parameter_type> parameters_ {};
};

} // namespace mizugaki::analyzer::details
