#pragma once

#include <exception>
#include <limits>
#include <optional>
#include <type_traits>

#include <cstddef>

#include <mizugaki/ast/common/sort_element.h>
#include <mizugaki/ast/common/vector.h>
#include <mizugaki/ast/node.h>
#include <mizugaki/ast/name/name.h>
#include <mizugaki/ast/name/simple.h>
#include <mizugaki/ast/query/expression.h>
#include <mizugaki/ast/type/type.h>
#include <mizugaki/ast/scalar/expression.h>
#include <mizugaki/ast/statement/statement.h>

#include <mizugaki/parser/sql_parser_result.h>
#include <mizugaki/parser/sql_parser_code.h>
#include <mizugaki/parser/sql_parser_element_kind.h>
#include <mizugaki/parser/sql_tree_height_counter.h>

namespace mizugaki::parser {

class sql_driver {
public:
    using document_type = ::takatori::document::document;
    using result_type = sql_parser_result;

    using diagnostic_code_type = sql_parser_code;

    using location_type = ast::node_region;

    using element_kind = sql_parser_element_kind;

    static constexpr std::size_t max_size { std::numeric_limits<std::size_t>::max() - 1U };

    template<class T>
    using node_ptr = std::unique_ptr<T>;

    /**
     * @brief an exception which aborts parsing, because the syntax tree exceeds the limits of tree_counter().
     * @details The diagnostic is stored into result() before this is thrown.
     */
    class tree_limit_exceeded : public std::exception {
    public:
        [[nodiscard]] char const* what() const noexcept override {
            return "SQL syntax tree exceeds the limits";
        }
    };

    explicit sql_driver(::takatori::util::maybe_shared_ptr<document_type const> document) noexcept;

    [[nodiscard]] ::takatori::util::maybe_shared_ptr<document_type const> const& document() const noexcept;

    [[nodiscard]] result_type& result() noexcept;

    [[nodiscard]] result_type const& result() const noexcept;

    void success(std::vector<node_ptr<ast::statement::statement>> statements);

    void error(
            diagnostic_code_type code,
            location_type location,
            result_type::message_type message);

    void add_comment(location_type location);

    void add_comment_separator(location_type location);

    void add_placeholder_mark(location_type token);

    [[nodiscard]] std::size_t find_placeholder_mark(location_type token) const;

    [[nodiscard]] std::size_t& max_expected_candidates() noexcept;

    [[nodiscard]] ::takatori::util::optional_ptr<sql_parser_element_map<std::size_t> const>& element_limits() noexcept;

    [[nodiscard]] std::vector<location_type>& comments() noexcept;

    [[nodiscard]] std::vector<location_type> const& comments() const noexcept;

    [[nodiscard]] std::vector<location_type> leading_comments(location_type token) const;

    [[nodiscard]] std::vector<location_type> following_comments(location_type token) const;

    [[nodiscard]] bool& enable_description_comments() noexcept;

    [[nodiscard]] location_type leading_description_comment(location_type token) const;

    /**
     * @brief returns the counter of the syntax tree, which accepts individual nodes created by node().
     * @return the tree counter, which is disabled by default
     */
    [[nodiscard]] sql_tree_height_counter& tree_counter() noexcept;

    /**
     * @brief creates a new node, and passes it to tree_counter().
     * @tparam T the node type
     * @tparam Args the constructor parameter types
     * @param args the constructor arguments
     * @return the created node
     * @throws tree_limit_exceeded if the node exceeds the limits of tree_counter()
     */
    template<class T, class... Args>
    [[nodiscard]] node_ptr<T> node(Args&&... args) {
        auto result = std::make_unique<T>(std::forward<Args>(args)...);
        if constexpr (std::is_base_of_v<ast::node, T>) {
            check_tree_limits(*result);
        }
        return result;
    }

    template<class T>
    [[nodiscard]] std::vector<node_ptr<T>> node_vector(std::size_t capacity = 0) {
        std::vector<node_ptr<T>> result {};
        result.reserve(capacity);
        return result;
    }

    template<class T, class... Args>
    [[nodiscard]] std::vector<node_ptr<T>> to_node_vector(Args&&... args) {
        auto result = node_vector<T>(sizeof...(args));
        (..., result.emplace_back(std::forward<Args>(args)));
        return result;
    }

    template<class T>
    [[nodiscard]] std::vector<T> element_vector(std::size_t capacity = 0) {
        std::vector<T> result {};
        result.reserve(capacity);
        return result;
    }

    [[nodiscard]] std::optional<std::size_t> to_size(ast::common::chars const& str, location_type location);

    [[nodiscard]] bool check_regular_identifier(ast::common::chars const& str);

    [[nodiscard]] bool check_delimited_identifier(ast::common::chars const& str);

    [[nodiscard]] std::string_view image(location_type location);

    [[nodiscard]] ast::common::chars parse_regular_identifier(ast::common::chars str);

    [[nodiscard]] ast::common::chars parse_delimited_identifier(ast::common::chars const& str);

    [[nodiscard]] node_ptr<ast::name::simple> to_regular_identifier(ast::common::chars str, location_type location);

    [[nodiscard]] node_ptr<ast::name::simple> to_delimited_identifier(
            ast::common::chars const& str,
            location_type location);

    [[nodiscard]] node_ptr<ast::scalar::expression> try_merge_identifier_chain(
            node_ptr<ast::scalar::expression>& qualifier,
            node_ptr<ast::name::simple>& identifier);

    [[nodiscard]] node_ptr<ast::name::name> try_build_identifier_chain(
            node_ptr<ast::scalar::expression>& qualifier,
            node_ptr<ast::name::simple>& identifier);

    [[nodiscard]] node_ptr<ast::type::type> try_build_type(node_ptr<ast::scalar::expression>& expr);

    [[nodiscard]] node_ptr<ast::scalar::expression> try_fold_literal(node_ptr<ast::scalar::expression> expression);

    /**
     * @brief builds a query expression with ORDER BY and LIMIT.
     * @param expression the body expression
     * @param order_by the elements of ORDER BY, or empty if it is not specified
     * @param fetch_first the operand of LIMIT, or empty if it is not specified
     * @param location the location of the whole expression
     * @return the built expression
     * @return the body expression itself if neither of them is specified
     */
    [[nodiscard]] node_ptr<ast::query::expression> build_ordered_expression(
            node_ptr<ast::query::expression> expression,
            std::vector<ast::common::sort_element> order_by,
            node_ptr<ast::scalar::expression> fetch_first,
            location_type location);

    template<class T>
    [[nodiscard]] bool validate(location_type location, std::vector<T> const& elements, element_kind kind) {
        return validate_count(location, elements.size(), kind);
    }

    [[nodiscard]] bool validate_count(location_type location, std::size_t size, element_kind kind);

private:
    ::takatori::util::maybe_shared_ptr<document_type const> document_;
    std::vector<location_type> comments_ {};
    std::vector<location_type::position_type> comment_separators_ {};
    bool saw_comments_ { false };
    location_type last_comment_separator_ {};
    std::vector<location_type::position_type> placeholder_marks_ {};
    result_type result_ {};

    std::size_t max_expected_candidates_ {};
    ::takatori::util::optional_ptr<sql_parser_element_map<std::size_t> const> element_limits_;
    bool enable_description_comments_ { true };
    sql_tree_height_counter tree_counter_ { 0, 0 };

    /**
     * @brief checks whether the syntax tree exceeds the limits of tree_counter(), by passing the node to it.
     * @details Call this again after replacing the children of the node.
     * @tparam T the node type
     * @param element the target node
     * @throws tree_limit_exceeded if the node exceeds the limits of tree_counter()
     */
    template<class T>
    void check_tree_limits(T const& element) {
        if (auto diagnostic = tree_counter_.accept(element)) {
            result_ = std::move(*diagnostic);
            throw tree_limit_exceeded {};
        }
    }

    [[nodiscard]] std::vector<location_type> comments_in_range(
            location_type::position_type from,
            location_type::position_type to) const;
};

} // namespace sandbox
