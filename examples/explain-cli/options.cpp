#include "options.h"

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <takatori/type/primitive.h>
#include <takatori/type/character.h>
#include <takatori/type/decimal.h>
#include <takatori/type/date.h>
#include <takatori/type/time_of_day.h>
#include <takatori/type/time_point.h>
#include <takatori/type/octet.h>
#include <takatori/type/lob.h>
#include <takatori/type/table.h>

#include <takatori/value/primitive.h>
#include <takatori/value/character.h>
#include <takatori/value/decimal.h>

#include <yugawara/runtime_feature.h>

#include <yugawara/aggregate/configurable_provider.h>
#include <yugawara/aggregate/declaration.h>

#include <yugawara/function/configurable_provider.h>
#include <yugawara/function/declaration.h>

#include <yugawara/schema/catalog.h>
#include <yugawara/schema/declaration.h>
#include <yugawara/schema/configurable_provider.h>
#include <yugawara/schema/search_path.h>

#include <yugawara/storage/configurable_provider.h>
#include <yugawara/storage/table.h>
#include <yugawara/storage/column.h>
#include <yugawara/storage/index.h>

#include "example_prototype_processor.h"

namespace mizugaki::examples::explain_cli {

[[nodiscard]] static std::shared_ptr<::yugawara::storage::provider> storage_provider();

[[nodiscard]] static std::shared_ptr<::yugawara::function::provider> function_provider();

[[nodiscard]] static std::shared_ptr<::yugawara::aggregate::provider> set_function_provider();

std::shared_ptr<::yugawara::schema::declaration> create_default_schema(std::string name) {
    auto schema = std::make_shared<::yugawara::schema::declaration>(
            std::nullopt,
            std::move(name),
            storage_provider(),
            std::shared_ptr<::yugawara::variable::provider> {},
            function_provider(),
            set_function_provider());
    return schema;
}

parser::sql_parser_options parser_options() {
    parser::sql_parser_options options {};
    return options;
}

analyzer::sql_analyzer_options analyzer_options(std::shared_ptr<::yugawara::schema::declaration> default_schema) {
    auto schema_provider = std::make_shared<::yugawara::schema::configurable_provider>();
    auto schema = schema_provider->add(std::move(default_schema));
    auto catalog = std::make_shared<::yugawara::schema::catalog>(
            "tsurugi",
            std::nullopt,
            std::move(schema_provider));

    auto search_path = std::make_shared<::yugawara::schema::search_path>(
            ::yugawara::schema::search_path::vector_type { schema });

    analyzer::sql_analyzer_options options {
            std::move(catalog),
            std::move(search_path),
            std::move(schema),
    };
    return options;
}

static std::string available_runtime_features() {
    std::string result {};
    // NOTE: runtime_feature_set covers all runtime_feature values, which start from 0
    for (std::size_t i = 0; i < ::yugawara::runtime_feature_set::iterator::number_of_universe; ++i) {
        if (!result.empty()) {
            result += ", ";
        }
        result += ::yugawara::to_string_view(static_cast<::yugawara::runtime_feature>(i));
    }
    return result;
}

static ::yugawara::runtime_feature find_runtime_feature(std::string_view name) {
    for (std::size_t i = 0; i < ::yugawara::runtime_feature_set::iterator::number_of_universe; ++i) {
        auto feature = static_cast<::yugawara::runtime_feature>(i);
        if (::yugawara::to_string_view(feature) == name) {
            return feature;
        }
    }
    throw std::runtime_error(
            "unknown runtime feature: " + std::string { name }
            + " (available: " + available_runtime_features() + ")");
}

static ::yugawara::runtime_feature_set parse_runtime_features(std::string_view sequence) {
    ::yugawara::runtime_feature_set result { ::yugawara::runtime_feature_all };

    // parse "all", "none", "+name", or "-name" separated by ','
    std::size_t start = 0;
    bool first = true;
    while (start < sequence.size()) {
        auto end = sequence.find(',', start);
        if (end == std::string_view::npos) {
            end = sequence.size();
        }
        auto element = sequence.substr(start, end - start);
        if (first && element == "all") {
            result = ::yugawara::runtime_feature_all;
        } else if (first && element == "none") {
            result = {};
        } else if (element.size() >= 2 && element[0] == '+') {
            result.insert(find_runtime_feature(element.substr(1)));
        } else if (element.size() >= 2 && element[0] == '-') {
            result.erase(find_runtime_feature(element.substr(1)));
        } else {
            throw std::runtime_error("invalid runtime feature specification: " + std::string { element });
        }
        first = false;
        start = end + 1;
    }
    return result;
}

static ::yugawara::storage::index_feature find_index_feature(std::string_view name) {
    // NOTE: index_feature_set covers all index_feature values, which start from 0
    for (std::size_t i = 0; i < ::yugawara::storage::index_feature_set::iterator::number_of_universe; ++i) {
        auto feature = static_cast<::yugawara::storage::index_feature>(i);
        if (::yugawara::storage::to_string_view(feature) == name) {
            return feature;
        }
    }
    throw std::runtime_error("unknown index feature: " + std::string { name });
}

static ::yugawara::storage::index_feature_set parse_index_features(std::string_view sequence) {
    ::yugawara::storage::index_feature_set result {};

    // parse "+name" separated by ','
    std::size_t start = 0;
    while (start < sequence.size()) {
        auto end = sequence.find(',', start);
        if (end == std::string_view::npos) {
            end = sequence.size();
        }
        auto element = sequence.substr(start, end - start);
        if (element.size() < 2 || element[0] != '+') {
            throw std::runtime_error("invalid index feature specification: " + std::string { element });
        }
        result.insert(find_index_feature(element.substr(1)));
        start = end + 1;
    }
    return result;
}

::yugawara::compiler_options compiler_options(std::string_view runtime_features, std::string_view index_features) {
    ::yugawara::compiler_options options { parse_runtime_features(runtime_features) };
    options.storage_processor(std::make_shared<example_prototype_processor>(parse_index_features(index_features)));
    return options;
}

std::shared_ptr<::yugawara::storage::provider> storage_provider() {
    auto provider = std::make_shared<::yugawara::storage::configurable_provider>();
    // CREATE TABLE ksv (...);
    auto ksv = provider->add_table({
            "ksv",
            {
                    {
                            // k BIGINT PRIMARY KEY
                            "k",
                            ::takatori::type::int8 {},
                            ~::yugawara::variable::nullable,
                            {},
                    },
                    {
                            // s DECIMAL(18, 2) DEFAULT 0.00
                            "s",
                            ::takatori::type::decimal { 18, 2 },
                            ::yugawara::variable::nullable,
                            ::takatori::value::decimal {{ 0, -2 }},
                    },
                    {
                            // v VARCHAR(*) DEFAULT ''
                            "v",
                            ::takatori::type::character { ::takatori::type::varying, {} },
                            ::yugawara::variable::nullable,
                            ::takatori::value::character { "" },
                    },
            },
    });
    // primary key of ksv
    auto ksv_p = provider->add_index({
            ksv,
            "ksv",
            { ksv->columns()[0] },
            { ksv->columns()[1], ksv->columns()[2] },
            {
                    ::yugawara::storage::index_feature::primary,
                    ::yugawara::storage::index_feature::find,
                    ::yugawara::storage::index_feature::scan,
                    ::yugawara::storage::index_feature::unique,
            },
    });
    // CREATE INDEX ON ksv (s)
    auto ksv_s = provider->add_index({
            ksv,
            "ksv_s",
            { ksv->columns()[1] },
            {},
            {
                    ::yugawara::storage::index_feature::find,
                    ::yugawara::storage::index_feature::scan,
            },
    });
    return provider;
}

// NOTE: a subset of the built-in scalar functions in jogasaki, and the functions for the virtual columns of the partition keys
static void add_builtin_functions(::yugawara::function::configurable_provider& provider) {
    using ::yugawara::function::declaration;
    namespace tt = ::takatori::type;
    using ::yugawara::function::function_feature;
    auto definition_id = declaration::minimum_builtin_function_id;
    auto add_with_features = [&](
            std::string_view name,
            declaration::type_pointer return_type,
            std::vector<declaration::type_pointer> parameter_types,
            declaration::feature_set_type features) {
        provider.add(std::make_shared<declaration>(
                ++definition_id,
                declaration::name_type { name },
                std::move(return_type),
                std::move(parameter_types),
                features));
    };
    // NOTE: add() declares deterministic functions; use add_with_features() for the others
    auto add = [&](
            std::string_view name,
            declaration::type_pointer return_type,
            std::vector<declaration::type_pointer> parameter_types) {
        add_with_features(
                name,
                std::move(return_type),
                std::move(parameter_types),
                { function_feature::scalar_function, function_feature::deterministic });
    };
    declaration::feature_set_type const non_deterministic { function_feature::scalar_function };
    declaration::type_pointer const int4 = std::make_shared<tt::int4>();
    declaration::type_pointer const int8 = std::make_shared<tt::int8>();
    declaration::type_pointer const float4 = std::make_shared<tt::float4>();
    declaration::type_pointer const float8 = std::make_shared<tt::float8>();
    declaration::type_pointer const decimal = std::make_shared<tt::decimal>();
    declaration::type_pointer const varchar = std::make_shared<tt::character>(tt::varying);
    declaration::type_pointer const varbinary = std::make_shared<tt::octet>(tt::varying);
    declaration::type_pointer const date = std::make_shared<tt::date>();
    declaration::type_pointer const time = std::make_shared<tt::time_of_day>();
    declaration::type_pointer const timestamp = std::make_shared<tt::time_point>();
    declaration::type_pointer const timestamp_tz = std::make_shared<tt::time_point>(tt::with_time_zone);
    declaration::type_pointer const clob = std::make_shared<tt::clob>();
    declaration::type_pointer const blob = std::make_shared<tt::blob>();

    // OCTET_LENGTH(T) - CLOB and BLOB are not yet in jogasaki
    for (auto&& type : { varchar, varbinary, clob, blob }) {
        add("octet_length", int8, { type });
    }

    // CURRENT_DATE - not deterministic, as it reads the current date
    add_with_features("current_date", date, {}, non_deterministic);

    // SUBSTRING(T FROM BIGINT [FOR BIGINT])
    for (auto&& type : { varchar, varbinary }) {
        add("substring", type, { type, int8, int8 });
        add("substring", type, { type, int8 });
    }

    // ABS(T), FLOOR(T)
    for (auto&& type : { int4, int8, float4, float8, decimal }) {
        add("abs", type, { type });
        add("floor", type, { type });
    }

    // FLOOR(T, BIGINT), FLOOR_DIV(T, BIGINT) - not yet in jogasaki
    for (auto&& type : { int4, int8, decimal }) {
        add("floor", type, { type, int8 });
        add("floor_div", type, { type, int8 });
    }

    // EXTRACT(<field> FROM T)
    // NOTE: the ones for TIMESTAMP WITH TIME ZONE are not deterministic,
    //       as jogasaki converts the argument with the time zone setting of the server
    for (auto&& name : { "extract_year", "extract_month", "extract_day" }) {
        for (auto&& type : { date, timestamp }) {
            add(name, int4, { type });
        }
        add_with_features(name, int4, { timestamp_tz }, non_deterministic);
    }
    for (auto&& name : { "extract_hour", "extract_minute" }) {
        for (auto&& type : { time, timestamp }) {
            add(name, int4, { type });
        }
        add_with_features(name, int4, { timestamp_tz }, non_deterministic);
    }
    for (auto&& type : { time, timestamp }) {
        add("extract_second", decimal, { type, int4 });
    }
    add_with_features("extract_second", decimal, { timestamp_tz, int4 }, non_deterministic);
    for (auto&& name : { "extract_timezone_hour", "extract_timezone_minute" }) {
        add_with_features(name, int4, { timestamp_tz }, non_deterministic);
    }
    for (auto&& name : { "date", "extract_year_to_month", "extract_year_to_day" }) {
        for (auto&& type : { date, timestamp }) {
            add(name, date, { type });
        }
        add_with_features(name, date, { timestamp_tz }, non_deterministic);
    }
    for (auto&& name : { "extract_year_to_hour", "extract_year_to_minute" }) {
        add(name, timestamp, { timestamp });
        add_with_features(name, timestamp_tz, { timestamp_tz }, non_deterministic);
    }
    add("extract_year_to_second", timestamp, { timestamp, int4 });
    add_with_features("extract_year_to_second", timestamp_tz, { timestamp_tz, int4 }, non_deterministic);
}

std::shared_ptr<::yugawara::function::provider> function_provider() {
    auto definition_id = ::yugawara::function::declaration::minimum_user_function_id;
    namespace tt = ::takatori::type;
    auto provider = std::make_shared<::yugawara::function::configurable_provider>();
    add_builtin_functions(*provider);
    provider->add({ // tvf(a:BIGINT) -> TABLE(u:BIGINT, v:VARCHAR(*), w:DECIMAL(*, *))
            ++definition_id,
            "tvf",
            tt::table {
                    {
                            { "u", tt::int8 {} }, // u:BIGINT
                            { "v", tt::character { tt::varying, {} } }, // v:VARCHAR(*)
                            { "w", tt::decimal { 18, 2 } }, // w:DECIMAL(*, *)
                    }
            },
            {
                    tt::int8 {}, // a:BIGINT
            },
            { ::yugawara::function::function_feature::table_valued_function },
    });
    provider->add({ // usf(a:INT) -> INT, not deterministic as same as the user-defined functions in jogasaki
            ++definition_id,
            "usf",
            tt::int4 {},
            {
                    tt::int4 {}, // a:INT
            },
            { ::yugawara::function::function_feature::scalar_function },
    });
    return provider;
}

std::shared_ptr<::yugawara::aggregate::provider> set_function_provider() {
    using ::yugawara::aggregate::declaration;
    // NOTE: the set functions here are built-in ones, as same as jogasaki
    auto definition_id = declaration::minimum_builtin_function_id;
    namespace tt = ::takatori::type;
    auto provider = std::make_shared<::yugawara::aggregate::configurable_provider>();
    provider->add({ // COUNT(*)
            ++definition_id,
            "count",
            tt::int8 {},
            {},
            true,
    });

    // NOTE: a subset of the built-in set functions in jogasaki
    std::vector<declaration::type_pointer> const numeric_types {
            std::make_shared<tt::int4>(),
            std::make_shared<tt::int8>(),
            std::make_shared<tt::float4>(),
            std::make_shared<tt::float8>(),
            std::make_shared<tt::decimal>(),
    };
    std::vector<declaration::type_pointer> const other_types {
            std::make_shared<tt::character>(tt::varying),
            std::make_shared<tt::date>(),
            std::make_shared<tt::time_of_day>(),
            std::make_shared<tt::time_point>(),
    };
    auto add = [&](
            declaration::name_type name,
            declaration::type_pointer const& return_type,
            declaration::type_pointer const& parameter_type,
            bool incremental = true) {
        provider->add(std::make_shared<declaration>(
                ++definition_id,
                std::move(name),
                return_type,
                std::vector { parameter_type },
                incremental));
    };
    auto count_type = std::make_shared<tt::int8>();
    auto count_distinct_name = std::string { "count" }.append(declaration::name_suffix_distinct);
    auto add_comparable = [&](declaration::type_pointer const& type) {
        add("count", count_type, type); // COUNT(T)
        add(count_distinct_name, count_type, type, false); // COUNT(DISTINCT T)
        add("min", type, type); // MIN(T)
        add("max", type, type); // MAX(T)
    };
    for (auto&& type : numeric_types) {
        add_comparable(type);
        add("sum", type, type); // SUM(T)
    }
    for (auto&& type : other_types) {
        add_comparable(type);
    }
    return provider;
}

} // namespace mizugaki::examples::explain_cli
