//===----------------------------------------------------------------------===//
//                         DuckDB
//
// duckdb/main/http/http_auth_provider.hpp
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb/common/common.hpp"
#include "duckdb/common/optional_ptr.hpp"
#include "duckdb/common/shared_ptr.hpp"
#include "duckdb/main/secret/secret.hpp"

namespace duckdb {

class Context;
struct BaseRequest;
struct HTTPHeaders;
struct FileLookupInfo;

//! Credentials of a session. Shared across requests, so a provider that updates them must synchronize access.
class HTTPAuthState {
public:
	DUCKDB_API virtual ~HTTPAuthState();
};

struct PreparedHTTPAuth {
	//! Passed to every authentication of the session, can be null.
	shared_ptr<const HTTPAuthState> state;
	//! Secret with the HTTP options. If null, core looks one up. A reader without a match means no secret.
	unique_ptr<KeyValueSecretReader> http_options;
};

//! Prepares credentials and authenticates requests independently of the transport.
class HTTPAuthProvider {
public:
	DUCKDB_API virtual ~HTTPAuthProvider();

public:
	DUCKDB_API virtual string GetName() const;
	//! Prepare the credentials of a new session. Inputs are only valid during the call.
	DUCKDB_API virtual PreparedHTTPAuth Prepare(Context &context, optional_ptr<FileLookupInfo> info);
	//! Authenticate one attempt without changing transport settings or looking up credentials.
	DUCKDB_API virtual void Authenticate(optional_ptr<const HTTPAuthState> state, const BaseRequest &request,
	                                     HTTPHeaders &headers);
};

} // namespace duckdb
