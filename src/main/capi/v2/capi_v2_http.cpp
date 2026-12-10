#include "duckdb/main/capi_v2/capi_v2_internal.hpp"

#include "duckdb/main/http/http_transport_manager.hpp"

namespace duckdb::capiv2 {

struct CV2HTTPRequest {
	CV2HTTPRequest(HTTPTransportManager::Session &session, DUCKDB_V2_HTTP_METHOD method, std::string_view url)
	    : session(session), method(method), url(url) {
	}

	// The session must outlive this request.
	reference<HTTPTransportManager::Session> session;
	DUCKDB_V2_HTTP_METHOD method;
	std::string url;
	// Borrowed, must remain valid and unchanged.
	const_data_ptr_t body = nullptr;
	idx_t body_size = 0;
};

static auto Convert(duckdb_v2_http_request_handle request) -> CV2HTTPRequest * {
	return reinterpret_cast<CV2HTTPRequest *>(request);
}

static auto Convert(CV2HTTPRequest *request) -> duckdb_v2_http_request_handle {
	return reinterpret_cast<duckdb_v2_http_request_handle>(request);
}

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

DUCKDB_V2_ERROR duckdb_v2_http_request_create(duckdb_v2_http_session_handle session, DUCKDB_V2_HTTP_METHOD method,
                                              const char *url, idx_t url_length, duckdb_v2_http_request_handle *request,
                                              duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	*request = nullptr;
	DUCKDB_CHECK_ARG(session);
	DUCKDB_CHECK_STR_ARG(url, url_length);
	return WithErrorHandler(err, [&]() {
		switch (method) {
		case DUCKDB_V2_HTTP_METHOD_GET:
		case DUCKDB_V2_HTTP_METHOD_PUT:
		case DUCKDB_V2_HTTP_METHOD_HEAD:
		case DUCKDB_V2_HTTP_METHOD_DELETE:
		case DUCKDB_V2_HTTP_METHOD_POST:
		case DUCKDB_V2_HTTP_METHOD_OPTIONS:
		case DUCKDB_V2_HTTP_METHOD_PATCH:
			break;
		default:
			throw duckdb::InvalidInputException("Invalid HTTP request method");
		}
		auto result = duckdb::make_uniq<CV2HTTPRequest>(*Convert(session), method, Convert(url, url_length));
		*request = Convert(result.release());
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_request_set_body(duckdb_v2_http_request_handle request, const void *data, idx_t size,
                                                duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	if (size > 0) {
		DUCKDB_CHECK_ARG(data);
	}
	return WithErrorHandler(err, [&]() {
		auto &self = *Convert(request);
		if (self.method != DUCKDB_V2_HTTP_METHOD_PUT && self.method != DUCKDB_V2_HTTP_METHOD_POST &&
		    self.method != DUCKDB_V2_HTTP_METHOD_PATCH) {
			throw duckdb::InvalidInputException("Only PUT, POST and PATCH requests can have a body");
		}
		self.body = static_cast<duckdb::const_data_ptr_t>(data);
		self.body_size = size;
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_request_destroy(duckdb_v2_http_request_handle *request) {
	if (request && *request) {
		delete Convert(*request);
		*request = nullptr;
	}
	return DUCKDB_V2_ERROR_NONE;
}
