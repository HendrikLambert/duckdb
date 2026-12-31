#include "duckdb/main/capi_v2/capi_v2_internal.hpp"

#include "duckdb/common/file_lookup_info.hpp"
#include "duckdb/main/http/http_auth_provider.hpp"
#include "duckdb/main/http/http_transport_manager.hpp"
#include "duckdb/main/secret/secret.hpp"

#include <iterator>
#include <utility>

namespace duckdb::capiv2 {

class CV2HTTPHeaders {
public:
	explicit CV2HTTPHeaders(HTTPHeaders &headers) : headers(headers), mutable_headers(headers) {
	}
	explicit CV2HTTPHeaders(const HTTPHeaders &headers) : headers(headers) {
	}

public:
	const HTTPHeaders &Get() const {
		return headers;
	}

	HTTPHeaders &GetMutable() {
		if (!mutable_headers) {
			throw InvalidInputException("Cannot modify const HTTP headers");
		}
		return *mutable_headers;
	}

private:
	const HTTPHeaders &headers;
	// Not set for read-only headers.
	optional_ptr<HTTPHeaders> mutable_headers;
};

struct CV2HTTPSession {
	explicit CV2HTTPSession(HTTPTransportManager::Session session_p)
	    : session(make_shared_ptr<HTTPTransportManager::Session>(std::move(session_p))) {
	}

	// Shared with the requests created from it.
	shared_ptr<HTTPTransportManager::Session> session;
};

struct CV2HTTPSessionOptions {
	bool HasSecretChoice() const {
		return !secret_name.empty() || auth_provider || http_secret;
	}

	string secret_name;
	// Unset uses the default, null disables authentication.
	optional<shared_ptr<HTTPAuthProvider>> auth_provider;
	// Unset leaves the choice to the auth provider or the lookup by path, null means no secret.
	optional<unique_ptr<KeyValueSecret>> http_secret;
	bool follow_redirects = true;
	bool require_server_certificate_verification = false;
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

static shared_ptr<BaseRequest> CreateNativeRequest(DUCKDB_V2_HTTP_METHOD method, const string &url,
                                                   HTTPParams &params) {
	const HTTPHeaders headers;
	switch (method) {
	case DUCKDB_V2_HTTP_METHOD_GET:
		return make_shared_ptr<GetRequestInfo>(url, headers, params);
	case DUCKDB_V2_HTTP_METHOD_PUT:
		return make_shared_ptr<PutRequestInfo>(url, headers, params, nullptr, 0, "");
	case DUCKDB_V2_HTTP_METHOD_HEAD:
		return make_shared_ptr<HeadRequestInfo>(url, headers, params);
	case DUCKDB_V2_HTTP_METHOD_DELETE:
		return make_shared_ptr<DeleteRequestInfo>(url, headers, params);
	case DUCKDB_V2_HTTP_METHOD_POST:
		return make_shared_ptr<PostRequestInfo>(url, headers, params, nullptr, 0);
	case DUCKDB_V2_HTTP_METHOD_OPTIONS:
		return make_shared_ptr<OptionsRequestInfo>(url, headers, params);
	case DUCKDB_V2_HTTP_METHOD_PATCH:
		return make_shared_ptr<PatchRequestInfo>(url, headers, params, nullptr, 0, "");
	default:
		throw InvalidInputException("Invalid HTTP request method");
	}
}

// Calls the function with the concrete request, returns false if the method takes no body.
template <class REQUEST, class FUNC>
static bool VisitBodyRequest(REQUEST &request, FUNC &&func) {
	switch (request.type) {
	case RequestType::PUT_REQUEST:
		func(request.template Cast<PutRequestInfo>());
		return true;
	case RequestType::POST_REQUEST:
		func(request.template Cast<PostRequestInfo>());
		return true;
	case RequestType::PATCH_REQUEST:
		func(request.template Cast<PatchRequestInfo>());
		return true;
	default:
		return false;
	}
}

struct CV2HTTPRequestData {
	CV2HTTPRequestData(shared_ptr<HTTPTransportManager::Session> session_p, DUCKDB_V2_HTTP_METHOD method,
	                   const string &url)
	    : session(std::move(session_p)), request(CreateNativeRequest(method, url, session->Parameters())),
	      headers(request->headers) {
		request->error_policy = HTTPErrorPolicy::RETURN_ERRORS;
	}

	shared_ptr<HTTPTransportManager::Session> session;
	// Destroys the concrete type, BaseRequest has no virtual destructor.
	shared_ptr<BaseRequest> request;
	// The caller's headers. Sends use a copy, since authentication adds credentials to it.
	HTTPHeaders headers;
	// Expires when the caller destroys the budget, sends then use their own.
	weak_ptr<CV2HTTPBudget> budget;
	// Set by a failing callback of the current send.
	DUCKDB_V2_ERROR callback_error = DUCKDB_V2_ERROR_NONE;
	// Reentrant access only, callers must synchronize use across threads.
	bool is_sending = false;
};

class CV2HTTPRequest {
public:
	explicit CV2HTTPRequest(unique_ptr<CV2HTTPRequestData> owned_p)
	    : owned(std::move(owned_p)), request(*owned->request), headers(owned->headers) {
	}

	explicit CV2HTTPRequest(const BaseRequest &request) : request(request), headers(request.headers) {
	}

public:
	const BaseRequest &Get() const {
		return request;
	}

	CV2HTTPRequestData &GetMutable() {
		if (!owned) {
			throw InvalidInputException("Cannot modify or send a borrowed HTTP request");
		}
		if (owned->is_sending) {
			throw InvalidInputException("HTTP request is being sent");
		}
		return *owned;
	}

	CV2HTTPHeaders &GetHeaders() {
		return headers;
	}

	bool CanDestroy() const {
		return owned && !owned->is_sending;
	}

private:
	// Not set for a request borrowed by a provider.
	unique_ptr<CV2HTTPRequestData> owned;
	const BaseRequest &request;
	CV2HTTPHeaders headers;
};

class CV2HTTPRequestSendGuard {
public:
	explicit CV2HTTPRequestSendGuard(CV2HTTPRequestData &request) : request(request) {
		request.is_sending = true;
	}

	~CV2HTTPRequestSendGuard() noexcept {
		request.is_sending = false;
	}

	CV2HTTPRequestSendGuard(const CV2HTTPRequestSendGuard &) = delete;
	CV2HTTPRequestSendGuard &operator=(const CV2HTTPRequestSendGuard &) = delete;

private:
	CV2HTTPRequestData &request;
};

class CV2HTTPResponse {
public:
	explicit CV2HTTPResponse(unique_ptr<const HTTPResponse> owned_p)
	    : owned(std::move(owned_p)), response(*owned), headers(response.headers) {
	}

	explicit CV2HTTPResponse(const HTTPResponse &response) : response(response), headers(response.headers) {
	}

public:
	const HTTPResponse &Get() const {
		return response;
	}

	CV2HTTPHeaders &GetHeaders() {
		return headers;
	}

	bool IsOwned() const {
		return owned != nullptr;
	}

private:
	// Not set for a response borrowed by a callback.
	unique_ptr<const HTTPResponse> owned;
	const HTTPResponse &response;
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

static DUCKDB_V2_HTTP_METHOD Convert(RequestType type) {
	switch (type) {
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

static unique_ptr<HTTPResponse> SendRequest(CV2HTTPRequestData &self) {
	auto &request = *self.request;
	request.headers = self.headers;
	// PUT and PATCH pass the content type separately.
	const auto content_type =
	    self.headers.HasHeader("Content-Type") ? self.headers.GetHeaderValue("Content-Type") : string();
	if (request.type == RequestType::PUT_REQUEST) {
		request.Cast<PutRequestInfo>().content_type = content_type;
	} else if (request.type == RequestType::PATCH_REQUEST) {
		request.Cast<PatchRequestInfo>().content_type = content_type;
	}
	return self.session->Request(request);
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

static auto Convert(duckdb_v2_http_session_handle session) -> CV2HTTPSession * {
	return reinterpret_cast<CV2HTTPSession *>(session);
}

static auto Convert(CV2HTTPSession *session) -> duckdb_v2_http_session_handle {
	return reinterpret_cast<duckdb_v2_http_session_handle>(session);
}

// The handle is the only lasting owner of a budget.
static auto Convert(duckdb_v2_http_budget_handle budget) -> shared_ptr<CV2HTTPBudget> * {
	return reinterpret_cast<shared_ptr<CV2HTTPBudget> *>(budget);
}

static auto Convert(shared_ptr<CV2HTTPBudget> *budget) -> duckdb_v2_http_budget_handle {
	return reinterpret_cast<duckdb_v2_http_budget_handle>(budget);
}

struct CV2HTTPAuthState : public HTTPAuthState {
	explicit CV2HTTPAuthState(const duckdb_v2_opaque &state) : data(state.ptr, state.destroy, state.equals) {
	}

	CV2UserData data;
};

struct CV2HTTPAuthProviderConfig {
	string name;
	duckdb_v2_http_auth_provider_prepare_callback_fn prepare = nullptr;
	duckdb_v2_http_auth_provider_authenticate_callback_fn authenticate = nullptr;
	shared_ptr<CV2UserData> user_data;
};

class CV2CallbackHTTPAuthProvider final : public HTTPAuthProvider {
public:
	explicit CV2CallbackHTTPAuthProvider(CV2HTTPAuthProviderConfig config_p) : config(std::move(config_p)) {
		if (config.name.empty()) {
			throw InvalidInputException("An HTTP authentication provider must have a name");
		}
		if (!config.authenticate) {
			throw InvalidInputException("HTTP authentication provider \"%s\" must have an authenticate callback",
			                            config.name);
		}
	}

	string GetName() const override {
		return config.name;
	}

	PreparedHTTPAuth Prepare(Context &context, optional_ptr<FileLookupInfo> info) override {
		PreparedHTTPAuth result;
		if (!config.prepare) {
			return result;
		}
		// A C API context cannot represent a database without a connection.
		auto client = context.TryGetClientContext();
		if (!client) {
			throw InvalidInputException(
			    "HTTP authentication provider \"%s\" cannot prepare credentials without a connection", config.name);
		}
		CV2CallbackContext callback_context(*client);
		const auto path = info ? info->file.path : string();
		string secret_name;
		const auto has_secret_name =
		    info && info->file.extended_info && info->file.extended_info->TryGetSecretName(secret_name);

		duckdb_v2_opaque state = {};
		duckdb_v2_secret_handle secret = nullptr;
		bool has_secret = false;
		CV2ErrorInfo error;
		auto error_slot = Convert(&error);
		config.prepare(GetUserData(), Convert(&callback_context), path.data(), path.size(),
		               has_secret_name ? secret_name.data() : nullptr, secret_name.size(), &state, &secret, &has_secret,
		               &error_slot);
		// Take ownership before reporting an error.
		result.state = make_shared_ptr<CV2HTTPAuthState>(state);
		unique_ptr<KeyValueSecret> http_secret;
		if (secret) {
			http_secret = CopySecret(secret);
			duckdb_v2_secret_destroy(&secret);
		}
		if (error.HasError()) {
			error.ThrowAsException();
		}
		if (has_secret) {
			result.http_options = http_secret ? make_uniq<KeyValueSecretReader>(std::move(http_secret), context)
			                                  : make_uniq<KeyValueSecretReader>(context, nullptr, nullptr, 0);
		}
		return result;
	}

	void Authenticate(optional_ptr<const HTTPAuthState> state, const BaseRequest &request,
	                  HTTPHeaders &headers) override {
		const auto state_data = state ? static_cast<const CV2HTTPAuthState &>(*state).data.GetData() : nullptr;
		CV2HTTPRequest request_view(request);
		CV2HTTPHeaders headers_view(headers);
		InvokeWithErrorSlot([&](duckdb_v2_error_info_handle *err) {
			config.authenticate(GetUserData(), state_data, Convert(&request_view), Convert(&headers_view), err);
		});
	}

private:
	void *GetUserData() const {
		return config.user_data ? config.user_data->GetData() : nullptr;
	}

private:
	const CV2HTTPAuthProviderConfig config;
};

struct CV2HTTPAuthProvider {
	explicit CV2HTTPAuthProvider(DatabaseInstance &db) : db(db) {
	}

	// Copies the configuration, later changes to it have no effect on the result.
	shared_ptr<HTTPAuthProvider> Build() const {
		return make_shared_ptr<CV2CallbackHTTPAuthProvider>(config);
	}

	DatabaseInstance &db;
	CV2HTTPAuthProviderConfig config;
};

static auto Convert(duckdb_v2_http_auth_provider_handle provider) -> CV2HTTPAuthProvider * {
	return reinterpret_cast<CV2HTTPAuthProvider *>(provider);
}

static auto Convert(CV2HTTPAuthProvider *provider) -> duckdb_v2_http_auth_provider_handle {
	return reinterpret_cast<duckdb_v2_http_auth_provider_handle>(provider);
}

static auto Convert(duckdb_v2_http_session_options_handle options) -> CV2HTTPSessionOptions * {
	return reinterpret_cast<CV2HTTPSessionOptions *>(options);
}

static auto Convert(CV2HTTPSessionOptions *options) -> duckdb_v2_http_session_options_handle {
	return reinterpret_cast<duckdb_v2_http_session_options_handle>(options);
}

static HTTPTransportManager::Session CreateHTTPSession(ClientContext &client, string path,
                                                       optional_ptr<const CV2HTTPSessionOptions> options) {
	auto &config = DatabaseInstance::GetDatabase(client).config;
	auto &manager = config.GetHTTPTransportManager();
	auto &context = client.GetContext();
	FileLookupInfo info(std::move(path));
	if (!options || !options->HasSecretChoice()) {
		return manager.CreateSession(context, info);
	}
	if (!options->secret_name.empty()) {
		info.file.extended_info = make_shared_ptr<ExtendedOpenFileInfo>();
		info.file.extended_info->options[ExtendedOpenFileInfo::SECRET_OPTION] = Value(options->secret_name);
	}
	const auto auth_provider = options->auth_provider ? *options->auth_provider : config.GetHTTPAuthProvider();
	if (!options->http_secret) {
		return manager.CreateSession(context, info, auth_provider);
	}
	if (const auto &secret = *options->http_secret) {
		KeyValueSecretReader reader(*secret, context);
		return manager.CreateSession(context, info, auth_provider, reader);
	}
	KeyValueSecretReader no_secret(context, nullptr, nullptr, 0);
	return manager.CreateSession(context, info, auth_provider, no_secret);
}

static DUCKDB_V2_ERROR CreateHTTPSession(CV2Context &context, const char *path, idx_t path_length,
                                         duckdb_v2_http_session_options_handle options,
                                         duckdb_v2_http_session_handle *session, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_STR_ARG(path, path_length);
	return WithErrorHandler(err, [&]() {
		unique_ptr<CV2HTTPSession> result;
		context.WithContext([&](ClientContext &client) {
			result = make_uniq<CV2HTTPSession>(
			    CreateHTTPSession(client, string(Convert(path, path_length)), Convert(options)));
		});
		if (options) {
			auto &params = result->session->Parameters();
			params.follow_location = Convert(options)->follow_redirects;
			if (Convert(options)->require_server_certificate_verification) {
				params.RequireServerCertificateVerification();
			}
		}
		*session = Convert(result.release());
	});
}

} // namespace duckdb::capiv2

using namespace duckdb::capiv2;

DUCKDB_V2_ERROR duckdb_v2_http_auth_provider_create(duckdb_v2_factory_handle factory,
                                                    duckdb_v2_http_auth_provider_handle *provider,
                                                    duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(provider);
	*provider = nullptr;
	DUCKDB_CHECK_ARG(factory);
	return WithErrorHandler(err, [&]() {
		*provider = Convert(duckdb::make_uniq<CV2HTTPAuthProvider>(Convert(factory)->GetDatabase()).release());
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_auth_provider_set_name(duckdb_v2_http_auth_provider_handle provider, const char *name,
                                                      idx_t name_length, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(provider);
	DUCKDB_CHECK_STR_ARG(name, name_length);
	return WithErrorHandler(err, [&]() { Convert(provider)->config.name = std::string(Convert(name, name_length)); });
}

DUCKDB_V2_ERROR duckdb_v2_http_auth_provider_set_user_data(duckdb_v2_http_auth_provider_handle provider,
                                                           duckdb_v2_opaque *data, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(provider);
	DUCKDB_CHECK_ARG(data);
	return WithErrorHandler(err, [&]() {
		Convert(provider)->config.user_data =
		    duckdb::make_shared_ptr<CV2UserData>(data->ptr, data->destroy, data->equals);
	});
}

DUCKDB_V2_ERROR
duckdb_v2_http_auth_provider_set_prepare_callback(duckdb_v2_http_auth_provider_handle provider,
                                                  duckdb_v2_http_auth_provider_prepare_callback_fn callback,
                                                  duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(provider);
	return WithErrorHandler(err, [&]() { Convert(provider)->config.prepare = callback; });
}

DUCKDB_V2_ERROR
duckdb_v2_http_auth_provider_set_authenticate_callback(duckdb_v2_http_auth_provider_handle provider,
                                                       duckdb_v2_http_auth_provider_authenticate_callback_fn callback,
                                                       duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(provider);
	return WithErrorHandler(err, [&]() { Convert(provider)->config.authenticate = callback; });
}

DUCKDB_V2_ERROR duckdb_v2_http_auth_provider_register(duckdb_v2_http_auth_provider_handle provider,
                                                      duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(provider);
	return WithErrorHandler(err, [&]() {
		auto &self = *Convert(provider);
		self.db.config.SetHTTPAuthProvider(self.Build());
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_auth_provider_destroy(duckdb_v2_http_auth_provider_handle *provider) {
	if (provider && *provider) {
		delete Convert(*provider);
		*provider = nullptr;
	}
	return DUCKDB_V2_ERROR_NONE;
}

DUCKDB_V2_ERROR duckdb_v2_http_session_options_create(duckdb_v2_factory_handle factory,
                                                      duckdb_v2_http_session_options_handle *options,
                                                      duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(options);
	*options = nullptr;
	DUCKDB_CHECK_ARG(factory);
	return WithErrorHandler(err, [&]() { *options = Convert(duckdb::make_uniq<CV2HTTPSessionOptions>().release()); });
}

DUCKDB_V2_ERROR duckdb_v2_http_session_options_set_secret_name(duckdb_v2_http_session_options_handle options,
                                                               const char *name, idx_t name_length,
                                                               duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(options);
	DUCKDB_CHECK_STR_ARG(name, name_length);
	return WithErrorHandler(err, [&]() { Convert(options)->secret_name = std::string(Convert(name, name_length)); });
}

DUCKDB_V2_ERROR duckdb_v2_http_session_options_set_auth_provider(duckdb_v2_http_session_options_handle options,
                                                                 duckdb_v2_http_auth_provider_handle provider,
                                                                 duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(options);
	return WithErrorHandler(
	    err, [&]() { Convert(options)->auth_provider = provider ? Convert(provider)->Build() : nullptr; });
}

DUCKDB_V2_ERROR duckdb_v2_http_session_options_set_http_secret(duckdb_v2_http_session_options_handle options,
                                                               duckdb_v2_secret_handle secret,
                                                               duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(options);
	return WithErrorHandler(err, [&]() { Convert(options)->http_secret = secret ? CopySecret(secret) : nullptr; });
}

DUCKDB_V2_ERROR duckdb_v2_http_session_options_set_follow_redirects(duckdb_v2_http_session_options_handle options,
                                                                    bool follow_redirects,
                                                                    duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(options);
	return WithErrorHandler(err, [&]() { Convert(options)->follow_redirects = follow_redirects; });
}

DUCKDB_V2_ERROR duckdb_v2_http_session_options_set_require_server_certificate_verification(
    duckdb_v2_http_session_options_handle options, bool require, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(options);
	return WithErrorHandler(err, [&]() { Convert(options)->require_server_certificate_verification = require; });
}

DUCKDB_V2_ERROR duckdb_v2_http_session_options_destroy(duckdb_v2_http_session_options_handle *options) {
	if (options && *options) {
		delete Convert(*options);
		*options = nullptr;
	}
	return DUCKDB_V2_ERROR_NONE;
}

DUCKDB_V2_ERROR duckdb_v2_http_session_create_from_context(duckdb_v2_context_handle context, const char *path,
                                                           idx_t path_length,
                                                           duckdb_v2_http_session_options_handle options,
                                                           duckdb_v2_http_session_handle *session,
                                                           duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(session);
	*session = nullptr;
	DUCKDB_CHECK_ARG(context);
	return CreateHTTPSession(*Convert(context), path, path_length, options, session, err);
}

DUCKDB_V2_ERROR duckdb_v2_http_session_create_from_connection(duckdb_v2_connection_handle connection, const char *path,
                                                              idx_t path_length,
                                                              duckdb_v2_http_session_options_handle options,
                                                              duckdb_v2_http_session_handle *session,
                                                              duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(session);
	*session = nullptr;
	DUCKDB_CHECK_ARG(connection);
	return CreateHTTPSession(Convert(connection)->context_handle, path, path_length, options, session, err);
}

DUCKDB_V2_ERROR duckdb_v2_http_session_invalidate_connections(duckdb_v2_http_session_handle session,
                                                              duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(session);
	return WithErrorHandler(err, [&]() { Convert(session)->session->Invalidate(); });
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
		auto result = duckdb::make_uniq<duckdb::shared_ptr<CV2HTTPBudget>>(
		    duckdb::make_shared_ptr<CV2HTTPBudget>(Convert(session)->session->Parameters()));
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
		auto &self = **Convert(budget);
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
		auto &self = **Convert(budget);
		CV2HTTPBudgetUseGuard guard(self);
		*stop_reason = Convert(self.budget.Prepare(duckdb::HTTPRetryDecision::Correction()));
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_budget_get_retries_used(duckdb_v2_http_budget_handle budget, uint64_t *count,
                                                       duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(budget);
	DUCKDB_CHECK_ARG(count);
	return WithErrorHandler(err, [&]() { *count = (*Convert(budget))->budget.RetriesUsed(); });
}

DUCKDB_V2_ERROR duckdb_v2_http_budget_get_throttled_retries(duckdb_v2_http_budget_handle budget, uint64_t *count,
                                                            duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(budget);
	DUCKDB_CHECK_ARG(count);
	return WithErrorHandler(err, [&]() { *count = (*Convert(budget))->budget.ThrottledRetries(); });
}

DUCKDB_V2_ERROR duckdb_v2_http_budget_get_outcome(duckdb_v2_http_budget_handle budget, bool *success,
                                                  duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(budget);
	DUCKDB_CHECK_ARG(success);
	return WithErrorHandler(err, [&]() { *success = (*Convert(budget))->success; });
}

DUCKDB_V2_ERROR duckdb_v2_http_budget_set_outcome(duckdb_v2_http_budget_handle budget, bool success,
                                                  duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(budget);
	return WithErrorHandler(err, [&]() {
		auto &self = **Convert(budget);
		CV2HTTPBudgetUseGuard guard(self);
		self.success = success;
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_budget_destroy(duckdb_v2_http_budget_handle *budget) {
	if (!budget || !*budget) {
		return DUCKDB_V2_ERROR_NONE;
	}
	auto &self = **Convert(*budget);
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
		auto data = duckdb::make_uniq<CV2HTTPRequestData>(Convert(session)->session, method,
		                                                  duckdb::string(Convert(url, url_length)));
		auto result = duckdb::make_uniq<CV2HTTPRequest>(std::move(data));
		*request = Convert(result.release());
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_request_set_budget(duckdb_v2_http_request_handle request,
                                                  duckdb_v2_http_budget_handle budget,
                                                  duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	return WithErrorHandler(err, [&]() {
		auto &self = Convert(request)->GetMutable();
		self.budget.reset();
		if (budget) {
			self.budget = *Convert(budget);
		}
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_request_get_method(duckdb_v2_http_request_handle request, DUCKDB_V2_HTTP_METHOD *method,
                                                  duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	DUCKDB_CHECK_ARG(method);
	return WithErrorHandler(err, [&]() { *method = Convert(Convert(request)->Get().type); });
}

DUCKDB_V2_ERROR duckdb_v2_http_request_get_url(duckdb_v2_http_request_handle request, const char **url,
                                               idx_t *url_length, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	DUCKDB_CHECK_ARG(url);
	DUCKDB_CHECK_ARG(url_length);
	return WithErrorHandler(err, [&]() { SetStringOut(url, url_length, Convert(request)->Get().url); });
}

DUCKDB_V2_ERROR duckdb_v2_http_request_get_body(duckdb_v2_http_request_handle request, const void **data, idx_t *size,
                                                duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	DUCKDB_CHECK_ARG(data);
	DUCKDB_CHECK_ARG(size);
	return WithErrorHandler(err, [&]() {
		*data = nullptr;
		*size = 0;
		VisitBodyRequest(Convert(request)->Get(), [&](const auto &body_request) {
			*data = body_request.buffer_in;
			*size = body_request.buffer_in_len;
		});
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
		auto &self = *Convert(request)->GetMutable().request;
		const auto has_body = VisitBodyRequest(self, [&](auto &body_request) {
			body_request.buffer_in = static_cast<duckdb::const_data_ptr_t>(data);
			body_request.buffer_in_len = size;
			body_request.request_body_length = size;
		});
		if (!has_body) {
			throw duckdb::InvalidInputException("Only PUT, POST and PATCH requests can have a body");
		}
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_request_set_automatic_retries(duckdb_v2_http_request_handle request,
                                                             bool automatic_retries, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	return WithErrorHandler(err,
	                        [&]() { Convert(request)->GetMutable().request->automatic_retries = automatic_retries; });
}

DUCKDB_V2_ERROR duckdb_v2_http_request_get_follow_redirects(duckdb_v2_http_request_handle request,
                                                            bool *follow_redirects, duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	DUCKDB_CHECK_ARG(follow_redirects);
	return WithErrorHandler(err, [&]() { *follow_redirects = Convert(request)->Get().params.follow_location; });
}

DUCKDB_V2_ERROR duckdb_v2_http_request_set_on_headers(duckdb_v2_http_request_handle request,
                                                      duckdb_v2_http_on_headers_fn callback, void *user_data,
                                                      duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	return WithErrorHandler(err, [&]() {
		auto &self = Convert(request)->GetMutable();
		if (!callback) {
			self.request->response_headers_handler = nullptr;
			return;
		}
		self.request->response_headers_handler = [&self, callback, user_data](const duckdb::HTTPResponse &response) {
			CV2HTTPResponse view(response);
			DUCKDB_V2_HTTP_RESPONSE_ACTION action;
			InvokeWithErrorSlot([&](duckdb_v2_error_info_handle *slot) {
				action = callback(Convert(&view), user_data, slot);
				self.callback_error = Convert(*slot)->code;
			});
			return Convert(action);
		};
	});
}

DUCKDB_V2_ERROR duckdb_v2_http_request_set_on_content(duckdb_v2_http_request_handle request,
                                                      duckdb_v2_http_on_content_fn callback, void *user_data,
                                                      duckdb_v2_error_info_handle *err) {
	DUCKDB_CHECK_ARG(request);
	return WithErrorHandler(err, [&]() {
		auto &self = Convert(request)->GetMutable();
		if (!callback) {
			self.request->response_content_handler = nullptr;
			return;
		}
		self.request->response_content_handler = [&self, callback, user_data](duckdb::const_data_ptr_t data,
		                                                                      idx_t size) {
			DUCKDB_V2_HTTP_RESPONSE_ACTION action;
			InvokeWithErrorSlot([&](duckdb_v2_error_info_handle *slot) {
				action = callback(data, size, user_data, slot);
				self.callback_error = Convert(*slot)->code;
			});
			return Convert(action);
		};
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
		auto &self = Convert(request)->GetMutable();
		CV2HTTPRequestSendGuard guard(self);
		const auto budget = self.budget.lock();
		CV2HTTPBudgetUseGuard budget_guard(budget.get());
		self.request->retry_budget = budget ? &budget->budget : nullptr;
		self.callback_error = DUCKDB_V2_ERROR_NONE;
		try {
			auto result = duckdb::make_uniq<CV2HTTPResponse>(SendRequest(self));
			*response = Convert(result.release());
		} catch (...) {
			callback_error = self.callback_error;
			throw;
		}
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
		if (!Convert(*request)->CanDestroy()) {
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
