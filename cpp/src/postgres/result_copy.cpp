// Domain: postgres-client
#include "result_copy.hpp"
#include <charconv>
#include <cstddef>
#include <span>
#include <string_view>
#include <system_error>
#include <vector>
#include "lorica/byte_view.hpp"
#include "lorica/checked_integer.hpp"

namespace portus::pg {
namespace {
constexpr std::size_t max_count_digits = 20;  // decimal digits of UINT64_MAX

// Column count of a libpq result, refused above the Portus column limit.
std::size_t column_count(const PGresult& response) {
    const auto count = lorica::narrow<std::size_t>(PQnfields(&response));
    if (!count || *count > db_max_columns) throw std::length_error("PostgreSQL column limit exceeded");
    return *count;
}

// libpq terminates names, but the scan still stops one byte past the limit.
std::string_view bounded_name(const char* name) {
    if (!name) throw std::length_error("PostgreSQL column name unavailable");
    std::size_t length = 0;
    while (length <= db_max_column_name_bytes && name[length] != '\0') ++length;
    if (length > db_max_column_name_bytes) throw std::length_error("PostgreSQL column name limit exceeded");
    return std::string_view(name, length);
}
}

// The PGresult owns the field buffers until DbResult has copied the complete row.
void append_row(const PGresult& row, DbResult& result) {
    const std::size_t count = column_count(row);
    std::vector<DbText> fields;
    fields.reserve(count);
    for (int column = 0; static_cast<std::size_t>(column) < count; ++column) {
        if (PQgetisnull(&row, 0, column) != 0) {
            fields.emplace_back();
            continue;
        }
        const auto* value = PQgetvalue(&row, 0, column);
        const auto length = lorica::narrow<std::size_t>(PQgetlength(&row, 0, column));
        if (!value || !length || *length > db_max_value_bytes)
            throw std::length_error("PostgreSQL field limit exceeded");
        const auto bytes = std::as_bytes(std::span(value, *length));
        const auto field = lorica::byte_view::make(bytes.data(), bytes.size(), db_max_value_bytes);
        if (!field) throw std::length_error("PostgreSQL field buffer unavailable");
        fields.emplace_back(std::string_view(value, field->size()));
    }
    result.append(fields);
}

void describe_columns(const PGresult& response, DbResult& result) {
    const std::size_t count = column_count(response);
    std::vector<DbColumnView> columns;
    columns.reserve(count);
    for (int column = 0; static_cast<std::size_t>(column) < count; ++column) {
        const auto type = lorica::narrow<std::uint32_t>(PQftype(&response, column));
        if (!type) throw std::length_error("PostgreSQL column type unavailable");
        columns.push_back(DbColumnView{bounded_name(PQfname(&response, column)), *type});
    }
    result.describe(columns);
}

std::uint64_t parse_affected_rows(const char* text) {
    if (!text) throw DbDisconnected("Unreadable PostgreSQL command tag");
    std::size_t length = 0;
    while (length <= max_count_digits && text[length] != '\0') ++length;
    if (length == 0) return 0;
    if (length > max_count_digits) throw DbDisconnected("Unreadable PostgreSQL command tag");
    std::uint64_t count = 0;
    const auto [end, error] = std::from_chars(text, text + length, count);
    if (error != std::errc() || end != text + length) throw DbDisconnected("Unreadable PostgreSQL command tag");
    return count;
}
}
