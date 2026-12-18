#pragma once

#include <optional>
#include <unordered_map>

#include <cstddef>

#include <takatori/document/document.h>
#include <takatori/util/maybe_shared_ptr.h>

#include <mizugaki/ast/node.h>

#include <mizugaki/ast/statement/statement.h>
#include <mizugaki/ast/statement/table_element.h>
#include <mizugaki/ast/statement/constraint.h>
#include <mizugaki/ast/statement/alter_table_action.h>
#include <mizugaki/ast/statement/alter_index_action.h>
#include <mizugaki/ast/query/expression.h>
#include <mizugaki/ast/query/select_element.h>
#include <mizugaki/ast/query/grouping_element.h>
#include <mizugaki/ast/table/expression.h>
#include <mizugaki/ast/table/join_specification.h>
#include <mizugaki/ast/scalar/expression.h>
#include <mizugaki/ast/literal/literal.h>
#include <mizugaki/ast/type/type.h>
#include <mizugaki/ast/name/name.h>

#include <mizugaki/parser/sql_parser_diagnostic.h>

namespace mizugaki::parser {

/**
 * @brief counts the nodes and the height of SQL AST from the bottom, and validates them.
 * @details This accepts individual nodes one by one, after their children were accepted,
 *      and memorizes the height of each node for computing the height of its parents.
 *      Then, it can validate the depth of the AST without traversing the descendants.
 *
 *      The height of a node without any children is 1, and the height of a statement is equivalent to
 *      the depth of the deepest node in the statement, where the depth of the statement is 1.
 *      Elements which are not nodes (e.g. the elements of partition definitions) do not increase the height.
 *
 *      If the children of the given node have not been accepted, this traverses them to compute their heights,
 *      but it stops traversing when the depth from the given node exceeds the depth limit.
 */
class sql_tree_height_counter {
public:
    /// @brief the diagnostic type.
    using diagnostic_type = sql_parser_diagnostic;

    /// @brief the source document type.
    using document_type = ::takatori::document::document;

    /**
     * @brief creates a new instance.
     * @param node_limit the limit of the number of nodes in the AST, or 0 if it is unlimited
     * @param depth_limit the limit of the depth of the AST, or 0 if it is unlimited
     * @param document the source document, which is used in diagnostics
     */
    explicit sql_tree_height_counter(
            std::size_t node_limit,
            std::size_t depth_limit,
            ::takatori::util::maybe_shared_ptr<document_type const> document = {}) noexcept;

    /**
     * @brief returns whether the validation is enabled.
     * @return true if the validation is enabled
     * @return false otherwise
     */
    [[nodiscard]] bool enabled() const noexcept;

    /**
     * @brief accepts the node, and validates the number of nodes and its height.
     * @details This always computes the height of the given node from its children, without using the memorized
     *      height of the node itself. Accept the node again after its children were replaced.
     *      If the validation is disabled, this does nothing.
     *      If the depth limit is 0, this does not compute the height.
     * @param element the target node
     * @return empty if it is valid
     * @return a diagnostic information if it is invalid, which points to the given node
     * @attention This memorizes the heights by the addresses of nodes.
     *      A new node may be placed at the address of a destroyed node, and then this may use the height of
     *      the destroyed node for the new one, unless the new node is accepted before its parent.
     *      Therefore, accept every node when it is created, as the parser does.
     * @attention Do not use this object after it returned a diagnostic.
     */
    [[nodiscard]] std::optional<sql_parser_diagnostic> accept(ast::statement::statement const& element);

    /// @copydoc accept(ast::statement::statement const&)
    [[nodiscard]] std::optional<sql_parser_diagnostic> accept(ast::statement::table_element const& element);

    /// @copydoc accept(ast::statement::statement const&)
    [[nodiscard]] std::optional<sql_parser_diagnostic> accept(ast::statement::constraint const& element);

    /// @copydoc accept(ast::statement::statement const&)
    [[nodiscard]] std::optional<sql_parser_diagnostic> accept(ast::statement::alter_table_action const& element);

    /// @copydoc accept(ast::statement::statement const&)
    [[nodiscard]] std::optional<sql_parser_diagnostic> accept(ast::statement::alter_index_action const& element);

    /// @copydoc accept(ast::statement::statement const&)
    [[nodiscard]] std::optional<sql_parser_diagnostic> accept(ast::query::expression const& element);

    /// @copydoc accept(ast::statement::statement const&)
    [[nodiscard]] std::optional<sql_parser_diagnostic> accept(ast::query::select_element const& element);

    /// @copydoc accept(ast::statement::statement const&)
    [[nodiscard]] std::optional<sql_parser_diagnostic> accept(ast::query::grouping_element const& element);

    /// @copydoc accept(ast::statement::statement const&)
    [[nodiscard]] std::optional<sql_parser_diagnostic> accept(ast::table::expression const& element);

    /// @copydoc accept(ast::statement::statement const&)
    [[nodiscard]] std::optional<sql_parser_diagnostic> accept(ast::table::join_specification const& element);

    /// @copydoc accept(ast::statement::statement const&)
    [[nodiscard]] std::optional<sql_parser_diagnostic> accept(ast::scalar::expression const& element);

    /// @copydoc accept(ast::statement::statement const&)
    [[nodiscard]] std::optional<sql_parser_diagnostic> accept(ast::literal::literal const& element);

    /// @copydoc accept(ast::statement::statement const&)
    [[nodiscard]] std::optional<sql_parser_diagnostic> accept(ast::type::type const& element);

    /// @copydoc accept(ast::statement::statement const&)
    [[nodiscard]] std::optional<sql_parser_diagnostic> accept(ast::name::name const& element);

    /**
     * @brief returns the number of accepted nodes.
     * @details Accepting the same node twice counts it twice.
     * @return the number of accepted nodes
     */
    [[nodiscard]] std::size_t node_count() const noexcept;

    /**
     * @brief returns the max height of the accepted nodes.
     * @return the max height of the accepted nodes
     * @return 0 if the depth limit is 0, or no nodes have been accepted
     */
    [[nodiscard]] std::size_t max_height() const noexcept;

private:
    std::size_t node_limit_;
    std::size_t depth_limit_;
    ::takatori::util::maybe_shared_ptr<document_type const> document_;

    std::size_t node_count_ {};
    std::size_t max_height_ {};
    std::unordered_map<ast::node const*, std::size_t> heights_ {};

    template<class T>
    [[nodiscard]] std::optional<sql_parser_diagnostic> do_accept(T const& element);
};

} // namespace mizugaki::parser
