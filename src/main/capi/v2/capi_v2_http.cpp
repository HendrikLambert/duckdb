#include "duckdb/main/capi_v2/capi_v2_internal.hpp"

#include "duckdb/main/http/http_transport_manager.hpp"

namespace duckdb::capiv2 {

static auto Convert(duckdb_v2_http_session_handle session) -> HTTPTransportManager::Session * {
	return reinterpret_cast<HTTPTransportManager::Session *>(session);
}

static auto Convert(HTTPTransportManager::Session *session) -> duckdb_v2_http_session_handle {
	return reinterpret_cast<duckdb_v2_http_session_handle>(session);
}

static DUCKDB_V2_ERROR CreateHTTPSession(CV2Context &context, const char *scope_path, idx_t scope_path_length,
                                         duckdb_v2_http_session_handle *session, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_STR_ARG(scope_path, scope_path_length);
	return WithErrorHandler(err, [&]() {
		unique_ptr<HTTPTransportManager::Session> result;
		context.WithContext([&](ClientContext &client) {
			auto &manager = DatabaseInstance::GetDatabase(client).config.GetHTTPTransportManager();
			result = make_uniq<HTTPTransportManager::Session>(
			    manager.CreateSession(client, std::string(Convert(scope_path, scope_path_length))));
		});
		*session = Convert(result.release());
	});
}

} // namespace duckdb::capiv2

using namespace duckdb::capiv2;

DUCKDB_V2_ERROR duckdb_v2_http_session_create_from_context(duckdb_v2_context_handle context, const char *scope_path,
                                                           idx_t scope_path_length,
                                                           duckdb_v2_http_session_handle *session,
                                                           duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(session);
	*session = nullptr;
	DUCKDB_CHECK_ARG(context);
	return CreateHTTPSession(*Convert(context), scope_path, scope_path_length, session, err);
}

DUCKDB_V2_ERROR duckdb_v2_http_session_create_from_connection(duckdb_v2_connection_handle connection,
                                                              const char *scope_path, idx_t scope_path_length,
                                                              duckdb_v2_http_session_handle *session,
                                                              duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(session);
	*session = nullptr;
	DUCKDB_CHECK_ARG(connection);
	return CreateHTTPSession(Convert(connection)->context_handle, scope_path, scope_path_length, session, err);
}

DUCKDB_V2_ERROR duckdb_v2_http_session_destroy(duckdb_v2_http_session_handle *session) {
	if (session && *session) {
		delete Convert(*session);
		*session = nullptr;
	}
	return DUCKDB_V2_ERROR_NONE;
}
