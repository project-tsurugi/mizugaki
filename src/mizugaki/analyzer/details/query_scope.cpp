#include <mizugaki/analyzer/details/query_scope.h>

#include <algorithm>

#include <yugawara/binding/factory.h>

namespace mizugaki::analyzer::details {

namespace descriptor = ::takatori::descriptor;

using ::takatori::util::optional_ptr;

query_scope::query_scope(query_scope& outer, query_scope_kind kind) noexcept :
    outer_ { outer },
    kind_ { kind }
{}

optional_ptr<query_scope> query_scope::outer() noexcept {
    return outer_;
}

query_scope_kind query_scope::kind() const noexcept {
    return kind_;
}

std::vector<query_scope::parameter_type>& query_scope::list_parameters() noexcept {
    return parameters_;
}

std::vector<query_scope::parameter_type> const& query_scope::list_parameters() const noexcept {
    return parameters_;
}

descriptor::variable& query_scope::add_parameter(descriptor::variable const& variable) {
    auto iter = std::find_if(
            parameters_.begin(),
            parameters_.end(),
            [&](auto const& pair) {
                return variable == std::get<0>(pair);
            });
    if (iter != parameters_.end()) {
        return std::get<1>(*iter);
    }
    ::yugawara::binding::factory factory {};
    auto parameter = factory.frame_variable(variable);
    auto&& entry = parameters_.emplace_back(variable, std::move(parameter));
    return std::get<1>(entry);
}

} // namespace mizugaki::analyzer::details
