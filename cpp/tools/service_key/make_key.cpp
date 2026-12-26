// Domain: service-access
#include "make_key.hpp"

#include <utility>

#include "portus/crypto.hpp"
#include "portus/tls_mutual.hpp"

namespace service_key {

MadeKey make_key(const std::filesystem::path& path) {
	const portus::Ed25519PemPair pair = portus::ed25519_generate_pem();
	const auto fingerprint = portus::tls_public_key_sha256(pair.public_key);
	if (!fingerprint) return { .problem = "鍵の指紋を作れません", .public_key = {}, .fingerprint = {} };
	if (Problem problem = place_private_file(path, pair.private_key); !problem.empty()) {
		return { .problem = std::move(problem), .public_key = {}, .fingerprint = {} };
	}
	return { .problem = {}, .public_key = pair.public_key, .fingerprint = *fingerprint };
}

}
