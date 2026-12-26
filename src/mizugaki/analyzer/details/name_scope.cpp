#include <mizugaki/analyzer/details/name_scope.h>

#include <takatori/util/print_support.h>
#include <takatori/util/optional_print_support.h>

namespace mizugaki::analyzer::details {

using ::takatori::util::double_pointer_extractor;
using ::takatori::util::optional_ptr;
using ::takatori::util::reference_list_view;

name_scope::name_scope(query_scope& query, optional_ptr<name_scope> parent) noexcept :
    query_ { query },
    parent_ { std::move(parent) }
{}

query_scope& name_scope::query() const noexcept {
    return query_;
}

optional_ptr<name_scope>& name_scope::parent() noexcept {
    return parent_;
}

optional_ptr<name_scope const> name_scope::parent() const noexcept {
    return parent_;
}

reference_list_view<double_pointer_extractor<relation_info>> name_scope::references() noexcept {
    return reference_list_view<double_pointer_extractor<relation_info>> { relations_ };
}

reference_list_view<double_pointer_extractor<relation_info const>> name_scope::references() const noexcept {
    return reference_list_view<double_pointer_extractor<relation_info const>> { relations_ };
}

void name_scope::reserve(std::size_t size) {
    relations_.reserve(size);
    name_map_.reserve(size);
    reference_map_.reserve(size);
}

relation_info& name_scope::add(relation_info info) {
    return add_reference(owned_.emplace_back(std::move(info)));
}

relation_info& name_scope::add_reference(relation_info& info) {
    auto position = relations_.size();
    auto&& added = *relations_.emplace_back(std::addressof(info));

    if (auto&& id = added.identifier(); !id.empty()) {
        if (auto [it, success] = name_map_.try_emplace(id, position); !success) {
            it.value() = ambiguous;
        }
    } else if (auto ref = added.declaration()) {
        auto&& name = ref->simple_name();
        if (auto [it, success] = name_map_.try_emplace(std::string { name }, position); !success) {
            it.value() = ambiguous;
        }
        if (auto [it, success] = reference_map_.try_emplace(ref.get(), position); !success) {
            it.value() = ambiguous;
        }
    }
    return added;
}

name_scope::result_type name_scope::find(std::string_view identifier) {
    if (auto pos = find_internal(identifier)) {
        if (*pos == ambiguous) {
            return result_type::ambiguous;
        }
        return *relations_[*pos];
    }
    return {};
}

name_scope::const_result_type name_scope::find(std::string_view identifier) const {
    if (auto pos = find_internal(identifier)) {
        if (*pos == ambiguous) {
            return const_result_type::ambiguous;
        }
        return *relations_[*pos];
    }
    return {};
}

name_scope::result_type name_scope::find(::yugawara::storage::relation const& relation) {
    if (auto pos = find_internal(relation)) {
        if (*pos == ambiguous) {
            return result_type::ambiguous;
        }
        return *relations_[*pos];
    }
    return {};
}

name_scope::const_result_type name_scope::find(::yugawara::storage::relation const& relation) const {
    if (auto pos = find_internal(relation)) {
        if (*pos == ambiguous) {
            return const_result_type::ambiguous;
        }
        return *relations_[*pos];
    }
    return {};
}

std::optional<name_scope::position_type> name_scope::find_internal(std::string_view identifier) const {
    auto&& map = name_map_;
    if (auto it = map.find(identifier); it != map.end()) {
        return it.value();
    }
    return {};
}

std::optional<name_scope::position_type> name_scope::find_internal(::yugawara::storage::relation const& relation) const {
    auto&& map = reference_map_;
    if (auto it = map.find(std::addressof(relation)); it != map.end()) {
        return it.value();
    }
    return {};
}


bool name_scope::add(std::string name, std::shared_ptr<query_info const> query) { // NOLINT(performance-unnecessary-value-param)
    auto [it, added] = query_map_.try_emplace(std::move(name), std::move(query));
    (void) it;
    return added;
}

std::shared_ptr<query_info const> name_scope::find_query(std::string_view name) const {
    if (auto it = query_map_.find(name); it != query_map_.end())  {
        return it.value();
    }
    return {};
}

std::ostream& operator<<(std::ostream& out, name_scope const& value) {
    using ::takatori::util::print_support;
    return out << "name_scope("
               << "this=" << &value << ", "
               << "query=" << std::addressof(value.query()) << ", "
               << "parent=" << value.parent().get() << ", "
               << "references=" << print_support { value.references() } << ")";
}

} // namespace mizugaki::analyzer::details
