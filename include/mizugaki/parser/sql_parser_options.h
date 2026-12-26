#pragma once

#include <memory>
#include <utility>

#include <mizugaki/parser/sql_parser_element_kind.h>

namespace mizugaki::parser {

/**
 * @brief represents options of the SQL parser.
 */
class sql_parser_options {
public:
    /// @brief the size type.
    using size_type = std::size_t;

    /// @brief default number of next token candidates to display on error.
    static constexpr size_type default_max_expected_candidates = 5;

    /// @brief default limit of the number of nodes in syntax tree.
    static constexpr size_type default_tree_node_limit = 0;

    /// @brief default limit of syntax tree depth.
    static constexpr size_type default_tree_depth_limit = 0;

    /// @brief default value of whether description comments are enabled for each declaration.
    static constexpr bool default_enable_description_comments = true;

    /**
     * @brief creates a new instance.
     */
    sql_parser_options();

    /**
     * @brief returns the max number of next token candidates to display on error.
     * @return the max number of candidates
     * @return 0 if displaying the candidates is disabled
     * @see default_max_expected_candidates
     */
    [[nodiscard]] size_type& max_expected_candidates() noexcept;

    /// @copydoc max_expected_candidates()
    [[nodiscard]] size_type const& max_expected_candidates() const noexcept;

    /**
     * @brief returns limits of each syntactic element.
     * @details the limits are used to restrict the number of elements in the AST.
     *      Each default limit is 0, which means no limit.
     * @return the map of limits of each syntactic element
     */
    [[nodiscard]] sql_parser_element_map<size_type>& element_limits() noexcept;

    /// @copydoc element_limits()
    [[nodiscard]] sql_parser_element_map<size_type> const& element_limits() const noexcept;

    /**
     * @brief returns the limit of the number of nodes in syntax tree.
     * @return the limit of the number of nodes in syntax tree
     * @return 0 if the number of nodes is not limited
     * @see default_tree_node_limit
     * @note The number of nodes may be counted slightly larger than the actual one.
     */
    [[nodiscard]] size_type& tree_node_limit() noexcept;

    /// @copydoc tree_node_limit()
    [[nodiscard]] size_type const& tree_node_limit() const noexcept;

    /**
     * @brief returns the limit of syntax tree depth.
     * @return the limit of syntax tree depth
     * @return 0 if the depth is not limited
     * @see default_tree_depth_limit
     * @attention If this is 0, the parser does not limit the depth of syntax tree while parsing,
     *      and destroying an extremely deep tree may exhaust the stack, even if tree_node_limit() is set.
     *      Otherwise, the parser stops as soon as a part of the tree exceeds the limit.
     */
    [[nodiscard]] size_type& tree_depth_limit() noexcept;

    /// @copydoc tree_depth_limit()
    [[nodiscard]] size_type const& tree_depth_limit() const noexcept;

    /**
     * @brief returns whether description comments are enabled.
     * @return true if the parser collects description comments for each declaration
     * @return false if the parser omits any description comments
     * @see default_enable_description_comments
     */
    [[nodiscard]] bool& enable_description_comments() noexcept;

    /// @copydoc enable_description_comments()
    [[nodiscard]] bool const& enable_description_comments() const noexcept;

    /**
     * @brief returns the debug level.
     * @return the debug level
     * @note this feature is only available for debug configurations
     */
    [[nodiscard]] int& debug() noexcept;

    /// @copydoc debug()
    [[nodiscard]] int const& debug() const noexcept;

private:
    int debug_ {};
    size_type max_expected_candidates_ { default_max_expected_candidates };
    std::unique_ptr<sql_parser_element_map<size_type>> element_limits_;
    size_type tree_node_limit_ { default_tree_node_limit };
    size_type tree_depth_limit_ { default_tree_depth_limit };
    bool enable_description_comments_ { default_enable_description_comments };
};

} // namespace mizugaki::parser
