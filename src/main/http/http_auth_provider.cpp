#include "duckdb/main/http/http_auth_provider.hpp"

namespace duckdb {

HTTPAuthState::~HTTPAuthState() {
}

HTTPAuthProvider::~HTTPAuthProvider() {
}

string HTTPAuthProvider::GetName() const {
	return "None";
}

PreparedHTTPAuth HTTPAuthProvider::Prepare(Context &, optional_ptr<FileLookupInfo>) {
	return PreparedHTTPAuth();
}

void HTTPAuthProvider::Authenticate(optional_ptr<const HTTPAuthState>, const BaseRequest &, HTTPHeaders &) {
}

} // namespace duckdb
