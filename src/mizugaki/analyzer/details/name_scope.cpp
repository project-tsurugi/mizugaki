#include <mizugaki/analyzer/details/name_scope.h>

#include <algorithm>

#include <takatori/util/fail.h>
#include <takatori/util/print_support.h>
#include <takatori/util/optional_print_support.h>

#include <yugawara/binding/factory.h>

namespace mizugaki::analyzer::details {

namespace descriptor = ::takatori::descriptor;

using ::takatori::util::double_pointer_extractor;
using ::takatori::util::optional_ptr;
using ::takatori::util::reference_list_view;

name_scope::name_scope(name_scope_feature_set features):
    features_ { features }
{}

name_scope::name_scope(name_scope& parent, name_scope_feature_set features):
    parent_ { parent },
    features_ { features }
{}

name_scope::name_scope(optional_ptr<name_scope> parent):
    parent_ { std::move(parent) }
{}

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

name_scope_feature_set& name_scope::features() noexcept {
    return features_;
}

name_scope_feature_set name_scope::features() const noexcept {
    return features_;
}

std::vector<std::tuple<descriptor::variable, descriptor::variable>>& name_scope::list_parameters() {
    return parameters_;
}

std::vector<std::tuple<descriptor::variable, descriptor::variable>> const& name_scope::list_parameters() const {
    return parameters_;
}

descriptor::variable& name_scope::add_parameter(descriptor::variable const& free_variable) {
    auto iter = std::find_if(
            parameters_.begin(),
            parameters_.end(),
            [&](auto const& pair) {
                return free_variable == std::get<0>(pair);
            });
    if (iter != parameters_.end()) {
        return std::get<1>(*iter);
    }
    ::yugawara::binding::factory factory {};
    auto parameter = factory.frame_variable(free_variable);
    auto&& entry = parameters_.emplace_back(free_variable, std::move(parameter));
    return std::get<1>(entry);
}

std::ostream& operator<<(std::ostream& out, name_scope const& value) {
    using ::takatori::util::print_support;
    return out << "name_scope("
               << "this=" << &value << ", "
               << "parent=" << value.parent().get() << ", "
               << "references=" << print_support { value.references() } << ")";
}

} // namespace mizugaki::analyzer::details
