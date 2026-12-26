#include <mizugaki/ast/query/ordered_expression.h>

#include <takatori/util/clonable.h>

#include <mizugaki/ast/common/serializers.h>

#include <mizugaki/ast/compare_utils.h>

namespace mizugaki::ast::query {

using ::takatori::util::clone_unique;

using common::clone_vector;

ordered_expression::ordered_expression(
        std::unique_ptr<ast::query::expression> expression,
        std::vector<common::sort_element> order_by,
        std::unique_ptr<scalar::expression> fetch_first,
        region_type region) noexcept :
    super { region },
    expression_ { std::move(expression) },
    order_by_ { std::move(order_by) },
    fetch_first_ { std::move(fetch_first) }
{}

ordered_expression::ordered_expression(
        ast::query::expression&& expression,
        std::initializer_list<common::sort_element> order_by,
        ::takatori::util::rvalue_ptr<scalar::expression> fetch_first,
        region_type region) :
    ordered_expression {
            clone_unique(std::move(expression)),
            decltype(order_by_) { order_by },
            clone_unique(fetch_first),
            region,
    }
{}

ordered_expression::ordered_expression(::takatori::util::clone_tag_t, ordered_expression const& other) :
    ordered_expression {
            clone_unique(other.expression_),
            clone_vector(other.order_by_),
            clone_unique(other.fetch_first_),
            other.region(),
    }
{}

ordered_expression::ordered_expression(::takatori::util::clone_tag_t, ordered_expression&& other) :
    ordered_expression {
            clone_unique(std::move(other.expression_)),
            clone_vector(std::move(other.order_by_)),
            clone_unique(std::move(other.fetch_first_)),
            other.region(),
    }
{}

ordered_expression* ordered_expression::clone() const& {
    return new ordered_expression(::takatori::util::clone_tag, *this); // NOLINT
}

ordered_expression* ordered_expression::clone() && {
    return new ordered_expression(::takatori::util::clone_tag, std::move(*this)); // NOLINT
}

expression::node_kind_type ordered_expression::node_kind() const noexcept {
    return tag;
}

std::unique_ptr<ast::query::expression>& ordered_expression::expression() noexcept {
    return expression_;
}

std::unique_ptr<ast::query::expression> const& ordered_expression::expression() const noexcept {
    return expression_;
}

std::vector<common::sort_element>& ordered_expression::order_by() noexcept {
    return order_by_;
}

std::vector<common::sort_element> const& ordered_expression::order_by() const noexcept {
    return order_by_;
}

std::unique_ptr<scalar::expression>& ordered_expression::fetch_first() noexcept {
    return fetch_first_;
}

std::unique_ptr<scalar::expression> const& ordered_expression::fetch_first() const noexcept {
    return fetch_first_;
}

bool operator==(ordered_expression const& a, ordered_expression const& b) noexcept {
    if (std::addressof(a) == std::addressof(b)) {
        return true;
    }
    return eq(a.expression_, b.expression_)
            && eq(a.order_by_, b.order_by_)
            && eq(a.fetch_first_, b.fetch_first_);
}

bool operator!=(ordered_expression const& a, ordered_expression const& b) noexcept {
    return !(a == b);
}

bool ordered_expression::equals(ast::query::expression const& other) const noexcept {
    return other.node_kind() == tag
            && *this == unsafe_downcast<type_of_t<tag>>(other);
}

void ordered_expression::serialize(takatori::serializer::object_acceptor& acceptor) const {
    using namespace common::serializers;
    using namespace std::string_view_literals;
    auto obj = struct_block(acceptor, *this);
    property(acceptor, "expression"sv, expression_);
    property(acceptor, "order_by"sv, order_by_);
    property(acceptor, "fetch_first"sv, fetch_first_);
    region_property(acceptor, *this);
}

std::ostream& operator<<(std::ostream& out, ordered_expression const& value) {
    return common::serializers::print(out, value);
}

} // namespace mizugaki::ast::query
