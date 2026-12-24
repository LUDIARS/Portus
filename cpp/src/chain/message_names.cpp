// Domain: service-chain
#include "portus/chain_message.hpp"

namespace portus {

const char* to_string(ChainError error) {
	switch (error) {
	case ChainError::version_unsupported: return "CHAIN_VERSION_UNSUPPORTED";
	case ChainError::unauthenticated: return "CHAIN_UNAUTHENTICATED";
	case ChainError::invalid_argument: return "CHAIN_INVALID_ARGUMENT";
	case ChainError::forbidden: return "CHAIN_FORBIDDEN";
	case ChainError::conflict: return "CHAIN_CONFLICT";
	case ChainError::limit_exceeded: return "CHAIN_LIMIT_EXCEEDED";
	case ChainError::not_found: return "CHAIN_NOT_FOUND";
	case ChainError::gone: return "CHAIN_GONE";
	case ChainError::cancel_unsupported: return "CHAIN_CANCEL_UNSUPPORTED";
	case ChainError::busy: return "CHAIN_BUSY";
	case ChainError::unavailable: return "CHAIN_UNAVAILABLE";
	}
	return "";
}

bool chain_error_retryable(ChainError error) {
	return error == ChainError::busy || error == ChainError::unavailable;
}

const char* to_string(UnitStatus status) {
	switch (status) {
	case UnitStatus::accepted: return "accepted";
	case UnitStatus::running: return "running";
	case UnitStatus::succeeded: return "succeeded";
	case UnitStatus::failed: return "failed";
	case UnitStatus::cancelled: return "cancelled";
	case UnitStatus::timed_out: return "timed_out";
	case UnitStatus::skipped: return "skipped";
	}
	return "";
}

bool is_terminal(UnitStatus status) {
	return status != UnitStatus::accepted && status != UnitStatus::running;
}

const char* to_string(ChainState state) {
	switch (state) {
	case ChainState::pending: return "pending";
	case ChainState::succeeded: return "succeeded";
	case ChainState::failed: return "failed";
	case ChainState::cancelled: return "cancelled";
	case ChainState::timed_out: return "timed_out";
	}
	return "";
}

ChainState chain_state_of(UnitStatus root) {
	switch (root) {
	case UnitStatus::succeeded: return ChainState::succeeded;
	case UnitStatus::failed: return ChainState::failed;
	case UnitStatus::cancelled: return ChainState::cancelled;
	case UnitStatus::timed_out: return ChainState::timed_out;
	case UnitStatus::accepted:
	case UnitStatus::running:
	case UnitStatus::skipped: break;
	}
	return ChainState::pending;
}

const char* to_string(UnitEffect effect) {
	switch (effect) {
	case UnitEffect::none: return "none";
	case UnitEffect::committed: return "committed";
	case UnitEffect::partial: return "partial";
	case UnitEffect::unknown: return "unknown";
	}
	return "";
}

const char* to_string(CancelDisposition disposition) {
	switch (disposition) {
	case CancelDisposition::requested: return "requested";
	case CancelDisposition::already_requested: return "already-requested";
	case CancelDisposition::already_terminal: return "already-terminal";
	}
	return "";
}

}
