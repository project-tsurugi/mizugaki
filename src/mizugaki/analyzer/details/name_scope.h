#pragma once

#include <deque>
#include <functional>
#include <vector>

#include <tsl/hopscotch_map.h>

#include <takatori/util/optional_ptr.h>
#include <takatori/util/reference_extractor.h>
#include <takatori/util/reference_list_view.h>

#include <yugawara/storage/relation.h>

#include <mizugaki/analyzer/details/relation_info.h>

#include "find_element_result.h"
#include "query_info.h"
#include "query_scope.h"

namespace mizugaki::analyzer::details {

/**
 * @brief represents names which are available in a query, or in a part of it.
 * @details This can have the parent scope, which belongs to the same query, or its outer query.
 *      The member functions only find names declared in this scope. The functions in analyze_name.h also
 *      search the ancestor scopes, and nearer ones take precedence.
 *      Note that, even if a variable was found in the ancestors, it may not be available in the query.
 *      It depends on the relationship between the queries, which query_scope represents.
 */
class name_scope {
public:
    using result_type = find_element_result<relation_info>;
    using const_result_type = find_element_result<relation_info const>;
    using position_type = std::size_t;

    /**
     * @brief creates a new empty instance.
     * @param query the query which the names in this scope belong to
     * @param parent the parent scope, which belongs to the same query or its outer query
     */
    explicit name_scope(
            query_scope& query,
            ::takatori::util::optional_ptr<name_scope> parent = {}) noexcept;

    ~name_scope() = default;
    name_scope(name_scope const&) = delete;
    name_scope(name_scope&&) = delete;
    name_scope& operator=(name_scope const&) = delete;
    name_scope& operator=(name_scope&&) = delete;

    /**
     * @brief returns the query which the names in this scope belong to.
     * @return the query
     */
    [[nodiscard]] query_scope& query() const noexcept;

    [[nodiscard]] ::takatori::util::optional_ptr<name_scope>& parent() noexcept;
    [[nodiscard]] ::takatori::util::optional_ptr<name_scope const> parent() const noexcept;
    [[nodiscard]] ::takatori::util::reference_list_view<::takatori::util::double_pointer_extractor<relation_info>> references() noexcept;
    [[nodiscard]] ::takatori::util::reference_list_view<::takatori::util::double_pointer_extractor<relation_info const>> references() const noexcept;

    void reserve(std::size_t size);

    /**
     * @brief adds a relation into this scope.
     * @details this scope takes the ownership of the relation.
     * @param info the relation
     * @return the added relation
     * @see add_reference()
     */
    relation_info& add(relation_info info);

    /**
     * @brief adds a relation into this scope, without taking its ownership.
     * @details this is equivalent to add(), but avoids copying the relation
     *      which the caller keeps during this scope is in use.
     * @attention the relation must not be moved nor destroyed while this scope is in use.
     * @param info the relation
     * @return the added relation
     * @see add()
     */
    relation_info& add_reference(relation_info& info);

    [[nodiscard]] result_type find(std::string_view identifier);
    [[nodiscard]] const_result_type find(std::string_view identifier) const;
    [[nodiscard]] result_type find(::yugawara::storage::relation const& relation);
    [[nodiscard]] const_result_type find(::yugawara::storage::relation const& relation) const;


    /**
     * @brief adds a query info with the given name.
     * @param name the query name
     * @param query the query info
     * @return true if successfully added
     * @return false if there is already a query with the same name in this scope
     */
    [[nodiscard]] bool add(std::string name, std::shared_ptr<query_info const> query);

    /**
     * @brief finds a query info with the given name in this scope.
     * @attention this does not look up from the parent scopes.
     * @param name the query name
     * @return the found query info
     * @return empty if not found
     */
    [[nodiscard]] std::shared_ptr<query_info const> find_query(std::string_view name) const;

private:
    static constexpr position_type ambiguous = std::numeric_limits<position_type>::max();

    std::reference_wrapper<query_scope> query_;
    ::takatori::util::optional_ptr<name_scope> parent_ {};
    std::deque<relation_info> owned_ {};
    std::vector<relation_info*> relations_ {};
    ::tsl::hopscotch_map<std::string, position_type, std::hash<std::string_view>, std::equal_to<>> name_map_ {};
    ::tsl::hopscotch_map<yugawara::storage::relation const*, position_type> reference_map_ {};
    ::tsl::hopscotch_map<
            std::string,
            std::shared_ptr<query_info const>,
            std::hash<std::string_view>,
            std::equal_to<>> query_map_ {};

    [[nodiscard]] std::optional<position_type> find_internal(std::string_view identifier) const;
    [[nodiscard]] std::optional<position_type> find_internal(::yugawara::storage::relation const& relation) const;
};

std::ostream& operator<<(std::ostream& out, name_scope const& value);

} // namespace mizugaki::analyzer::details
