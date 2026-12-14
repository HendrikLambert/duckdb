#include "duckdb/main/capi_v2/capi_v2_internal.hpp"

#include "duckdb/main/http/http_transport_manager.hpp"

#include <iterator>

namespace duckdb::capiv2 {

struct CV2HTTPHeaders {
	HTTPHeaders headers;
	bool is_mutable = true;

	HTTPHeaders &GetMutable() {
		if (!is_mutable) {
			throw InvalidInputException("Cannot modify const HTTP headers");
		}
		return headers;
	}
};

struct CV2HTTPRequest {
	CV2HTTPRequest(HTTPTransportManager::Session &session, DUCKDB_V2_HTTP_METHOD method, std::string_view url)
	    : session(session), method(method), url(url) {
	}

	// The session must outlive this request.
	reference<HTTPTransportManager::Session> session;
	DUCKDB_V2_HTTP_METHOD method;
	std::string url;
	CV2HTTPHeaders headers;
	// Borrowed, must remain valid and unchanged.
	const_data_ptr_t body = nullptr;
	idx_t body_size = 0;
};

struct CV2HTTPResponse {
	explicit CV2HTTPResponse(HTTPResponse &response)
	    : status(static_cast<uint32_t>(response.status)), body(std::move(response.body)),
	      request_error(std::move(response.request_error)) {
		headers.is_mutable = false;
		// HTTPHeaders has no move constructor, transfer values without copying their bytes.
		for (auto &entry : response.headers) {
			headers.headers.Append(entry.first, std::move(entry.second));
		}
	}

	uint32_t status;
	CV2HTTPHeaders headers;
	std::string body;
	HTTPRequestError request_error;
};

static auto Convert(duckdb_v2_http_response_handle response) -> CV2HTTPResponse * {
	return reinterpret_cast<CV2HTTPResponse *>(response);
}

static DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE Convert(HTTPRequestErrorType type) {
	switch (type) {
	case HTTPRequestErrorType::NONE:
		return DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE_NONE;
	case HTTPRequestErrorType::UNKNOWN:
		return DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE_UNKNOWN;
	case HTTPRequestErrorType::TIMEOUT:
		return DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE_TIMEOUT;
	case HTTPRequestErrorType::CONNECT:
		return DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE_CONNECT;
	case HTTPRequestErrorType::TLS:
		return DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE_TLS;
	case HTTPRequestErrorType::TRANSPORT:
		return DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE_TRANSPORT;
	default:
		throw InternalException("Invalid HTTP request error type");
	}
}

static auto Convert(duckdb_v2_http_request_handle request) -> CV2HTTPRequest * {
	return reinterpret_cast<CV2HTTPRequest *>(request);
}

static auto Convert(CV2HTTPRequest *request) -> duckdb_v2_http_request_handle {
	return reinterpret_cast<duckdb_v2_http_request_handle>(request);
}

static auto Convert(duckdb_v2_http_headers_handle headers) -> CV2HTTPHeaders * {
	return reinterpret_cast<CV2HTTPHeaders *>(headers);
}

static auto Convert(CV2HTTPHeaders *headers) -> duckdb_v2_http_headers_handle {
	return reinterpret_cast<duckdb_v2_http_headers_handle>(headers);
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

DUCKDB_V2_ERROR duckdb_v2_http_request_get_headers(duckdb_v2_http_request_handle request,
                                                   duckdb_v2_http_headers_handle *headers,
                                                   duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(headers);
	*headers = nullptr;
	DUCKDB_CHECK_ARG(request);
	return WithErrorHandler(err, [&]() { *headers = Convert(&Convert(request)->headers); });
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

DUCKDB_V2_ERROR duckdb_v2_http_response_destroy(duckdb_v2_http_response_handle *response) {
	if (response && *response) {
		delete Convert(*response);
		*response = nullptr;
	}
	return DUCKDB_V2_ERROR_NONE;
}

DUCKDB_V2_ERROR duckdb_v2_http_response_get_status(duckdb_v2_http_response_handle response, uint32_t *status,
                                                   duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(response);
	DUCKDB_CHECK_ARG(status);
	return WithErrorHandler(err, [&]() { *status = Convert(response)->status; });
}

DUCKDB_V2_ERROR duckdb_v2_http_response_get_headers(duckdb_v2_http_response_handle response,
                                                    duckdb_v2_http_headers_handle *headers,
                                                    duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(headers);
	*headers = nullptr;
	DUCKDB_CHECK_ARG(response);
	return WithErrorHandler(err, [&]() { *headers = Convert(&Convert(response)->headers); });
}

DUCKDB_V2_ERROR duckdb_v2_http_response_get_body(duckdb_v2_http_response_handle response, const void **data,
                                                 idx_t *size, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(data);
	DUCKDB_CHECK_ARG(size);
	*data = nullptr;
	*size = 0;
	DUCKDB_CHECK_ARG(response);
	return WithErrorHandler(err, [&]() {
		auto &self = *Convert(response);
		// Native failures carry no separate marker for an available empty body.
		if (self.request_error.GetType() != duckdb::HTTPRequestErrorType::NONE && self.body.empty()) {
			throw duckdb::InvalidInputException("No buffered HTTP response body is available");
		}
		*data = self.body.c_str();
		*size = self.body.size();
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_response_get_request_error_type(duckdb_v2_http_response_handle response,
                                                               DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE *type,
                                                               duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(response);
	DUCKDB_CHECK_ARG(type);
	return WithErrorHandler(err, [&]() { *type = Convert(Convert(response)->request_error.GetType()); });
}

DUCKDB_V2_ERROR duckdb_v2_http_response_get_request_error_message(duckdb_v2_http_response_handle response,
                                                                  const char **message, idx_t *message_length,
                                                                  duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(response);
	DUCKDB_CHECK_ARG(message);
	DUCKDB_CHECK_ARG(message_length);
	return WithErrorHandler(err, [&]() {
		auto &error = Convert(response)->request_error;
		if (error.GetType() == duckdb::HTTPRequestErrorType::NONE) {
			*message = nullptr;
			*message_length = 0;
		} else {
			SetStringOut(message, message_length, error.GetMessage());
		}
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_headers_set(duckdb_v2_http_headers_handle headers, const char *name, idx_t name_length,
                                           const char *value, idx_t value_length, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(headers);
	DUCKDB_CHECK_STR_ARG(name, name_length);
	DUCKDB_CHECK_STR_ARG(value, value_length);
	return WithErrorHandler(err, [&]() {
		Convert(headers)->GetMutable().Set(std::string(Convert(name, name_length)),
		                                   std::string(Convert(value, value_length)));
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_headers_append(duckdb_v2_http_headers_handle headers, const char *name,
                                              idx_t name_length, const char *value, idx_t value_length,
                                              duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(headers);
	DUCKDB_CHECK_STR_ARG(name, name_length);
	DUCKDB_CHECK_STR_ARG(value, value_length);
	return WithErrorHandler(err, [&]() {
		Convert(headers)->GetMutable().Append(std::string(Convert(name, name_length)),
		                                      std::string(Convert(value, value_length)));
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_headers_remove_all(duckdb_v2_http_headers_handle headers, const char *name,
                                                  idx_t name_length, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(headers);
	DUCKDB_CHECK_STR_ARG(name, name_length);
	return WithErrorHandler(
	    err, [&]() { Convert(headers)->GetMutable().RemoveAll(std::string(Convert(name, name_length))); });
}

DUCKDB_V2_ERROR duckdb_v2_http_headers_get(duckdb_v2_http_headers_handle headers, const char *name, idx_t name_length,
                                           const char **value, idx_t *value_length, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(headers);
	DUCKDB_CHECK_STR_ARG(name, name_length);
	DUCKDB_CHECK_ARG(value);
	DUCKDB_CHECK_ARG(value_length);
	return WithErrorHandler(err, [&]() {
		auto key = Convert(name, name_length);
		const auto &self = Convert(headers)->headers;
		for (const auto &entry : self) {
			if (duckdb::StringUtil::CIEquals(entry.first, key)) {
				SetStringOut(value, value_length, entry.second);
				return;
			}
		}
		*value = nullptr;
		*value_length = 0;
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_headers_get_count(duckdb_v2_http_headers_handle headers, idx_t *count,
                                                 duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(headers);
	DUCKDB_CHECK_ARG(count);
	return WithErrorHandler(err, [&]() {
		const auto &self = Convert(headers)->headers;
		*count = std::distance(self.begin(), self.end());
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_headers_get_at(duckdb_v2_http_headers_handle headers, idx_t index, const char **name,
                                              idx_t *name_length, const char **value, idx_t *value_length,
                                              duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(headers);
	DUCKDB_CHECK_ARG(name);
	DUCKDB_CHECK_ARG(name_length);
	DUCKDB_CHECK_ARG(value);
	DUCKDB_CHECK_ARG(value_length);
	return WithErrorHandler(err, [&]() {
		const auto &self = Convert(headers)->headers;
		auto entry = self.begin();
		for (idx_t i = 0; i < index && entry != self.end(); i++) {
			++entry;
		}
		if (entry == self.end()) {
			throw duckdb::Exception(duckdb::ExceptionType::OUT_OF_RANGE, "HTTP header index is out of range");
		}
		SetStringOut(name, name_length, entry->first);
		SetStringOut(value, value_length, entry->second);
	});
}
