#include <mizugaki/analyzer/details/analyze_scalar_expression.h>

#include <optional>
#include <string>
#include <vector>

#include <takatori/type/primitive.h>
#include <takatori/type/character.h>
#include <takatori/type/date.h>
#include <takatori/type/time_of_day.h>
#include <takatori/type/time_point.h>

#include <takatori/value/primitive.h>
#include <takatori/value/character.h>

#include <takatori/scalar/immediate.h>
#include <takatori/scalar/cast.h>
#include <takatori/scalar/unary.h>
#include <takatori/scalar/binary.h>
#include <takatori/scalar/compare.h>
#include <takatori/scalar/conditional.h>
#include <takatori/scalar/coalesce.h>
#include <takatori/scalar/variable_reference.h>
#include <takatori/scalar/let.h>
#include <takatori/scalar/match.h>
#include <takatori/scalar/function_call.h>

#include <takatori/relation/graph.h>

#include <takatori/util/downcast.h>
#include <takatori/util/exception.h>
#include <takatori/util/finalizer.h>
#include <takatori/util/string_builder.h>

#include <yugawara/analyzer/balanced_binary.h>
#include <yugawara/binding/factory.h>
#include <yugawara/type/conversion.h>

#include <yugawara/extension/scalar/aggregate_function_call.h>
#include <yugawara/extension/scalar/subquery.h>
#include <yugawara/extension/scalar/exists.h>
#include <yugawara/extension/scalar/quantified_compare.h>

#include <mizugaki/ast/scalar/dispatch.h>
#include <mizugaki/ast/literal/boolean.h>
#include <mizugaki/ast/query/table_value_constructor.h>

#include <mizugaki/analyzer/details/analyze_literal.h>
#include <mizugaki/analyzer/details/analyze_name.h>
#include <mizugaki/analyzer/details/analyze_type.h>
#include <mizugaki/analyzer/details/analyze_query_expression.h>

#include "extract_function_constants.h"
#include "name_print_support.h"

namespace mizugaki::analyzer::details {

namespace tscalar = ::takatori::scalar;
namespace ttype = ::takatori::type;

using ::takatori::util::string_builder;
using ::takatori::util::unsafe_downcast;

using result_type = analyze_scalar_expression_result;

namespace {

class engine {
public:
    explicit engine(
            analyzer_context& context,
            query_scope& scope) noexcept :
        context_ { context },
        scope_ { scope }
    {}

    [[nodiscard]] result_type process(
            ast::scalar::expression const& expression,
            value_context const& value_context) {
        auto r = dispatch(expression, value_context);
        if (!r) {
            return {};
        }
        if (!validate(*r)) {
            return {};
        }
        return result_type {
                std::move(r),
                saw_aggregate_,
        };
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::expression const& expr,
            value_context const&) {
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported scalar expression: " << expr
                        << string_builder::to_string,
                expr.region());
        return {};
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::literal_expression const& expr,
            value_context const& val) {
        return analyze_literal(context_, *expr.value(), val.find(0));
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::variable_reference const& expr,
            value_context const&) {
        return analyze_variable_name(context_, *expr.name(), scope_);
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::host_parameter_reference const& expr,
            value_context const&) {
        // NOTE: keep the case of host parameter names
        std::string_view identifier = expr.name()->identifier();
        if (!context_.options()->host_parameter_declaration_starts_with_colon()) {
            // The host parameter looking for does not start with colon.
            // We try to trim the leading colon in the expression.
            if (!identifier.empty() && identifier[0] == ':') {
                identifier.remove_prefix(1);
            }
        }
        if (auto placeholders = context_.placeholders()) {
            if (auto value = placeholders->find(identifier)) {
                auto result = value->resolve();
                result->region() = context_.convert(expr.region());
                return result;
            }
        }
        if (auto host_parameters = context_.host_parameters()) {
            if (auto variable = host_parameters->find(identifier)) {
                auto descriptor = context_.bless(factory_(std::move(variable)), expr.region());
                return context_.create<tscalar::variable_reference>(
                        expr.region(),
                        std::move(descriptor));
            }
        }
        context_.report(
                sql_analyzer_code::variable_not_found,
                string_builder {}
                        << "placeholder is not found: "
                        << print_support { *expr.name() }
                        << string_builder::to_string,
                expr.region());
        return {};
    }

    // FIXME: impl field reference

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::case_expression const& expr,
            value_context const& context) {
        if (expr.when_clauses().empty()) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    "when clause list must not empty",
                    expr.region());
            return {};
        }

        std::optional<tscalar::let::variable> variable {};
        if (expr.operand()) {
            auto r = process(*expr.operand(), {});
            if (!r) {
                return {};
            }
            auto v = context_.local_variable(*expr.operand());
            variable.emplace(std::move(v), r.release());
        }

        std::vector<tscalar::conditional::alternative> alternatives {};
        alternatives.reserve(expr.when_clauses().size());
        for (auto&& alternative : expr.when_clauses()) {
            auto r_when = process(*alternative.when(), {});
            if (!r_when) {
                return {};
            }
            auto r_then = process(*alternative.result(), context);
            if (!r_then) {
                return {};
            }
            std::unique_ptr<tscalar::expression> condition {};
            if (variable) {
                // simple case -> operand = when
                condition = context_.create<tscalar::compare>(
                        alternative.when()->region(),
                        tscalar::comparison_operator::equal,
                        context_.create<tscalar::variable_reference>(
                                variable->value().region(),
                                variable->variable()),
                        r_when.release());
            } else {
                // searched case -> just when
                condition = r_when.release();
            }
            alternatives.emplace_back(std::move(condition), r_then.release());
        }

        std::unique_ptr<tscalar::expression> default_expr {};
        if (expr.default_result()) {
            auto r = process(*expr.default_result(), context);
            if (!r) {
                return {};
            }
            default_expr = r.release();
        }

        auto body = context_.create<tscalar::conditional>(
                expr.region(),
                std::move(alternatives),
                std::move(default_expr));

        std::unique_ptr<tscalar::expression> result {};
        if (variable) {
            std::vector<tscalar::let::variable> variables {};
            variables.reserve(1);
            variables.emplace_back(std::move(*variable));
            result = context_.create<tscalar::let>(
                    expr.region(),
                    std::move(variables),
                    std::move(body));
        } else {
            result = std::move(body);
        }
        return result;
    }


    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::cast_expression const& expr,
            value_context const&) {
        if (expr.operator_kind() != ast::scalar::cast_operator::cast) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    string_builder {}
                            << "unsupported cast type: "
                            << expr.operator_kind()
                            << string_builder::to_string,
                    expr.operator_kind().region());
            return {};
        }
        auto operand = process(*expr.operand(), {});
        if (!operand) {
            return {};
        }
        auto type = analyze_type(context_, *expr.type());
        if (!type) {
            return {};
        }
        auto result = context_.create<tscalar::cast>(
                expr.region(),
                std::move(type),
                tscalar::cast::loss_policy_type::ignore,
                operand.release());
        return result;
    }

    // FIXME: impl unary AT LOCAL
    // FIXME: impl unary DEFEF

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::unary_expression const& expr,
            value_context const&) {
        auto operator_ = convert(expr.operator_kind());
        if (!operator_) {
            return {};
        }
        auto operand = process(*expr.operand(), {});
        if (!operand) {
            return {};
        }
        auto result = context_.create<tscalar::unary>(
                expr.region(),
                *operator_,
                operand.release());
        return result;
    }

    [[nodiscard]] std::optional<tscalar::unary_operator> convert(
            ast::common::regioned<ast::scalar::unary_operator> const& source) {
        using from = ast::scalar::unary_operator;
        using to = tscalar::unary_operator;
        switch (*source) {
            case from::plus:
                return to::plus;
            case from::minus:
                return to::sign_inversion;
            case from::not_:
                return to::conditional_not;
            default:
                break;
        }
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported unary operator: " << source
                        << string_builder::to_string,
                source.region());
        return {};
    }

    // FIXME: impl binary []
    // FIXME: impl AT TIME ZONE

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::binary_expression const& expr,
            value_context const&) {
        if (expr.operator_kind() == ast::scalar::binary_operator::is ||
                expr.operator_kind() == ast::scalar::binary_operator::is_not) {
            return process_is(expr, {});
        }

        auto operator_ = convert(expr.operator_kind());
        if (!operator_) {
            return {};
        }
        auto left = process(*expr.left(), {});
        if (!left) {
            return {};
        }
        auto right = process(*expr.right(), {});
        if (!right) {
            return {};
        }
        auto result = context_.create<tscalar::binary>(
                expr.region(),
                *operator_,
                left.release(),
                right.release());
        return result;
    }

    [[nodiscard]] std::optional<tscalar::binary_operator> convert(
            ast::common::regioned<ast::scalar::binary_operator> const& source) {
        using from = ast::scalar::binary_operator;
        using to = tscalar::binary_operator;
        switch (*source) {
            case from::plus:
                return to::add;
            case from::minus:
                return to::subtract;
            case from::asterisk:
                return to::multiply;
            case from::solidus:
                return to::divide;
            case from::percent:
                return to::remainder;
            case from::concatenation:
                return to::concat;
            case from::and_:
                return to::conditional_and;
            case from::or_:
                return to::conditional_or;
            default:
                break;
        }
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported unary operator: " << source
                        << string_builder::to_string,
                source.region());
        return {};
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> process_is(
            ast::scalar::binary_expression const& expr,
            value_context const&) {
        auto&& right = *expr.right();
        if (right.node_kind() != ast::scalar::kind::literal_expression) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    string_builder {}
                            << "unsupported right operand for IS/IS NOT: "
                            << right.node_kind()
                            << string_builder::to_string,
                    right.region());
            return {};
        }
        auto&& literal = unsafe_downcast<ast::scalar::literal_expression>(right);
        auto operator_ = convert_is_right(*literal.value());
        if (!operator_) {
            return {};
        }
        auto left = process(*expr.left(), {});
        if (!left) {
            return {};
        }
        auto result = context_.create<tscalar::unary>(
                expr.region(),
                *operator_,
                left.release());
        if (expr.operator_kind() == ast::scalar::binary_operator::is_not) {
            // negate the logic
            result = context_.create<tscalar::unary>(
                    expr.region(),
                    tscalar::unary_operator::conditional_not,
                    std::move(result));
        }
        return result;
    }

    [[nodiscard]] std::optional<tscalar::unary_operator> convert_is_right(
            ast::literal::literal const& source) {
        using from = ast::literal::kind;
        using to = tscalar::unary_operator;
        switch (source.node_kind()) {
            case from::null:
                return to::is_null;
            case from::boolean:
                {
                    auto&& value = unsafe_downcast<ast::literal::boolean>(source);
                    switch (value.value()) {
                        case ast::literal::boolean_kind::true_:
                            return to::is_true;
                        case ast::literal::boolean_kind::false_:
                            return to::is_false;
                        case ast::literal::boolean_kind::unknown:
                            return to::is_unknown;
                        default:
                            break;
                    }
                }
                break;
            default:
                break;
        }
        context_.report(
                sql_analyzer_code::malformed_syntax,
                string_builder {}
                        << "unsupported right operand for IS/IS NOT: "
                        << source.node_kind()
                        << string_builder::to_string,
                source.region());
        return {};
    }

    // FIXME: impl OVERLAPS
    // FIXME: impl DISTINCT FROM
    // FIXME: impl <@
    // FIXME: impl @>
    // FIXME: impl &&

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::extract_expression const& expr,
            value_context const& context) {
        (void) context;
        // resolve operand
        auto operand = process(*expr.operand(), {});
        if (!operand) {
            return {};
        }
        auto operand_type = context_.resolve(*operand);
        if (!operand_type) {
            return {};
        }
        if (!validate_extract_field(expr, *operand_type)) {
            return {};
        }

        ::takatori::util::reference_vector<tscalar::expression> arguments {};
        std::vector<std::shared_ptr<ttype::data const>> argument_types {};
        if (extract_includes_second.contains(*expr.field())) {
            arguments.reserve(2);
            arguments.push_back(operand.release());
            arguments.push_back(extract_second_precision(expr));
            argument_types.reserve(2);
            argument_types.emplace_back(std::move(operand_type));
            argument_types.emplace_back(context_.types().get(ttype::int4 {}));
        } else {
            arguments.reserve(1);
            arguments.push_back(operand.release());
            argument_types.reserve(1);
            argument_types.emplace_back(std::move(operand_type));
        }

        ast::name::simple function_name { extract_function_name(expr.field()) };
        auto function_list = analyze_function_name(context_, function_name, arguments.size());
        std::vector<std::shared_ptr<::yugawara::function::declaration const>> function_candidates {};
        function_candidates.reserve(function_list.size());
        for (auto&& function: function_list) {
            if (!function->features().contains(::yugawara::function::function_feature::scalar_function)) {
                continue;
            }
            if (is_applicable(argument_types, function->shared_parameter_types())) {
                function_candidates.emplace_back(function);
            }
        }
        if (!function_candidates.empty()) {
            auto target = resolve_overload(function_name, function_candidates);
            if (!target) {
                return {};
            }
            auto result = context_.create<tscalar::function_call>(
                    expr.region(),
                    factory_(std::move(target)),
                    std::move(arguments));
            return result;
        }
        context_.report(
                sql_analyzer_code::function_not_found,
                string_builder {}
                    << "function not found: "
                    << "EXTRACT("
                    << *expr.field()
                    << " FROM ...)"
                    << ", delegated to \""
                    << print_support { function_name }
                    << "\""
                    << string_builder::to_string,
                expr.region());
        return {};
    }

    static constexpr ast::scalar::extract_field_kind_set extract_from_date {
            ast::scalar::extract_field_kind::year,
            ast::scalar::extract_field_kind::month,
            ast::scalar::extract_field_kind::day,
            ast::scalar::extract_field_kind::date,
            ast::scalar::extract_field_kind::year_to_month,
            ast::scalar::extract_field_kind::year_to_day,
    };

    static constexpr ast::scalar::extract_field_kind_set extract_from_time_of_day {
            ast::scalar::extract_field_kind::hour,
            ast::scalar::extract_field_kind::minute,
            ast::scalar::extract_field_kind::second,
    };

    static constexpr ast::scalar::extract_field_kind_set extract_from_time_point {
            ast::scalar::extract_field_kind::year,
            ast::scalar::extract_field_kind::month,
            ast::scalar::extract_field_kind::day,
            ast::scalar::extract_field_kind::hour,
            ast::scalar::extract_field_kind::minute,
            ast::scalar::extract_field_kind::second,
            ast::scalar::extract_field_kind::date,
            ast::scalar::extract_field_kind::year_to_month,
            ast::scalar::extract_field_kind::year_to_day,
            ast::scalar::extract_field_kind::year_to_hour,
            ast::scalar::extract_field_kind::year_to_minute,
            ast::scalar::extract_field_kind::year_to_second,
    };

    static constexpr ast::scalar::extract_field_kind_set extract_from_with_time_zone {
            ast::scalar::extract_field_kind::timezone_hour,
            ast::scalar::extract_field_kind::timezone_minute,
    };

    [[nodiscard]] bool validate_extract_field(
            ast::scalar::extract_expression const& expr,
            ttype::data const& operand_type) {
        switch (operand_type.kind()) {
            case ttype::date::tag:
                if (extract_from_date.contains(*expr.field())) {
                    return true;
                }
                break;
            case ttype::time_of_day::tag:
                if (unsafe_downcast<ttype::time_of_day>(operand_type).with_time_zone()
                        && extract_from_with_time_zone.contains(*expr.field())) {
                    return true;
                }
                if (extract_from_time_of_day.contains(*expr.field())) {
                    return true;
                }
                break;
            case ttype::time_point::tag:
                if (unsafe_downcast<ttype::time_point>(operand_type).with_time_zone()
                        && extract_from_with_time_zone.contains(*expr.field())) {
                    return true;
                }
                if (extract_from_time_point.contains(*expr.field())) {
                    return true;
                }
                break;
            default:
                break;
        }
        context_.report(
                sql_analyzer_code::function_not_found,
                string_builder {}
                    << "EXTRACT("
                    << *expr.field()
                    << " FROM ...) is not support for the operand type"
                    << string_builder::to_string,
                expr.region());
        return false;
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> extract_second_precision(
            ast::scalar::extract_expression const& expr) {
        std::size_t resolved_precision { extract_max_second_precision };
        if (auto precision = expr.subsecond_digits()) {
            resolved_precision = std::min(**precision, extract_max_second_precision);
        }
        auto result = context_.create<tscalar::immediate>(
                expr.region(),
                context_.values().get(::takatori::value::int4 {
                    static_cast<::takatori::value::int4::entity_type>(resolved_precision)
                }),
                context_.types().get(ttype::int4 {}));
        if (auto precision = expr.subsecond_digits(); precision && precision->region()) {
            result->region() = context_.convert(precision->region());
        }
        return result;
    }

    [[nodiscard]] std::string_view extract_function_name(
            ast::common::regioned<ast::scalar::extract_field_kind> field) {
        if (auto name = details::extract_function_name(*field); !name.empty()) {
            return name;
        }
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported comparison operator: " << *field
                        << string_builder::to_string,
                field.region());
        return {};
    }

    // FIXME: impl trim_expression
    // FIXME: impl value_constructor

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::subquery const& expr,
            value_context const&) {
        if (expr.context_kind() == ast::scalar::expression_context_kind::row) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "row subqueries are not yet supported",
                    expr.region());
            return {};
        }

        ::takatori::relation::graph_type subgraph {};

        auto original_features = scope_.features();
        scope_.features().insert(query_scope_feature::expose);
        ::takatori::util::finalizer restore_features {
                [&] {
                    scope_.features() = original_features;
                }
        };
        query_scope parameter_scope { scope_, { query_scope_feature::correlation } };
        auto query = analyze_query_expression(
                context_,
                subgraph,
                *expr.query(),
                parameter_scope,
                {}); // NOTE: don't propagate value context into subqueries
        if (!query) {
            return {};
        }
        auto&& relation = query.relation();
        if (relation.columns().size() != 1) {
            context_.report(
                    sql_analyzer_code::inconsistent_columns,
                    string_builder {}
                            << "subquery must return exactly one column, but got "
                            << relation.columns().size()
                            << string_builder::to_string,
                    expr.region());
            return {};
        }
        std::vector<::yugawara::extension::scalar::subquery::parameter_type> parameters {};
        parameters.reserve(parameter_scope.list_parameters().size());
        for (auto&& [source, destination] : parameter_scope.list_parameters()) {
            parameters.emplace_back(std::move(source), std::move(destination));
        }
        auto&& column = relation.columns().front();
        auto result = context_.create<::yugawara::extension::scalar::subquery>(
                expr.region(),
                std::move(subgraph),
                std::move(parameters),
                column.variable());
        return result;
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::comparison_predicate const& expr,
            value_context const&) {
        auto operator_ = convert(expr.operator_kind());
        if (!operator_) {
            return {};
        }
        auto left = process(*expr.left(), {});
        if (!left) {
            return {};
        }
        auto right = process(*expr.right(), {});
        if (!right) {
            return {};
        }
        auto result = context_.create<tscalar::compare>(
                expr.region(),
                *operator_,
                left.release(),
                right.release());
        return result;
    }

    [[nodiscard]] std::optional<tscalar::comparison_operator> convert(
            ast::common::regioned<ast::scalar::comparison_operator> const& source) {
        using from = ast::scalar::comparison_operator;
        using to = tscalar::comparison_operator;
        switch (*source) {
            case from::equals:
                return to::equal;
            case from::not_equals:
            case from::not_equals_alternative:
                return to::not_equal;
            case from::less_than:
                return to::less;
            case from::less_than_or_equals:
                return to::less_equal;
            case from::greater_than:
                return to::greater;
            case from::greater_than_or_equals:
                return to::greater_equal;
            default:
                break;
        }
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported comparison operator: " << source
                        << string_builder::to_string,
                source.region());
        return {};
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::quantified_comparison_predicate const& expr,
            value_context const&) {
        auto operator_ = convert(expr.operator_kind());
        if (!operator_) {
            return {};
        }
        auto quantifier = convert(expr.quantifier());
        if (!quantifier) {
            return {};
        }
        auto left = process(*expr.left(), {});
        if (!left) {
            return {};
        }
        ::takatori::relation::graph_type subgraph {};

        auto original_features = scope_.features();
        scope_.features().insert(query_scope_feature::expose);
        ::takatori::util::finalizer restore_features {
            [&] {
                scope_.features() = original_features;
            }
        };
        query_scope parameter_scope { scope_, { query_scope_feature::correlation } };
        auto query = analyze_query_expression(
                context_,
                subgraph,
                *expr.right(),
                parameter_scope,
                {}); // NOTE: don't propagate value context into subqueries
        if (!query) {
            return {};
        }
        auto&& relation = query.relation();
        if (relation.columns().size() != 1) {
            context_.report(
                    sql_analyzer_code::inconsistent_columns,
                    string_builder {}
                            << "subquery must return exactly one column, but got "
                            << relation.columns().size()
                            << string_builder::to_string,
                    expr.region());
            return {};
        }
        std::vector<::yugawara::extension::scalar::quantified_compare::parameter_type> parameters {};
        parameters.reserve(parameter_scope.list_parameters().size());
        for (auto&& [source, destination] : parameter_scope.list_parameters()) {
            parameters.emplace_back(std::move(source), std::move(destination));
        }
        auto&& column = relation.columns().front();
        auto result = context_.create<::yugawara::extension::scalar::quantified_compare>(
                expr.region(),
                *operator_,
                *quantifier,
                left.release(),
                std::move(subgraph),
                std::move(parameters),
                column.variable());
        return result;
    }

    [[nodiscard]] std::optional<tscalar::quantifier> convert(
            ast::common::regioned<ast::scalar::quantifier> const& source) {
        using from = ast::scalar::quantifier;
        using to = tscalar::quantifier;
        switch (*source) {
            case from::all:
                return to::all;
            case from::any:
            case from::some:
                return to::any;
            default:
                break;
        }
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported comparison operator: " << source
                        << string_builder::to_string,
                source.region());
        return {};
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::between_predicate const& expr,
            value_context const&) {
        auto target = process(*expr.target(), {});
        if (!target) {
            return {};
        }
        auto left = process(*expr.left(), {});
        if (!left) {
            return {};
        }
        auto right = process(*expr.right(), {});
        if (!right) {
            return {};
        }

        std::unique_ptr<tscalar::expression> result {};
        if (expr.operator_kind() == ast::scalar::between_operator::symmetric) {
            auto v_target = context_.local_variable(*expr.target());
            auto v_left = context_.local_variable(*expr.left());
            auto v_right = context_.local_variable(*expr.right());

            std::vector<tscalar::let::variable> variables {};
            variables.reserve(3);
            variables.emplace_back(v_target, target.release());
            variables.emplace_back(v_left, left.release());
            variables.emplace_back(v_right, right.release());

            auto forward = context_.create<tscalar::binary>(
                    expr.region(),
                    tscalar::binary_operator::conditional_and,
                    context_.create<tscalar::compare>(
                            expr.region(),
                            tscalar::comparison_operator::less_equal,
                            context_.create<tscalar::variable_reference>(expr.left()->region(), v_left),
                            context_.create<tscalar::variable_reference>(expr.target()->region(), v_target)),
                    context_.create<tscalar::compare>(
                            expr.region(),
                            tscalar::comparison_operator::less_equal,
                            context_.create<tscalar::variable_reference>(expr.target()->region(), v_target),
                            context_.create<tscalar::variable_reference>(expr.right()->region(), v_right)));
            auto backward = context_.create<tscalar::binary>(
                    expr.region(),
                    tscalar::binary_operator::conditional_and,
                    context_.create<tscalar::compare>(
                            expr.region(),
                            tscalar::comparison_operator::less_equal,
                            context_.create<tscalar::variable_reference>(expr.right()->region(), v_right),
                            context_.create<tscalar::variable_reference>(expr.target()->region(), v_target)),
                    context_.create<tscalar::compare>(
                            expr.region(),
                            tscalar::comparison_operator::less_equal,
                            context_.create<tscalar::variable_reference>(expr.target()->region(), v_target),
                            context_.create<tscalar::variable_reference>(expr.left()->region(), v_left)));
            auto body = context_.create<tscalar::binary>(
                    expr.operator_kind()->region(), // NOLINT(bugprone-unchecked-optional-access) - checked in surrounding if
                    tscalar::binary_operator::conditional_or,
                    std::move(forward),
                    std::move(backward));
            result = context_.create<tscalar::let>(
                    expr.region(),
                    std::move(variables),
                    std::move(body));
        } else {
            auto v_target = context_.local_variable(*expr.target());
            std::vector<tscalar::let::variable> variables {};
            variables.reserve(1);
            variables.emplace_back(v_target, target.release());

            result = context_.create<tscalar::let>(
                    expr.region(),
                    std::move(variables),
                    context_.create<tscalar::binary>(
                            expr.region(),
                            tscalar::binary_operator::conditional_and,
                            context_.create<tscalar::compare>(
                                    expr.region(),
                                    tscalar::comparison_operator::less_equal,
                                    left.release(),
                                    context_.create<tscalar::variable_reference>(expr.target()->region(), v_target)),
                            context_.create<tscalar::compare>(
                                    expr.region(),
                                    tscalar::comparison_operator::less_equal,
                                    context_.create<tscalar::variable_reference>(expr.target()->region(), v_target),
                                    right.release())));
        }
        if (*expr.is_not()) {
            result = context_.create<tscalar::unary>(
                    expr.is_not().region(),
                    tscalar::unary_operator::conditional_not,
                    std::move(result));
        }
        return result;
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::in_predicate const& expr,
            value_context const& context) {
        if (expr.right()->node_kind() == ast::query::table_value_constructor::tag) {
            return process_in_values(
                    expr,
                    unsafe_downcast<ast::query::table_value_constructor>(*expr.right()),
                    context);
        }
        return process_in_query(expr, context);
    }

private:
    [[nodiscard]] std::unique_ptr<tscalar::expression> process_in_values(
            ast::scalar::in_predicate const& expr,
            ast::query::table_value_constructor const& values,
            value_context const&) {
        if (values.elements().empty()) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    "IN predicate with values must not be empty",
                    values.region());
            return {};
        }

        auto left = process(*expr.left(), {});
        if (!left) {
            return {};
        }

        std::vector<std::unique_ptr<tscalar::expression>> elements {};
        elements.reserve(values.elements().size());
        for (auto&& element : values.elements()) {
            auto resolved = process(*element, {});
            if (!resolved) {
                return {};
            }
            elements.emplace_back(resolved.release());
        }

        auto v_target = context_.local_variable(*expr.left());
        std::vector<tscalar::let::variable> variables {};
        variables.reserve(1);
        variables.emplace_back(v_target, left.release());

        std::vector<std::unique_ptr<tscalar::expression>> terms {};
        terms.reserve(elements.size());
        for (auto&& element : elements) {
            terms.emplace_back(context_.create<tscalar::compare>(
                    element->region(),
                    tscalar::comparison_operator::equal,
                    context_.create<tscalar::variable_reference>(v_target.region(), v_target),
                    std::move(element)));
        }
        // NOTE: nested IN predicates multiply the depth of the expression by the depth of this disjunction
        auto body = ::yugawara::analyzer::make_balanced_binary(
                tscalar::binary_operator::conditional_or,
                std::move(terms),
                context_.convert(values.region()));
        std::unique_ptr<tscalar::expression> result {
                context_.create<tscalar::let>(
                        expr.region(),
                        std::move(variables),
                        std::move(body)),
        };
        if (*expr.is_not()) {
            result = context_.create<tscalar::unary>(
                    expr.is_not().region(),
                    tscalar::unary_operator::conditional_not,
                    std::move(result));
        }
        return result;
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> process_in_query(
            ast::scalar::in_predicate const& expr,
            value_context const&) {
        auto left = process(*expr.left(), {});
        if (!left) {
            return {};
        }
        ::takatori::relation::graph_type subgraph {};
        auto original_features = scope_.features();
        scope_.features().insert(query_scope_feature::expose);
        ::takatori::util::finalizer restore_features {
            [&] {
                scope_.features() = original_features;
            }
        };
        query_scope parameter_scope { scope_, { query_scope_feature::correlation } };
        auto query = analyze_query_expression(
                context_,
                subgraph,
                *expr.right(),
                parameter_scope,
                {}); // NOTE: don't propagate value context into subqueries
        if (!query) {
            return {};
        }
        auto&& relation = query.relation();
        if (relation.columns().size() != 1) {
            context_.report(
                    sql_analyzer_code::inconsistent_columns,
                    string_builder {}
                            << "subquery must return exactly one column, but got "
                            << relation.columns().size()
                            << string_builder::to_string,
                    expr.region());
            return {};
        }
        std::vector<::yugawara::extension::scalar::quantified_compare::parameter_type> parameters {};
        parameters.reserve(parameter_scope.list_parameters().size());
        for (auto&& [source, destination] : parameter_scope.list_parameters()) {
            parameters.emplace_back(std::move(source), std::move(destination));
        }
        auto&& column = relation.columns().front();
        tscalar::comparison_operator operator_ {};
        tscalar::quantifier quantifier {};
        if (*expr.is_not()) {
            operator_ = tscalar::comparison_operator::not_equal;
            quantifier = tscalar::quantifier::all;
        } else {
            operator_ = tscalar::comparison_operator::equal;
            quantifier = tscalar::quantifier::any;
        }
        auto result = context_.create<::yugawara::extension::scalar::quantified_compare>(
                expr.region(),
                operator_,
                quantifier,
                left.release(),
                std::move(subgraph),
                std::move(parameters),
                column.variable());
        return result;
    }

public:
    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::pattern_match_predicate const& expr,
            value_context const& context) {
        (void) context;
        auto operator_ = convert(*expr.operator_kind());
        if (!operator_) {
            return {};
        }
        auto input = process(*expr.match_value(), {});
        if (!input) {
            return {};
        }
        auto pattern = process(*expr.pattern(), {});
        if (!pattern) {
            return {};
        }
        std::unique_ptr<tscalar::expression> escape {};
        if (expr.escape()) {
            auto r = process(*expr.escape(), {});
            if (!r) {
                return {};
            }
            escape = r.release();
        } else {
            escape = context_.create<tscalar::immediate>(
                    expr.region(),
                    context_.values().get(::takatori::value::character { "" }),
                    context_.types().get(::takatori::type::character { ::takatori::type::varying }));
        }

        auto result = context_.create<tscalar::match>(
                expr.region(),
                *operator_,
                input.release(),
                pattern.release(),
                std::move(escape));
        if (*expr.is_not()) {
            return context_.create<tscalar::unary>(
                    expr.is_not().region(),
                    tscalar::unary_operator::conditional_not,
                    std::move(result));
        }
        return result;
    }

    [[nodiscard]] std::optional<tscalar::match_operator> convert(
            ast::common::regioned<ast::scalar::pattern_match_operator> const& source) {
        using kind = ast::scalar::pattern_match_operator;
        switch (*source) {
            case kind::like:
                return tscalar::match_operator::like;
            case kind::similar_to:
                return tscalar::match_operator::similar;
        }
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported pattern match operator: " << source
                        << string_builder::to_string,
                source.region());
        return {};
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::table_predicate const& expr,
            value_context const& context) {
        using kind = ast::scalar::table_operator;
        switch (*expr.operator_kind()) {
            case kind::exists:
                return process_exists(expr, context);
            case kind::unique:
                break;
        }
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported table predicate: " << expr.operator_kind()
                        << string_builder::to_string,
                expr.operator_kind().region());
        return {};
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> process_exists(
            ast::scalar::table_predicate const& expr,
            value_context const&) {
        ::takatori::relation::graph_type subgraph {};

        auto original_features = scope_.features();
        scope_.features().insert(query_scope_feature::expose);
        ::takatori::util::finalizer restore_features {
            [&] {
                scope_.features() = original_features;
            }
        };
        query_scope parameter_scope { scope_, { query_scope_feature::correlation } };
        auto query = analyze_query_expression(
                context_,
                subgraph,
                *expr.operand(),
                parameter_scope,
                {}); // NOTE: don't propagate value context into subqueries
        if (!query) {
            return {};
        }
        std::vector<::yugawara::extension::scalar::exists::parameter_type> parameters {};
        parameters.reserve(parameter_scope.list_parameters().size());
        for (auto&& [source, destination] : parameter_scope.list_parameters()) {
            parameters.emplace_back(std::move(source), std::move(destination));
        }
        auto result = context_.create<::yugawara::extension::scalar::exists>(
                expr.region(),
                std::move(subgraph),
                std::move(parameters));
        return result;
    }

    // FIXME: impl <type predicate>

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::function_invocation const& expr,
            value_context const&) {
        ::takatori::util::reference_vector<tscalar::expression> arguments {};
        arguments.reserve(expr.arguments().size());
        std::vector<std::shared_ptr<ttype::data const>> argument_types {};
        argument_types.reserve(expr.arguments().size());
        for (auto&& arg : expr.arguments()) {
            auto value = process(*arg, {});
            if (!value) {
                return {};
            }
            auto type = context_.resolve(*value);
            if (!type) {
                return {};
            }
            arguments.push_back(value.release());
            argument_types.emplace_back(type);
        }

        // search for scalar functions
        auto function_list = analyze_function_name(context_, *expr.name(), expr.arguments().size());
        std::vector<std::shared_ptr<::yugawara::function::declaration const>> function_candidates {};
        function_candidates.reserve(function_list.size());
        for (auto&& function: function_list) {
            // remove non-scalar functions to prevent overloading resolution to other functional types
            if (!function->features().contains(::yugawara::function::function_feature::scalar_function)) {
                continue;
            }
            if (is_applicable(argument_types, function->shared_parameter_types())) {
                function_candidates.emplace_back(function);
            }
        }
        if (!function_candidates.empty()) {
            auto target = resolve_overload(*expr.name(), function_candidates);
            if (!target) {
                return {};
            }
            auto result = context_.create<tscalar::function_call>(
                    expr.region(),
                    factory_(std::move(target)),
                    std::move(arguments));
            return result;
        }

        // search for set functions
        auto aggregate_list = analyze_aggregation_name(context_, *expr.name(), expr.arguments().size());
        std::vector<std::shared_ptr<::yugawara::aggregate::declaration const>> aggregate_candidates {};
        aggregate_candidates.reserve(aggregate_list.size());
        for (auto&& aggregate: aggregate_list) {
            if (is_applicable(argument_types, aggregate->shared_parameter_types())) {
                aggregate_candidates.emplace_back(aggregate);
            }
        }
        if (!aggregate_candidates.empty()) {
            auto target = resolve_overload(*expr.name(), aggregate_candidates);
            if (!target) {
                return {};
            }
            auto result = context_.create<::yugawara::extension::scalar::aggregate_function_call>(
                    expr.region(),
                    set_function_descriptor(std::move(target)),
                    std::move(arguments));
            saw_aggregate_ = true;
            return result;
        }

        string_builder buffer {};
        buffer << "function not found: "
               << print_support { *expr.name() };
        append_string(buffer, argument_types);
        context_.report(
                sql_analyzer_code::function_not_found,
                buffer << string_builder::to_string,
                expr.region());
        return {};
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::builtin_function_invocation const& expr,
            value_context const& context) {
        using kind = ast::scalar::builtin_function_kind;
        switch (*expr.function()) {
            case kind::nullif:
                return process_nullif(expr, context);
            case kind::coalesce:
                return process_coalesce(expr, context);
            case kind::next_value_for:
                // FIXME: impl next_value_for (built-in function)

            case kind::convert:
            case kind::translate:
            case kind::current_path:
                context_.report(
                        sql_analyzer_code::unsupported_feature,
                        string_builder {}
                                << "unsupported special built-in function invocation: "
                                << expr.function()
                                << string_builder::to_string,
                        expr.function().region());
                return {};

            default:
                break;
        }

        auto function_name = to_string_view(*expr.function());
        ::takatori::util::reference_vector<tscalar::expression> arguments {};
        arguments.reserve(expr.arguments().size());
        std::vector<std::shared_ptr<ttype::data const>> argument_types {};
        argument_types.reserve(expr.arguments().size());
        for (auto&& arg : expr.arguments()) {
            auto value = process(*arg, {});
            if (!value) {
                return {};
            }
            auto type = context_.resolve(*value);
            if (!type) {
                return {};
            }
            arguments.push_back(value.release());
            argument_types.emplace_back(type);
        }

        auto&& path = context_.options()->schema_search_path();
        std::vector<std::shared_ptr<::yugawara::function::declaration const>> candidates {};
        for (auto&& schema : path.elements()) {
            // FIXME: consider override over schemas
            schema->function_provider().each(
                    function_name,
                    expr.arguments().size(),
                    [&](std::shared_ptr<::yugawara::function::declaration const> const& ptr) -> void {
                        if (ptr->features().contains(::yugawara::function::function_feature::scalar_function) &&
                                is_applicable(argument_types, ptr->shared_parameter_types())) {
                            candidates.emplace_back(ptr);
                        }
                    });
        }

        if (candidates.empty()) {
            string_builder buffer {};
            buffer << "function not found: "
                   << expr.function();
            append_string(buffer, argument_types);
            context_.report(
                    sql_analyzer_code::function_not_found,
                    buffer << string_builder::to_string,
                    expr.region());
            return {};
        }
        auto target = resolve_overload(expr.function(), candidates);
        if (!target) {
            return {};
        }

        auto result = context_.create<tscalar::function_call>(
                expr.region(),
                factory_(std::move(target)),
                std::move(arguments));

        return result;
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> process_nullif(
            ast::scalar::builtin_function_invocation const& expr,
            value_context const&) {
        if (expr.arguments().size() != 2) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    "NULLIF must have two operands",
                    expr.region());
            return {};
        }
        auto left = process(*expr.arguments()[0], {});
        if (!left) {
            return {};
        }
        auto right = process(*expr.arguments()[1], {});
        if (!right) {
            return {};
        }
        auto type = context_.resolve(*left);
        if (!type) {
            return {};
        }

        auto v_left = context_.local_variable(*expr.arguments()[0]);
        std::vector<tscalar::let::variable> variables {};
        variables.reserve(1);
        variables.emplace_back(v_left, left.release());

        std::vector<tscalar::conditional::alternative> alternatives {};
        alternatives.reserve(1);
        alternatives.emplace_back(
                context_.create<tscalar::compare>(
                        expr.arguments()[1]->region(),
                        tscalar::comparison_operator::equal,
                        context_.create<tscalar::variable_reference>(
                                v_left.region(),
                                v_left),
                        right.release()),
                context_.create<tscalar::immediate>(
                        expr.function().region(),
                        context_.values().get(::takatori::value::unknown {}),
                        std::move(type)));

        auto body = context_.create<tscalar::conditional>(
                expr.region(),
                std::move(alternatives),
                context_.create<tscalar::variable_reference>(
                        v_left.region(),
                        std::move(v_left)));

        auto result = context_.create<tscalar::let>(
                expr.region(),
                std::move(variables),
                std::move(body));

        return result;
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> process_coalesce(
            ast::scalar::builtin_function_invocation const& expr,
            value_context const&) {
        if (expr.arguments().empty()) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    "COALESCE must have one or more operands",
                    expr.region());
            return {};
        }

        ::takatori::util::reference_vector<tscalar::expression> operands {};
        operands.reserve(expr.arguments().size());
        for (auto&& argument : expr.arguments()) {
            auto r = process(*argument, {});
            if (!r) {
                return {};
            }
            operands.push_back(r.release());
        }
        auto result = context_.create<tscalar::coalesce>(
                expr.region(),
                std::move(operands));

        return result;
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::builtin_set_function_invocation const& expr,
            value_context const&) {
        auto function_name = builtin_set_function_name(
                *expr.function(),
                expr.quantifier() == ast::scalar::set_quantifier::distinct);

        ::takatori::util::reference_vector<tscalar::expression> arguments {};
        arguments.reserve(expr.arguments().size());
        std::vector<std::shared_ptr<ttype::data const>> argument_types {};
        argument_types.reserve(expr.arguments().size());
        for (auto&& arg : expr.arguments()) {
            auto value = process(*arg, {});
            if (!value) {
                return {};
            }
            auto type = context_.resolve(*value);
            if (!type) {
                return {};
            }
            arguments.push_back(value.release());
            argument_types.emplace_back(type);
        }

        auto&& path = context_.options()->schema_search_path();
        std::vector<std::shared_ptr<::yugawara::aggregate::declaration const>> candidates {};
        for (auto&& schema : path.elements()) {
            // FIXME: consider override over schemas
            schema->set_function_provider().each(
                    function_name,
                    expr.arguments().size(),
                    [&](std::shared_ptr<::yugawara::aggregate::declaration const> const& ptr) -> void {
                        if (is_applicable(argument_types, ptr->shared_parameter_types())) {
                            candidates.emplace_back(ptr);
                        }
                    });
        }

        if (candidates.empty()) {
            string_builder buffer {};
            buffer << "set function not found: "
                   << expr.function();
            if (auto quantifier = expr.quantifier()) {
                buffer << "[" << *quantifier << "]";
            }
            append_string(buffer, argument_types);
            context_.report(
                    sql_analyzer_code::function_not_found,
                    buffer << string_builder::to_string,
                    expr.region());
            return {};
        }
        auto target = resolve_overload(expr.function(), candidates);
        if (!target) {
            return {};
        }

        auto result = context_.create<::yugawara::extension::scalar::aggregate_function_call>(
                expr.region(),
                set_function_descriptor(std::move(target)),
                std::move(arguments));

        saw_aggregate_ = true;
        return result;
    }

    /**
     * @brief returns the name of the built-in set function declaration.
     * @param kind the kind of the built-in set function
     * @param distinct whether or not the set quantifier is DISTINCT
     * @return the function name
     */
    [[nodiscard]] static std::string builtin_set_function_name(ast::scalar::builtin_set_function_kind kind, bool distinct) {
        std::string result { to_string_view(kind) };
        if (distinct) {
            result.append(yugawara::aggregate::declaration::name_suffix_distinct);
        }
        return result;
    }

    /**
     * @brief returns the descriptor of the given set function.
     * @details The descriptor tells that the function is well-known (see find_well_known_kind()).
     * @param declaration the resolved function declaration
     * @return the descriptor
     */
    [[nodiscard]] ::takatori::descriptor::aggregate_function set_function_descriptor(
            std::shared_ptr<::yugawara::aggregate::declaration const> declaration) {
        if (auto well_known = find_well_known_kind(*declaration)) {
            return factory_(std::make_shared<::yugawara::binding::aggregate_function_info>(
                    std::move(declaration),
                    *well_known));
        }
        return factory_(std::move(declaration));
    }

    /**
     * @brief returns the well-known kind of the given set function.
     * @details The function is well-known only if it is a built-in function (the user defined functions may have
     *      the same names), and its name and parameters decide its semantics
     *      (see ::yugawara::binding::aggregate_function_info::well_known_kind).
     *      The name of the built-in function also tells whether or not the set quantifier is `DISTINCT`
     *      (see ::yugawara::aggregate::declaration::name_suffix_distinct), so that this decides the same kind for
     *      both the built-in set function syntax (e.g. `MAX(x)`) and the regular function invocation syntax
     *      (e.g. `"max"(x)`).
     * @param declaration the resolved function declaration
     * @return the well-known kind of the function
     * @return empty if the function is not well-known
     */
    [[nodiscard]] static std::optional<::yugawara::binding::aggregate_function_info::well_known_kind> find_well_known_kind(
            ::yugawara::aggregate::declaration const& declaration) {
        using well_known_kind = ::yugawara::binding::aggregate_function_info::well_known_kind;
        using declaration_type = ::yugawara::aggregate::declaration;
        auto id = declaration.definition_id();
        if (id < declaration_type::minimum_builtin_function_id || declaration_type::minimum_user_function_id <= id) {
            return {};
        }
        using kind = ast::scalar::builtin_set_function_kind;
        auto&& name = declaration.name();
        auto parameters = declaration.parameter_types().size();
        if (name == builtin_set_function_name(kind::min, false) && parameters == 1) {
            return well_known_kind::min;
        }
        if (name == builtin_set_function_name(kind::max, false) && parameters == 1) {
            return well_known_kind::max;
        }
        if (name == builtin_set_function_name(kind::count, false)) {
            if (parameters == 0) {
                return well_known_kind::count_rows;
            }
            if (parameters == 1) {
                return well_known_kind::count;
            }
            return {};
        }
        if (name == builtin_set_function_name(kind::count, true) && parameters == 1) {
            return well_known_kind::count_distinct;
        }
        return {};
    }

    [[nodiscard]] static bool is_applicable(
            std::vector<std::shared_ptr<::takatori::type::data const>> const& arguments,
            std::vector<std::shared_ptr<::takatori::type::data const>> const& parameters) {
        if (arguments.size() != parameters.size()) {
            return false;
        }
        for (std::size_t i = 0, n = arguments.size(); i < n; ++i) {
            auto&& arg = *arguments[i];
            auto&& param = *parameters[i];
            auto r = ::yugawara::type::is_parameter_application_convertible(arg, param);
            if (r != ::yugawara::util::ternary::yes) {
                return false;
            }
        }
        return true;
    }

    template<class TDecl>
    [[nodiscard]] static std::shared_ptr<TDecl> resolve_overload(
            analyzer_context& context,
            std::vector<std::shared_ptr<TDecl>> const& candidates,
            ast::node_region region) {
        std::size_t left_idx = 0;
        for (std::size_t right_idx = 1, n = candidates.size(); right_idx < n; ++right_idx) {
            auto const* left = candidates[left_idx].get();
            auto const* right = candidates[right_idx].get();
            auto forward_applicable = is_applicable(left->shared_parameter_types(), right->shared_parameter_types());
            auto reverse_applicable = is_applicable(right->shared_parameter_types(), left->shared_parameter_types());
            if (forward_applicable == reverse_applicable) {
                string_builder builder {};
                builder << "ambiguous function overload: "
                        << left->name()
                        << " - ";
                append_string(builder, left->shared_parameter_types());
                builder << " and ";
                append_string(builder, right->shared_parameter_types());
                context.report(
                        sql_analyzer_code::function_ambiguous,
                        builder << string_builder::to_string,
                        region);
                return {};
            }
            if (reverse_applicable) {
                left_idx = right_idx;
            }
        }
        return candidates[left_idx];
    }

    template<class TDecl, class TNode>
    [[nodiscard]] std::shared_ptr<TDecl> resolve_overload(
            TNode const& title,
            std::vector<std::shared_ptr<TDecl>> const& candidates) {
        return resolve_overload(context_, candidates, title.region());
    }

    static void append_string(
            string_builder& destination,
            std::vector<std::shared_ptr<ttype::data const>> const& types) {
        destination << "(";
        for (std::size_t i = 0, n = types.size(); i < n; ++i) {
            if (i != 0) {
                destination << ", ";
            }
            destination << *types[i];
        }
        destination << ")";
    }

    // FIXME: impl new_invocation,
    // FIXME: impl method_invocation,
    // FIXME: impl static_method_invocation,
    // FIXME: impl current_of_cursor,


    [[nodiscard]] std::unique_ptr<tscalar::expression> operator()(
            ast::scalar::placeholder_reference const& expr,
            value_context const&) {
        auto identifier = std::to_string(expr.index());
        if (context_.options()->host_parameter_declaration_starts_with_colon()) {
            identifier.insert(0, 1, ':');
        }
        if (auto placeholders = context_.placeholders()) {
            if (auto value = placeholders->find(identifier)) {
                auto result = value->resolve();
                result->region() = context_.convert(expr.region());
                return result;
            }
        }
        if (auto host_parameters = context_.host_parameters()) {
            if (auto variable = host_parameters->find(identifier)) {
                auto descriptor = context_.bless(factory_(std::move(variable)), expr.region());
                return context_.create<tscalar::variable_reference>(
                        expr.region(),
                        std::move(descriptor));
            }
        }
        context_.report(
                sql_analyzer_code::variable_not_found,
                string_builder {}
                        << "placeholder is not found: "
                        << "\"" << identifier << "\""
                        << string_builder::to_string,
                expr.region());
        return {};
    }


private:
    analyzer_context& context_;
    query_scope& scope_;

    ::yugawara::binding::factory factory_;

    bool saw_aggregate_ { false };

    [[nodiscard]] std::unique_ptr<tscalar::expression> dispatch(
            ast::scalar::expression const& expression,
            value_context const& value_context) {
        return ast::scalar::dispatch(*this, expression, value_context);
    }

    [[nodiscard]] bool validate(tscalar::expression const& expression) {
        if (context_.options()->validate_scalar_expressions()) {
            auto r = context_.resolve(expression, true);
            return static_cast<bool>(r);
        }
        return true;
    }
};

} // namespace

analyze_scalar_expression_result::analyze_scalar_expression_result(
        std::unique_ptr<tscalar::expression> expression,
        bool saw_aggregate) noexcept :
    expression_ { std::move(expression) },
    saw_aggregate_ { saw_aggregate }
{}

bool analyze_scalar_expression_result::has_value() const noexcept {
    return expression_ != nullptr;
}

analyze_scalar_expression_result::operator bool() const noexcept {
    return has_value();
}

tscalar::expression& analyze_scalar_expression_result::value() {
    return *expression_;
}

tscalar::expression const& analyze_scalar_expression_result::value() const {
    return *expression_;
}

tscalar::expression& analyze_scalar_expression_result::operator*() {
    return value();
}

tscalar::expression const& analyze_scalar_expression_result::operator*() const {
    return value();
}

std::unique_ptr<tscalar::expression> analyze_scalar_expression_result::release() {
    return std::move(expression_);
}

bool analyze_scalar_expression_result::saw_aggregate() const noexcept {
    return saw_aggregate_;
}

result_type analyze_scalar_expression(
        analyzer_context& context,
        ast::scalar::expression const& expression,
        query_scope& scope,
        value_context const& value_context) {
    engine e { context, scope };
    return e.process(expression, value_context);
}

bool is_parameter_applicable(
        std::vector<std::shared_ptr<takatori::type::data const>> const& arguments,
        std::vector<std::shared_ptr<takatori::type::data const>> const& parameters) {
    return engine::is_applicable(arguments, parameters);
}

std::shared_ptr<yugawara::function::declaration const> resolve_function_overload(
        analyzer_context& context,
        std::vector<std::shared_ptr<yugawara::function::declaration const>> const& functions,
        ast::node_region region) {
    if (functions.empty()) {
        ::takatori::util::throw_exception(std::runtime_error { "empty function candidates" });
    }
    return engine::resolve_overload(context, functions, region);
}
} // namespace mizugaki::analyzer::details
