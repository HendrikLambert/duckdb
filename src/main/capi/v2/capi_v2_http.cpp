#include "duckdb/main/capi_v2/capi_v2_internal.hpp"

#include "duckdb/main/http/http_transport_manager.hpp"

#include <iterator>
#include <utility>
#include <variant>

namespace duckdb::capiv2 {

class CV2HTTPHeaders {
public:
	explicit CV2HTTPHeaders(HTTPHeaders &headers) : data(Mutable(headers)) {
	}
	explicit CV2HTTPHeaders(const HTTPHeaders &headers) : data(ReadOnly(headers)) {
	}

public:
	const HTTPHeaders &Get() const {
		if (const auto read_only = std::get_if<ReadOnly>(&data)) {
			return read_only->get();
		}
		return std::get<Mutable>(data).get();
	}

	HTTPHeaders &GetMutable() {
		if (const auto mutable_headers = std::get_if<Mutable>(&data)) {
			return mutable_headers->get();
		}
		throw InvalidInputException("Cannot modify const HTTP headers");
	}

	optional_ptr<HTTPHeaders> ExchangeMutableAccess(optional_ptr<HTTPHeaders> access) noexcept {
		D_ASSERT(!access || access.get() == &Get());
		optional_ptr<HTTPHeaders> previous;
		if (const auto mutable_headers = std::get_if<Mutable>(&data)) {
			previous = mutable_headers->get();
		}
		if (access) {
			data = Mutable(*access);
		} else {
			data = ReadOnly(Get());
		}
		return previous;
	}

private:
	using Mutable = reference<HTTPHeaders>;
	using ReadOnly = reference<const HTTPHeaders>;

	std::variant<Mutable, ReadOnly> data;
};

struct CV2HTTPBudget {
	explicit CV2HTTPBudget(const HTTPParams &params) : budget(params, HTTPRetryOutcomeOwner::COORDINATOR) {
	}

	HTTPRetryBudget budget;
	// Recorded by the caller, settled only when the budget is destroyed.
	bool success = true;
	// Reentrant access only, callers must synchronize use across threads.
	bool active = false;
};

class CV2HTTPBudgetUseGuard {
public:
	explicit CV2HTTPBudgetUseGuard(optional_ptr<CV2HTTPBudget> budget) : budget(budget) {
		if (budget) {
			if (budget->active) {
				throw InvalidInputException("HTTP budget is in use");
			}
			budget->active = true;
		}
	}

	~CV2HTTPBudgetUseGuard() noexcept {
		if (budget) {
			budget->active = false;
		}
	}

	CV2HTTPBudgetUseGuard(const CV2HTTPBudgetUseGuard &) = delete;
	CV2HTTPBudgetUseGuard &operator=(const CV2HTTPBudgetUseGuard &) = delete;

private:
	optional_ptr<CV2HTTPBudget> budget;
};

struct CV2HTTPRequestData {
	CV2HTTPRequestData(HTTPTransportManager::Session &session, DUCKDB_V2_HTTP_METHOD method, std::string_view url)
	    : session(session), method(method), url(url) {
	}

	// The session must outlive this request.
	reference<HTTPTransportManager::Session> session;

	DUCKDB_V2_HTTP_METHOD method;
	std::string url;
	HTTPHeaders headers;
	// Borrowed, must remain valid and unchanged.
	const_data_ptr_t body = nullptr;
	idx_t body_size = 0;
	bool automatic_retries = true;
	// Borrowed until cleared, replaced or the request is destroyed.
	optional_ptr<CV2HTTPBudget> budget;

	duckdb_v2_http_on_headers_fn on_headers = nullptr;
	void *headers_user_data = nullptr;
	duckdb_v2_http_on_content_fn on_content = nullptr;
	void *content_user_data = nullptr;
};

class CV2HTTPRequest {
public:
	CV2HTTPRequest(HTTPTransportManager::Session &session, DUCKDB_V2_HTTP_METHOD method, std::string_view url)
	    : data(std::in_place_type<Owned>, session, method, url), headers(std::get<Owned>(data).headers) {
	}

	// Keep the request address, exposed metadata and body storage stable for this borrow.
	// Delivery state and metrics can still change.
	explicit CV2HTTPRequest(const BaseRequest &request) : data(Borrowed(request)), headers(request.headers) {
	}

	// Header handles borrow this wrapper and its data, keep both addresses stable.
	CV2HTTPRequest(const CV2HTTPRequest &) = delete;
	CV2HTTPRequest &operator=(const CV2HTTPRequest &) = delete;

public:
	const CV2HTTPRequestData &GetOwned() const {
		CheckOwned();
		return std::get<Owned>(data);
	}

	CV2HTTPRequestData &GetMutable() {
		CheckOwned();
		CheckNotSending();
		return std::get<Owned>(data);
	}

	DUCKDB_V2_HTTP_METHOD GetMethod() const {
		if (const auto owned = std::get_if<Owned>(&data)) {
			return owned->method;
		}
		const auto &request = std::get<Borrowed>(data).get();
		switch (request.type) {
		case RequestType::GET_REQUEST:
			return DUCKDB_V2_HTTP_METHOD_GET;
		case RequestType::PUT_REQUEST:
			return DUCKDB_V2_HTTP_METHOD_PUT;
		case RequestType::HEAD_REQUEST:
			return DUCKDB_V2_HTTP_METHOD_HEAD;
		case RequestType::DELETE_REQUEST:
			return DUCKDB_V2_HTTP_METHOD_DELETE;
		case RequestType::POST_REQUEST:
			return DUCKDB_V2_HTTP_METHOD_POST;
		case RequestType::OPTIONS_REQUEST:
			return DUCKDB_V2_HTTP_METHOD_OPTIONS;
		case RequestType::PATCH_REQUEST:
			return DUCKDB_V2_HTTP_METHOD_PATCH;
		default:
			throw InternalException("Invalid HTTP request method");
		}
	}

	const string &GetURL() const {
		if (const auto owned = std::get_if<Owned>(&data)) {
			return owned->url;
		}
		return std::get<Borrowed>(data).get().url;
	}

	std::pair<const_data_ptr_t, idx_t> GetBody() const {
		if (const auto owned = std::get_if<Owned>(&data)) {
			return {owned->body, owned->body_size};
		}
		const auto &request = std::get<Borrowed>(data).get();
		const_data_ptr_t body;
		idx_t size;
		switch (request.type) {
		case RequestType::PUT_REQUEST: {
			const auto &put = request.Cast<PutRequestInfo>();
			body = put.buffer_in;
			size = put.buffer_in_len;
			break;
		}
		case RequestType::POST_REQUEST: {
			const auto &post = request.Cast<PostRequestInfo>();
			body = post.buffer_in;
			size = post.buffer_in_len;
			break;
		}
		case RequestType::PATCH_REQUEST: {
			const auto &patch = request.Cast<PatchRequestInfo>();
			body = patch.buffer_in;
			size = patch.buffer_in_len;
			break;
		}
		case RequestType::GET_REQUEST:
		case RequestType::HEAD_REQUEST:
		case RequestType::DELETE_REQUEST:
		case RequestType::OPTIONS_REQUEST:
			return {nullptr, 0};
		default:
			throw InternalException("Invalid HTTP request method");
		}
		D_ASSERT(body || size == 0);
		return {body, size};
	}

	CV2HTTPHeaders &GetHeaders() {
		return headers;
	}

	bool IsOwned() const noexcept {
		return std::holds_alternative<Owned>(data);
	}

	bool IsSending() const noexcept {
		return is_sending;
	}

private:
	friend class CV2HTTPRequestSendGuard;

	void CheckOwned() const {
		if (!IsOwned()) {
			throw InvalidInputException("Cannot modify or send a borrowed HTTP request");
		}
	}

	void CheckNotSending() const {
		if (IsSending()) {
			throw InvalidInputException("HTTP request is being sent");
		}
	}

private:
	using Owned = CV2HTTPRequestData;
	using Borrowed = reference<const BaseRequest>;

	std::variant<Owned, Borrowed> data;
	// Reentrant access only, callers must synchronize use across threads.
	bool is_sending = false;
	CV2HTTPHeaders headers;
};

class CV2HTTPRequestSendGuard {
public:
	explicit CV2HTTPRequestSendGuard(CV2HTTPRequest &request) : request(request) {
		request.CheckOwned();
		request.CheckNotSending();
		mutable_headers = request.GetHeaders().ExchangeMutableAccess(nullptr);
		request.is_sending = true;
	}

	~CV2HTTPRequestSendGuard() noexcept {
		request.get().GetHeaders().ExchangeMutableAccess(mutable_headers);
		request.get().is_sending = false;
	}

	CV2HTTPRequestSendGuard(const CV2HTTPRequestSendGuard &) = delete;
	CV2HTTPRequestSendGuard &operator=(const CV2HTTPRequestSendGuard &) = delete;

private:
	reference<CV2HTTPRequest> request;
	optional_ptr<HTTPHeaders> mutable_headers;
};

class CV2HTTPResponse {
public:
	explicit CV2HTTPResponse(const HTTPResponse &response) : data(Borrowed(response)), headers(Get().headers) {
	}

	explicit CV2HTTPResponse(unique_ptr<HTTPResponse> response)
	    : data(Owned(std::move(response))), headers(Get().headers) {
	}

	CV2HTTPResponse(const CV2HTTPResponse &) = delete;
	CV2HTTPResponse &operator=(const CV2HTTPResponse &) = delete;

public:
	const HTTPResponse &Get() const {
		if (const auto borrowed = std::get_if<Borrowed>(&data)) {
			return borrowed->get();
		}
		return *std::get<Owned>(data);
	}

	CV2HTTPHeaders &GetHeaders() {
		return headers;
	}

	bool IsOwned() const {
		return std::holds_alternative<Owned>(data);
	}

private:
	using Owned = unique_ptr<const HTTPResponse>;
	using Borrowed = reference<const HTTPResponse>;

	// Callback borrows end when the callback returns, final responses own their data.
	std::variant<Owned, Borrowed> data;
	// Borrows the same native headers for the lifetime of this handle.
	CV2HTTPHeaders headers;
};

static auto Convert(duckdb_v2_http_response_handle response) -> CV2HTTPResponse * {
	return reinterpret_cast<CV2HTTPResponse *>(response);
}

static auto Convert(CV2HTTPResponse *response) -> duckdb_v2_http_response_handle {
	return reinterpret_cast<duckdb_v2_http_response_handle>(response);
}

static DUCKDB_V2_HTTP_RETRY_STOP_REASON Convert(HTTPRetryStopReason reason) {
	switch (reason) {
	case HTTPRetryStopReason::NONE:
		return DUCKDB_V2_HTTP_RETRY_STOP_REASON_NONE;
	case HTTPRetryStopReason::RETRY_LIMIT:
		return DUCKDB_V2_HTTP_RETRY_STOP_REASON_RETRY_LIMIT;
	case HTTPRetryStopReason::HOST_QUOTA:
		return DUCKDB_V2_HTTP_RETRY_STOP_REASON_HOST_QUOTA;
	case HTTPRetryStopReason::CORRECTION_LIMIT:
		return DUCKDB_V2_HTTP_RETRY_STOP_REASON_CORRECTION_LIMIT;
	default:
		throw InternalException("Invalid HTTP retry stop reason");
	}
}

static HTTPResponseAction Convert(DUCKDB_V2_HTTP_RESPONSE_ACTION action) {
	switch (action) {
	case DUCKDB_V2_HTTP_RESPONSE_ACTION_CONTINUE:
		return HTTPResponseAction::CONTINUE;
	case DUCKDB_V2_HTTP_RESPONSE_ACTION_BUFFER:
		return HTTPResponseAction::BUFFER;
	case DUCKDB_V2_HTTP_RESPONSE_ACTION_STOP:
		return HTTPResponseAction::STOP;
	case DUCKDB_V2_HTTP_RESPONSE_ACTION_BUFFER_BOUNDED:
		return HTTPResponseAction::BUFFER_BOUNDED;
	default:
		throw InvalidInputException("Invalid HTTP response action");
	}
}

static unique_ptr<HTTPResponse> SendRequest(const CV2HTTPRequestData &self, BaseRequest &request,
                                            DUCKDB_V2_ERROR &callback_error) {
	request.error_policy = HTTPErrorPolicy::RETURN_ERRORS;
	request.automatic_retries = self.automatic_retries;
	if (auto budget = self.budget) {
		request.retry_budget = budget->budget;
	}
	if (self.on_headers) {
		request.response_headers_handler = [&](const HTTPResponse &response) {
			CV2HTTPResponse view(response);
			DUCKDB_V2_HTTP_RESPONSE_ACTION action;
			InvokeWithErrorSlot([&](duckdb_v2_error_info_handle *err) {
				action = self.on_headers(Convert(&view), self.headers_user_data, err);
				callback_error = Convert(*err)->code;
			});
			return Convert(action);
		};
	}
	if (self.on_content) {
		request.response_content_handler = [&](const_data_ptr_t data, idx_t size) {
			DUCKDB_V2_HTTP_RESPONSE_ACTION action;
			InvokeWithErrorSlot([&](duckdb_v2_error_info_handle *err) {
				action = self.on_content(data, size, self.content_user_data, err);
				callback_error = Convert(*err)->code;
			});
			return Convert(action);
		};
	}
	return self.session.get().Request(request);
}

static unique_ptr<HTTPResponse> SendRequest(const CV2HTTPRequestData &self, DUCKDB_V2_ERROR &callback_error) {
	auto &params = self.session.get().Parameters();
	const auto &headers = self.headers;
	switch (self.method) {
	case DUCKDB_V2_HTTP_METHOD_GET: {
		GetRequestInfo request(self.url, headers, params);
		return SendRequest(self, request, callback_error);
	}
	case DUCKDB_V2_HTTP_METHOD_PUT: {
		PutRequestInfo request(self.url, headers, params, self.body, self.body_size,
		                       headers.HasHeader("Content-Type") ? headers.GetHeaderValue("Content-Type") : "");
		return SendRequest(self, request, callback_error);
	}
	case DUCKDB_V2_HTTP_METHOD_HEAD: {
		HeadRequestInfo request(self.url, headers, params);
		return SendRequest(self, request, callback_error);
	}
	case DUCKDB_V2_HTTP_METHOD_DELETE: {
		DeleteRequestInfo request(self.url, headers, params);
		return SendRequest(self, request, callback_error);
	}
	case DUCKDB_V2_HTTP_METHOD_POST: {
		PostRequestInfo request(self.url, headers, params, self.body, self.body_size);
		return SendRequest(self, request, callback_error);
	}
	case DUCKDB_V2_HTTP_METHOD_OPTIONS: {
		OptionsRequestInfo request(self.url, headers, params);
		return SendRequest(self, request, callback_error);
	}
	case DUCKDB_V2_HTTP_METHOD_PATCH: {
		PatchRequestInfo request(self.url, headers, params, self.body, self.body_size,
		                         headers.HasHeader("Content-Type") ? headers.GetHeaderValue("Content-Type") : "");
		return SendRequest(self, request, callback_error);
	}
	default:
		throw InternalException("Invalid HTTP request method");
	}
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

static auto Convert(duckdb_v2_http_budget_handle budget) -> CV2HTTPBudget * {
	return reinterpret_cast<CV2HTTPBudget *>(budget);
}

static auto Convert(CV2HTTPBudget *budget) -> duckdb_v2_http_budget_handle {
	return reinterpret_cast<duckdb_v2_http_budget_handle>(budget);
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

DUCKDB_V2_ERROR duckdb_v2_http_budget_create(duckdb_v2_http_session_handle session,
                                             duckdb_v2_http_budget_handle *budget, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(budget);
	*budget = nullptr;
	DUCKDB_CHECK_ARG(session);
	return WithErrorHandler(err, [&]() {
		auto result = duckdb::make_uniq<CV2HTTPBudget>(Convert(session)->Parameters());
		*budget = Convert(result.release());
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_budget_prepare_retry(duckdb_v2_http_budget_handle budget,
                                                    duckdb_v2_http_response_handle response,
                                                    DUCKDB_V2_HTTP_RETRY_HINT hint,
                                                    DUCKDB_V2_HTTP_RETRY_STOP_REASON *stop_reason,
                                                    duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(budget);
	DUCKDB_CHECK_ARG(response);
	DUCKDB_CHECK_ARG(stop_reason);
	return WithErrorHandler(err, [&]() {
		if (hint != DUCKDB_V2_HTTP_RETRY_HINT_DEFAULT && hint != DUCKDB_V2_HTTP_RETRY_HINT_THROTTLED) {
			throw duckdb::InvalidInputException("Invalid HTTP retry hint");
		}
		if (!Convert(response)->IsOwned()) {
			throw duckdb::InvalidInputException("HTTP retry preparation requires an owned response");
		}
		auto &self = *Convert(budget);
		CV2HTTPBudgetUseGuard guard(self);
		const auto decision =
		    duckdb::HTTPUtil::ClassifyRetry(Convert(response)->Get(), hint == DUCKDB_V2_HTTP_RETRY_HINT_THROTTLED);
		*stop_reason = Convert(self.budget.Prepare(decision));
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_budget_prepare_correction(duckdb_v2_http_budget_handle budget,
                                                         DUCKDB_V2_HTTP_RETRY_STOP_REASON *stop_reason,
                                                         duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(budget);
	DUCKDB_CHECK_ARG(stop_reason);
	return WithErrorHandler(err, [&]() {
		auto &self = *Convert(budget);
		CV2HTTPBudgetUseGuard guard(self);
		*stop_reason = Convert(self.budget.Prepare(duckdb::HTTPRetryDecision::Correction()));
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_budget_get_retries_used(duckdb_v2_http_budget_handle budget, uint64_t *count,
                                                       duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(budget);
	DUCKDB_CHECK_ARG(count);
	return WithErrorHandler(err, [&]() { *count = Convert(budget)->budget.RetriesUsed(); });
}

DUCKDB_V2_ERROR duckdb_v2_http_budget_get_throttled_retries(duckdb_v2_http_budget_handle budget, uint64_t *count,
                                                            duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(budget);
	DUCKDB_CHECK_ARG(count);
	return WithErrorHandler(err, [&]() { *count = Convert(budget)->budget.ThrottledRetries(); });
}

DUCKDB_V2_ERROR duckdb_v2_http_budget_get_outcome(duckdb_v2_http_budget_handle budget, bool *success,
                                                  duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(budget);
	DUCKDB_CHECK_ARG(success);
	return WithErrorHandler(err, [&]() { *success = Convert(budget)->success; });
}

DUCKDB_V2_ERROR duckdb_v2_http_budget_set_outcome(duckdb_v2_http_budget_handle budget, bool success,
                                                  duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(budget);
	return WithErrorHandler(err, [&]() {
		auto &self = *Convert(budget);
		CV2HTTPBudgetUseGuard guard(self);
		self.success = success;
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_budget_destroy(duckdb_v2_http_budget_handle *budget) {
	if (!budget || !*budget) {
		return DUCKDB_V2_ERROR_NONE;
	}
	auto &self = *Convert(*budget);
	if (self.active) {
		return DUCKDB_V2_ERROR_INPUT_INVALID;
	}
	const auto code = WithErrorHandler(nullptr, [&]() {
		if (self.success) {
			self.budget.ReportSuccess();
		} else {
			self.budget.ReportFailure();
		}
	});
	// Release the budget even if settlement failed, without settling from a C++ destructor.
	delete Convert(*budget);
	*budget = nullptr;
	return code;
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

DUCKDB_V2_ERROR duckdb_v2_http_request_set_budget(duckdb_v2_http_request_handle request,
                                                  duckdb_v2_http_budget_handle budget,
                                                  duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	return WithErrorHandler(err, [&]() {
		auto &self = Convert(request)->GetMutable();
		self.budget = Convert(budget);
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_request_get_method(duckdb_v2_http_request_handle request, DUCKDB_V2_HTTP_METHOD *method,
                                                  duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	DUCKDB_CHECK_ARG(method);
	return WithErrorHandler(err, [&]() { *method = Convert(request)->GetMethod(); });
}

DUCKDB_V2_ERROR duckdb_v2_http_request_get_url(duckdb_v2_http_request_handle request, const char **url,
                                               idx_t *url_length, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	DUCKDB_CHECK_ARG(url);
	DUCKDB_CHECK_ARG(url_length);
	return WithErrorHandler(err, [&]() { SetStringOut(url, url_length, Convert(request)->GetURL()); });
}

DUCKDB_V2_ERROR duckdb_v2_http_request_get_body(duckdb_v2_http_request_handle request, const void **data, idx_t *size,
                                                duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	DUCKDB_CHECK_ARG(data);
	DUCKDB_CHECK_ARG(size);
	return WithErrorHandler(err, [&]() {
		const auto body = Convert(request)->GetBody();
		*data = body.first;
		*size = body.second;
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_request_get_headers(duckdb_v2_http_request_handle request,
                                                   duckdb_v2_http_headers_handle *headers,
                                                   duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(headers);
	*headers = nullptr;
	DUCKDB_CHECK_ARG(request);
	return WithErrorHandler(err, [&]() { *headers = Convert(&Convert(request)->GetHeaders()); });
}

DUCKDB_V2_ERROR duckdb_v2_http_request_set_body(duckdb_v2_http_request_handle request, const void *data, idx_t size,
                                                duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	if (size > 0) {
		DUCKDB_CHECK_ARG(data);
	}
	return WithErrorHandler(err, [&]() {
		auto &self = Convert(request)->GetMutable();
		if (self.method != DUCKDB_V2_HTTP_METHOD_PUT && self.method != DUCKDB_V2_HTTP_METHOD_POST &&
		    self.method != DUCKDB_V2_HTTP_METHOD_PATCH) {
			throw duckdb::InvalidInputException("Only PUT, POST and PATCH requests can have a body");
		}
		self.body = static_cast<duckdb::const_data_ptr_t>(data);
		self.body_size = size;
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_request_set_automatic_retries(duckdb_v2_http_request_handle request,
                                                             bool automatic_retries, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	return WithErrorHandler(err, [&]() { Convert(request)->GetMutable().automatic_retries = automatic_retries; });
}

DUCKDB_V2_ERROR duckdb_v2_http_request_set_on_headers(duckdb_v2_http_request_handle request,
                                                      duckdb_v2_http_on_headers_fn callback, void *user_data,
                                                      duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	return WithErrorHandler(err, [&]() {
		auto &self = Convert(request)->GetMutable();
		self.on_headers = callback;
		self.headers_user_data = callback ? user_data : nullptr;
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_request_set_on_content(duckdb_v2_http_request_handle request,
                                                      duckdb_v2_http_on_content_fn callback, void *user_data,
                                                      duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	return WithErrorHandler(err, [&]() {
		auto &self = Convert(request)->GetMutable();
		self.on_content = callback;
		self.content_user_data = callback ? user_data : nullptr;
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_request_send(duckdb_v2_http_request_handle request,
                                            duckdb_v2_http_response_handle *response,
                                            duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(response);
	*response = nullptr;
	DUCKDB_CHECK_ARG(request);
	DUCKDB_V2_ERROR callback_error = DUCKDB_V2_ERROR_NONE;
	const auto code = WithErrorHandler(err, [&]() {
		CV2HTTPRequestSendGuard guard(*Convert(request));
		const auto &self = Convert(request)->GetOwned();
		CV2HTTPBudgetUseGuard budget_guard(self.budget);
		auto result = duckdb::make_uniq<CV2HTTPResponse>(SendRequest(self, callback_error));
		*response = Convert(result.release());
	});
	if (callback_error == DUCKDB_V2_ERROR_NONE) {
		return code;
	}
	// Exception types do not distinguish every C error code.
	if (err && *err) {
		Convert(*err)->code = callback_error;
	}
	return callback_error;
}

DUCKDB_V2_ERROR duckdb_v2_http_request_destroy(duckdb_v2_http_request_handle *request) {
	if (request && *request) {
		if (!Convert(*request)->IsOwned() || Convert(*request)->IsSending()) {
			return DUCKDB_V2_ERROR_INPUT_INVALID;
		}
		delete Convert(*request);
		*request = nullptr;
	}
	return DUCKDB_V2_ERROR_NONE;
}

DUCKDB_V2_ERROR duckdb_v2_http_response_destroy(duckdb_v2_http_response_handle *response) {
	if (response && *response) {
		if (!Convert(*response)->IsOwned()) {
			return DUCKDB_V2_ERROR_INPUT_INVALID;
		}
		delete Convert(*response);
		*response = nullptr;
	}
	return DUCKDB_V2_ERROR_NONE;
}

DUCKDB_V2_ERROR duckdb_v2_http_response_get_status(duckdb_v2_http_response_handle response, uint32_t *status,
                                                   duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(response);
	DUCKDB_CHECK_ARG(status);
	return WithErrorHandler(err, [&]() { *status = static_cast<uint32_t>(Convert(response)->Get().status); });
}

DUCKDB_V2_ERROR duckdb_v2_http_response_get_headers(duckdb_v2_http_response_handle response,
                                                    duckdb_v2_http_headers_handle *headers,
                                                    duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(headers);
	*headers = nullptr;
	DUCKDB_CHECK_ARG(response);
	return WithErrorHandler(err, [&]() { *headers = Convert(&Convert(response)->GetHeaders()); });
}

DUCKDB_V2_ERROR duckdb_v2_http_response_get_body(duckdb_v2_http_response_handle response, const void **data,
                                                 idx_t *size, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(data);
	DUCKDB_CHECK_ARG(size);
	*data = nullptr;
	*size = 0;
	DUCKDB_CHECK_ARG(response);
	return WithErrorHandler(err, [&]() {
		const auto &body = Convert(response)->Get().body;
		*data = body.c_str();
		*size = body.size();
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_response_get_request_error_type(duckdb_v2_http_response_handle response,
                                                               DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE *type,
                                                               duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(response);
	DUCKDB_CHECK_ARG(type);
	return WithErrorHandler(err, [&]() { *type = Convert(Convert(response)->Get().request_error.GetType()); });
}

DUCKDB_V2_ERROR duckdb_v2_http_response_get_request_error_message(duckdb_v2_http_response_handle response,
                                                                  const char **message, idx_t *message_length,
                                                                  duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(response);
	DUCKDB_CHECK_ARG(message);
	DUCKDB_CHECK_ARG(message_length);
	return WithErrorHandler(err, [&]() {
		const auto &error = Convert(response)->Get().request_error;
		if (error.GetType() == duckdb::HTTPRequestErrorType::NONE) {
			*message = nullptr;
			*message_length = 0;
		} else {
			SetStringOut(message, message_length, error.GetMessage());
		}
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_response_get_retry_stop_reason(duckdb_v2_http_response_handle response,
                                                              DUCKDB_V2_HTTP_RETRY_STOP_REASON *reason,
                                                              duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(response);
	DUCKDB_CHECK_ARG(reason);
	return WithErrorHandler(err, [&]() { *reason = Convert(Convert(response)->Get().retry_stop_reason); });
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
		const auto &self = Convert(headers)->Get();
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
		const auto &self = Convert(headers)->Get();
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
		const auto &self = Convert(headers)->Get();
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
