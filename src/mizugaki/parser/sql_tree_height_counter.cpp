#include "sql_tree_height_counter.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#include <takatori/util/string_builder.h>

#include <mizugaki/ast/statement/dispatch.h>
#include <mizugaki/ast/query/dispatch.h>
#include <mizugaki/ast/table/dispatch.h>
#include <mizugaki/ast/scalar/dispatch.h>
#include <mizugaki/ast/literal/dispatch.h>
#include <mizugaki/ast/type/dispatch.h>
#include <mizugaki/ast/name/dispatch.h>

namespace mizugaki::parser {

namespace {

using height_map = std::unordered_map<ast::node const*, std::size_t>;

/*
 * Measures the height of a node by using the memorized heights of its descendants.
 * The "depth" is the depth of each node from the measuring node, which is at depth 1.
 */
class engine {
public:
    explicit engine(height_map& heights, std::size_t depth_limit) noexcept :
        heights_ { heights },
        depth_limit_ { depth_limit }
    {}

    /*
     * Returns the height of the given node.
     * This does not use the memorized height of the node itself, because it may be stale:
     * the node may be placed at the address of a destroyed node, or its children may have been replaced.
     * The result is valid only if exceeded() is false.
     */
    template<class T>
    [[nodiscard]] std::size_t measure(T const& element) {
        return visit(element, 1);
    }

    /*
     * Returns whether the measuring node exceeds the depth limit while traversing the not memorized descendants.
     */
    [[nodiscard]] bool exceeded() const noexcept {
        return exceeded_;
    }

    // Each operator() returns the height of the given node at the given depth.

    [[nodiscard]] std::size_t operator()(ast::statement::empty_statement const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::select_statement const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.expression(), depth);
        for (auto&& target : element.targets()) {
            accept(child_height, target.target(), depth);
            accept(child_height, target.indicator(), depth);
        }
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::insert_statement const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.table_name(), depth);
        accept(child_height, element.columns(), depth);
        accept(child_height, element.expression(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::update_statement const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.table_name(), depth);
        accept(child_height, element.alias_name(), depth);
        for (auto&& clause : element.elements()) {
            accept(child_height, clause.target(), depth);
            accept(child_height, clause.value(), depth);
        }
        accept(child_height, element.where(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::delete_statement const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.table_name(), depth);
        accept(child_height, element.alias_name(), depth);
        accept(child_height, element.where(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::table_definition const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        accept(child_height, element.elements(), depth);
        if (auto&& partition = element.partition()) {
            for (auto&& key : partition->elements()) {
                accept(child_height, key.value(), depth);
                accept(child_height, key.name(), depth);
            }
        }
        for (auto&& parameter : element.parameters()) {
            accept(child_height, parameter.name(), depth);
            accept(child_height, parameter.value(), depth);
        }
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::index_definition const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        accept(child_height, element.table_name(), depth);
        for (auto&& key : element.keys()) {
            accept(child_height, key.key(), depth);
            accept(child_height, key.collation(), depth);
        }
        accept(child_height, element.values(), depth);
        accept(child_height, element.predicate(), depth);
        for (auto&& parameter : element.parameters()) {
            accept(child_height, parameter.name(), depth);
            accept(child_height, parameter.value(), depth);
        }
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::view_definition const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        accept(child_height, element.columns(), depth);
        accept(child_height, element.query(), depth);
        for (auto&& parameter : element.parameters()) {
            accept(child_height, parameter.name(), depth);
            accept(child_height, parameter.value(), depth);
        }
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::sequence_definition const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        accept(child_height, element.type(), depth);
        accept(child_height, element.initial_value(), depth);
        accept(child_height, element.increment_value(), depth);
        accept(child_height, element.min_value(), depth);
        accept(child_height, element.max_value(), depth);
        accept(child_height, element.owner(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::schema_definition const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        accept(child_height, element.user_name(), depth);
        accept(child_height, element.elements(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::foreign_catalog_definition const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        accept(child_height, element.server_name(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::alter_table_statement const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        accept(child_height, element.action(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::alter_index_statement const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        accept(child_height, element.action(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::drop_statement const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::truncate_table_statement const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::grant_privilege_statement const& element, std::size_t depth) {
        std::size_t child_height {};
        for (auto&& object : element.objects()) {
            accept(child_height, object.object_name(), depth);
        }
        for (auto&& user : element.users()) {
            accept(child_height, user.authorization_identifier(), depth);
        }
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::revoke_privilege_statement const& element, std::size_t depth) {
        std::size_t child_height {};
        for (auto&& object : element.objects()) {
            accept(child_height, object.object_name(), depth);
        }
        for (auto&& user : element.users()) {
            accept(child_height, user.authorization_identifier(), depth);
        }
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::column_definition const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        accept(child_height, element.type(), depth);
        for (auto&& constraint : element.constraints()) {
            accept(child_height, constraint.name(), depth);
            accept(child_height, constraint.body(), depth);
        }
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::table_constraint_definition const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        accept(child_height, element.body(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::simple_constraint const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::expression_constraint const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.expression(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::key_constraint const& element, std::size_t depth) {
        std::size_t child_height {};
        for (auto&& sort : element.key()) {
            accept(child_height, sort.key(), depth);
            accept(child_height, sort.collation(), depth);
        }
        accept(child_height, element.values(), depth);
        for (auto&& parameter : element.parameters()) {
            accept(child_height, parameter.name(), depth);
            accept(child_height, parameter.value(), depth);
        }
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::referential_constraint const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.columns(), depth);
        accept(child_height, element.target(), depth);
        accept(child_height, element.target_columns(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::identity_constraint const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.initial_value(), depth);
        accept(child_height, element.increment_value(), depth);
        accept(child_height, element.min_value(), depth);
        accept(child_height, element.max_value(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::rename_table_action const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.replacement(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::rename_column_action const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.column_name(), depth);
        accept(child_height, element.replacement(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::drop_partition_action const& element, std::size_t depth) {
        std::size_t child_height {};
        for (auto&& criteria : element.target()) {
            accept(child_height, criteria.predicates(), depth);
        }
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::statement::rename_index_action const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.replacement(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::query::query const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.elements(), depth);
        accept(child_height, element.from(), depth);
        accept(child_height, element.where(), depth);
        if (auto&& clause = element.group_by()) {
            accept(child_height, clause->elements(), depth);
        }
        accept(child_height, element.having(), depth);
        for (auto&& clause : element.order_by()) {
            accept(child_height, clause.key(), depth);
            accept(child_height, clause.collation(), depth);
        }
        accept(child_height, element.limit(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::query::table_reference const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::query::table_value_constructor const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.elements(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::query::binary_expression const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.left(), depth);
        if (auto&& clause = element.corresponding()) {
            accept(child_height, clause->column_names(), depth);
        }
        accept(child_height, element.right(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::query::ordered_expression const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.expression(), depth);
        for (auto&& clause : element.order_by()) {
            accept(child_height, clause.key(), depth);
            accept(child_height, clause.collation(), depth);
        }
        accept(child_height, element.fetch_first(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::query::with_expression const& element, std::size_t depth) {
        std::size_t child_height {};
        for (auto&& clause: element.elements()) {
            accept(child_height, clause.name(), depth);
            accept(child_height, clause.column_names(), depth);
            accept(child_height, clause.expression(), depth);
        }
        accept(child_height, element.expression(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::query::select_column const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.value(), depth);
        accept(child_height, element.name(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::query::select_asterisk const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.qualifier(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::query::grouping_column const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.column(), depth);
        accept(child_height, element.collation(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::table::table_reference const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        if (auto&& clause = element.correlation()) {
            accept(child_height, clause->correlation_name(), depth);
            accept(child_height, clause->column_names(), depth);
        }
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::table::unnest const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.expression(), depth);
        accept(child_height, element.correlation().correlation_name(), depth);
        accept(child_height, element.correlation().column_names(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::table::join const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.left(), depth);
        accept(child_height, element.right(), depth);
        accept(child_height, element.specification(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::table::subquery const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.expression(), depth);
        accept(child_height, element.correlation().correlation_name(), depth);
        accept(child_height, element.correlation().column_names(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::table::apply const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.operand(), depth);
        accept(child_height, element.name(), depth);
        accept(child_height, element.arguments(), depth);
        accept(child_height, element.correlation().correlation_name(), depth);
        accept(child_height, element.correlation().column_names(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::table::join_condition const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.expression(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::table::join_columns const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.columns(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::literal_expression const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.value(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::variable_reference const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::host_parameter_reference const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::field_reference const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.value(), depth);
        accept(child_height, element.name(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::case_expression const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.operand(), depth);
        for (auto&& clause: element.when_clauses()) {
            accept(child_height, clause.when(), depth);
            accept(child_height, clause.result(), depth);
        }
        accept(child_height, element.default_result(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::cast_expression const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.operand(), depth);
        accept(child_height, element.type(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::unary_expression const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.operand(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::binary_expression const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.left(), depth);
        accept(child_height, element.right(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::extract_expression const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.operand(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::trim_expression const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.character(), depth);
        accept(child_height, element.source(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::value_constructor const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.elements(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::subquery const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.query(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::comparison_predicate const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.left(), depth);
        accept(child_height, element.right(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::quantified_comparison_predicate const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.left(), depth);
        accept(child_height, element.right(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::between_predicate const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.target(), depth);
        accept(child_height, element.left(), depth);
        accept(child_height, element.right(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::in_predicate const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.left(), depth);
        accept(child_height, element.right(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::pattern_match_predicate const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.match_value(), depth);
        accept(child_height, element.pattern(), depth);
        accept(child_height, element.escape(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::table_predicate const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.operand(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::function_invocation const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        accept(child_height, element.arguments(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::builtin_function_invocation const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.arguments(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::builtin_set_function_invocation const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.arguments(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::new_invocation const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.type(), depth);
        accept(child_height, element.arguments(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::method_invocation const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.value(), depth);
        accept(child_height, element.name(), depth);
        accept(child_height, element.arguments(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::static_method_invocation const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.type(), depth);
        accept(child_height, element.name(), depth);
        accept(child_height, element.arguments(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::current_of_cursor const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::scalar::placeholder_reference const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::literal::boolean const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::literal::numeric const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::literal::string const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::literal::datetime const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::literal::interval const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::literal::null const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::literal::empty const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::literal::default_ const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::type::simple const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::type::character_string const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::type::bit_string const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::type::octet_string const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::type::decimal const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::type::binary_numeric const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::type::datetime const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::type::interval const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::type::row const& element, std::size_t depth) {
        std::size_t child_height {};
        for (auto&& field : element.elements()) {
            accept(child_height, field.name(), depth);
            accept(child_height, field.type(), depth);
            accept(child_height, field.collation(), depth);
        }
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::type::user_defined const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.name(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::type::collection const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.element(), depth);
        return child_height + 1;
    }

    [[nodiscard]] std::size_t operator()(ast::name::simple const& element, std::size_t depth) {
        (void) element;
        (void) depth;
        return 1;
    }

    [[nodiscard]] std::size_t operator()(ast::name::qualified const& element, std::size_t depth) {
        std::size_t child_height {};
        accept(child_height, element.qualifier(), depth);
        accept(child_height, element.last(), depth);
        return child_height + 1;
    }

private:
    height_map& heights_;
    std::size_t depth_limit_;
    bool exceeded_ { false };

    // returns the height of the node at the given depth
    template<class T>
    [[nodiscard]] std::size_t visit(T const& element, std::size_t depth) {
        if constexpr (std::is_invocable_v<engine&, T const&, std::size_t>) {
            // a concrete node type (e.g. name::simple)
            return (*this)(element, depth);
        } else {
            return dispatch(*this, element, depth);
        }
    }

    // returns the height of the descendant at the given depth
    template<class T>
    [[nodiscard]] std::size_t height(T const& element, std::size_t depth) {
        if (auto memorized = find_height(element)) {
            return *memorized;
        }
        // the element has not been accepted: traverses its descendants until exceeding the depth limit
        if (exceeded_ || depth > depth_limit_) {
            exceeded_ = true;
            return 0; // ignored: the measuring node already exceeds the depth limit
        }
        auto result = visit(element, depth);
        if (!exceeded_) {
            // the result is exact only if no descendants exceeded the depth limit
            memorize(element, result);
        }
        return result;
    }

    // updates the max height of the children by the given child
    template<class E>
    void accept(std::size_t& child_height, std::unique_ptr<E> const& element, std::size_t parent_depth) {
        if (element) {
            child_height = std::max(child_height, height(*element, parent_depth + 1));
        }
    }

    template<class E>
    void accept(
            std::size_t& child_height,
            std::vector<std::unique_ptr<E>> const& elements,
            std::size_t parent_depth) {
        for (auto&& element : elements) {
            accept(child_height, element, parent_depth);
        }
    }

    [[nodiscard]] std::optional<std::size_t> find_height(ast::node const& element) const {
        if (auto iter = heights_.find(std::addressof(element)); iter != heights_.end()) {
            return iter->second;
        }
        return {};
    }

    void memorize(ast::node const& element, std::size_t height) {
        heights_.emplace(std::addressof(element), height);
    }
};

template<class T>
sql_parser_diagnostic exceed(
        ::takatori::util::maybe_shared_ptr<::takatori::document::document const> const& document,
        T const& element,
        std::string message) {
    return sql_parser_diagnostic {
            sql_parser_code::exceed_number_of_elements,
            std::move(message),
            document,
            element.region(),
    };
}

} // namespace

sql_tree_height_counter::sql_tree_height_counter(
        std::size_t node_limit,
        std::size_t depth_limit,
        ::takatori::util::maybe_shared_ptr<document_type const> document) noexcept :
    node_limit_ { node_limit },
    depth_limit_ { depth_limit },
    document_ { std::move(document) }
{}

bool sql_tree_height_counter::enabled() const noexcept {
    return node_limit_ > 0 || depth_limit_ > 0;
}

template<class T>
std::optional<sql_parser_diagnostic> sql_tree_height_counter::do_accept(T const& element) {
    using ::takatori::util::string_builder;
    if (!enabled()) {
        return {};
    }
    ++node_count_;
    if (node_limit_ > 0 && node_count_ > node_limit_) {
        return exceed(document_, element, string_builder {}
                << "exceeds the max number of elements in the SQL syntax tree: "
                << "count=" << node_count_
                << ", kind=" << element.node_kind()
                << string_builder::to_string);
    }
    if (depth_limit_ == 0) {
        return {};
    }
    engine e { heights_, depth_limit_ };
    auto height = e.measure(element);
    if (e.exceeded() || height > depth_limit_) {
        return exceed(document_, element, string_builder {}
                << "exceeds the max depth of the SQL syntax tree: "
                << "depth=" << std::max(height, depth_limit_ + 1)
                << ", kind=" << element.node_kind()
                << string_builder::to_string);
    }
    heights_.insert_or_assign(std::addressof(element), height);
    max_height_ = std::max(max_height_, height);
    return {};
}

std::optional<sql_parser_diagnostic> sql_tree_height_counter::accept(ast::statement::statement const& element) {
    return do_accept(element);
}

std::optional<sql_parser_diagnostic> sql_tree_height_counter::accept(ast::statement::table_element const& element) {
    return do_accept(element);
}

std::optional<sql_parser_diagnostic> sql_tree_height_counter::accept(ast::statement::constraint const& element) {
    return do_accept(element);
}

std::optional<sql_parser_diagnostic> sql_tree_height_counter::accept(ast::statement::alter_table_action const& element) {
    return do_accept(element);
}

std::optional<sql_parser_diagnostic> sql_tree_height_counter::accept(ast::statement::alter_index_action const& element) {
    return do_accept(element);
}

std::optional<sql_parser_diagnostic> sql_tree_height_counter::accept(ast::query::expression const& element) {
    return do_accept(element);
}

std::optional<sql_parser_diagnostic> sql_tree_height_counter::accept(ast::query::select_element const& element) {
    return do_accept(element);
}

std::optional<sql_parser_diagnostic> sql_tree_height_counter::accept(ast::query::grouping_element const& element) {
    return do_accept(element);
}

std::optional<sql_parser_diagnostic> sql_tree_height_counter::accept(ast::table::expression const& element) {
    return do_accept(element);
}

std::optional<sql_parser_diagnostic> sql_tree_height_counter::accept(ast::table::join_specification const& element) {
    return do_accept(element);
}

std::optional<sql_parser_diagnostic> sql_tree_height_counter::accept(ast::scalar::expression const& element) {
    return do_accept(element);
}

std::optional<sql_parser_diagnostic> sql_tree_height_counter::accept(ast::literal::literal const& element) {
    return do_accept(element);
}

std::optional<sql_parser_diagnostic> sql_tree_height_counter::accept(ast::type::type const& element) {
    return do_accept(element);
}

std::optional<sql_parser_diagnostic> sql_tree_height_counter::accept(ast::name::name const& element) {
    return do_accept(element);
}

std::size_t sql_tree_height_counter::node_count() const noexcept {
    return node_count_;
}

std::size_t sql_tree_height_counter::max_height() const noexcept {
    return max_height_;
}

} // namespace mizugaki::parser
