// Domain: data-paging
#include "portus/db.hpp"

namespace portus {
namespace {
// SQLSTATE codes are five characters drawn from digits and upper-case ASCII letters.
bool valid_sqlstate_char(char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z');
}
}

// Keep only a well-formed code. Server text, values and detail never reach the exception.
DbRejected::DbRejected(const char* message, std::string_view sqlstate) : std::runtime_error(message) {
    if (sqlstate.size() != sizeof(sqlstate_)) return;
    for (const char c : sqlstate) {
        if (!valid_sqlstate_char(c)) return;
    }
    for (std::size_t index = 0; index < sizeof(sqlstate_); ++index) sqlstate_[index] = sqlstate[index];
    length_ = sizeof(sqlstate_);
}
}
