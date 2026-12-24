// Domain: data-paging
#include "portus/db.hpp"
#include <utility>
#include "lorica/checked_size.hpp"

namespace portus {
// Charge every name against the shared byte budget before copying any of them.
void DbResult::describe(const std::vector<DbColumnView>& columns) {
    if (described_) throw std::logic_error("DB result already described");
    if (columns.size() > db_max_columns) throw std::length_error("DB result dimensions exceeded");
    auto total = bytes_;
    for (const auto& column : columns) {
        if (column.name.size() > db_max_column_name_bytes)
            throw std::length_error("DB column name limit exceeded");
        const auto next = lorica::checked_add(total, column.name.size());
        if (!next || *next > db_max_result_bytes) throw std::length_error("DB result byte limit exceeded");
        total = *next;
    }
    std::vector<DbColumn> owned;
    owned.reserve(columns.size());
    for (const auto& column : columns) owned.push_back(DbColumn{std::string(column.name), column.type_oid});
    columns_ = std::move(owned);
    described_ = true;
    bytes_ = total;
}
}
