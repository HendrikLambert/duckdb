#include "test_capi_v2.hpp"

#include "duckdb/common/file_lookup_info.hpp"
#include "duckdb/main/capi_v2/capi_v2_internal.hpp"
#include "duckdb/main/http/http_util.hpp"

namespace test_capi_v2 {
namespace {

struct HTTPSessionFixture : EnvFixture {
	explicit HTTPSessionFixture(bool from_connection = false) : from_connection(from_connection) {
		if (from_connection) {
			return;
		}
		duckdb_v2_pragma_function_handle function = nullptr;
		REQUIRE(duckdb_v2_pragma_function_create(factory, &function, nullptr) == DUCKDB_V2_ERROR_NONE);
		const std::string name = "create_http_session";
		REQUIRE(duckdb_v2_pragma_function_set_name(function, name.data(), name.size(), nullptr) ==
		        DUCKDB_V2_ERROR_NONE);
		duckdb_v2_opaque data = {this, nullptr, nullptr};
		REQUIRE(duckdb_v2_pragma_function_set_user_data(function, &data, nullptr) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(duckdb_v2_pragma_function_set_exec_callback(function, Create, nullptr) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(duckdb_v2_connection_register_pragma_function(conn, function, nullptr) == DUCKDB_V2_ERROR_NONE);
		duckdb_v2_pragma_function_destroy(&function);
	}

	~HTTPSessionFixture() {
		duckdb_v2_http_session_destroy(&session);
		duckdb_v2_error_info_destroy(&error);
	}

	static void Create(duckdb_v2_function_bind_info_handle info, duckdb_v2_context_handle context,
	                   duckdb_v2_error_info_handle *err) {
		void *data = nullptr;
		if (duckdb_v2_function_bind_get_user_data(info, &data, err) != DUCKDB_V2_ERROR_NONE) {
			return;
		}
		auto &self = *static_cast<HTTPSessionFixture *>(data);
		self.code = duckdb_v2_http_session_create_from_context(context, self.path, self.path_length, &self.session,
		                                                       &self.error);
	}

	DUCKDB_V2_ERROR Create(const char *scope, idx_t length) {
		if (from_connection) {
			return duckdb_v2_http_session_create_from_connection(conn, scope, length, &session, &error);
		}
		path = scope;
		path_length = length;
		REQUIRE(RunSql(conn, "PRAGMA create_http_session") == DUCKDB_V2_ERROR_NONE);
		return code;
	}

	duckdb_v2_http_session_handle session = nullptr;
	duckdb_v2_error_info_handle error = nullptr;
	DUCKDB_V2_ERROR code = DUCKDB_V2_ERROR_API;
	const char *path = nullptr;
	idx_t path_length = 0;
	bool from_connection;
};

// Provider registration has no V2 API yet. Observe initialization through the native provider interface.
class SessionTestProvider : public duckdb::HTTPUtil {
public:
	struct Parameters : duckdb::HTTPParams {
		explicit Parameters(SessionTestProvider &provider) : HTTPParams(provider), provider(provider) {
			provider.live_parameters++;
		}
		~Parameters() override {
			provider.live_parameters--;
		}
		SessionTestProvider &provider;
	};

	duckdb::unique_ptr<duckdb::HTTPParams>
	InitializeParameters(duckdb::Context &context, duckdb::optional_ptr<duckdb::FileLookupInfo> info) override {
		auto client = context.TryGetClientContext();
		active_transaction = client && client->transaction.HasActiveTransaction();
		if (fail) {
			throw duckdb::InvalidInputException("session provider initialization failed");
		}
		scope = info ? info->file.path : std::string();
		client_context = context.IsClient();
		auto result = duckdb::make_uniq<Parameters>(*this);
		result->Initialize(context);
		parameters = result.get();
		return std::move(result);
	}

	duckdb::unique_ptr<duckdb::HTTPClient>
	InitializeClientExtended(duckdb::HTTPParams &, const std::string &,
	                         const duckdb::HTTPClientInitializationOptions &) override {
		throw duckdb::InternalException("session creation must not initialize a client");
	}

	std::string scope;
	duckdb::optional_ptr<duckdb::HTTPParams> parameters;
	idx_t live_parameters = 0;
	bool client_context = false;
	bool active_transaction = false;
	bool fail = false;
};

void InstallSessionProvider(HTTPSessionFixture &fx, const duckdb::shared_ptr<SessionTestProvider> &provider) {
	duckdb::capiv2::Convert(fx.instance)->GetDatabase().instance->config.SetHTTPUtil(provider);
}

class RequestTestProvider : public SessionTestProvider {
public:
	duckdb::unique_ptr<duckdb::HTTPParams>
	InitializeParameters(duckdb::Context &context, duckdb::optional_ptr<duckdb::FileLookupInfo> info) override {
		auto result = SessionTestProvider::InitializeParameters(context, info);
		result->retries = 1;
		result->retry_wait_ms = 0;
		return result;
	}

	duckdb::HTTPTransportReusePolicy GetTransportReusePolicy() const override {
		return duckdb::HTTPTransportReusePolicy::CLIENT_FREE;
	}

	duckdb::unique_ptr<duckdb::HTTPResponse> SendRequest(duckdb::BaseRequest &request,
	                                                     duckdb::unique_ptr<duckdb::HTTPClient> &) override {
		attempts++;
		return send(request);
	}

	std::function<duckdb::unique_ptr<duckdb::HTTPResponse>(duckdb::BaseRequest &)> send;
	idx_t attempts = 0;
};

struct HTTPRequestFixture : HTTPSessionFixture {
	explicit HTTPRequestFixture(DUCKDB_V2_HTTP_METHOD method = DUCKDB_V2_HTTP_METHOD_GET)
	    : HTTPSessionFixture(true), provider(duckdb::make_shared_ptr<RequestTestProvider>()) {
		InstallSessionProvider(*this, provider);
		REQUIRE(Create(nullptr, 0) == DUCKDB_V2_ERROR_NONE);
		const std::string url = "http://example.com/resource";
		REQUIRE(duckdb_v2_http_request_create(session, method, url.data(), url.size(), &request, &error) ==
		        DUCKDB_V2_ERROR_NONE);
	}

	~HTTPRequestFixture() {
		duckdb_v2_http_response_destroy(&response);
		duckdb_v2_http_request_destroy(&request);
	}

	std::string Body() {
		const void *data = nullptr;
		idx_t size = 0;
		REQUIRE(duckdb_v2_http_response_get_body(response, &data, &size, &error) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(data != nullptr);
		return std::string(static_cast<const char *>(data), size);
	}

	DUCKDB_V2_HTTP_RETRY_STOP_REASON StopReason() {
		DUCKDB_V2_HTTP_RETRY_STOP_REASON reason;
		REQUIRE(duckdb_v2_http_response_get_retry_stop_reason(response, &reason, &error) == DUCKDB_V2_ERROR_NONE);
		return reason;
	}

	duckdb::shared_ptr<RequestTestProvider> provider;
	duckdb_v2_http_request_handle request = nullptr;
	duckdb_v2_http_response_handle response = nullptr;
};

struct HTTPRequestActivityState {
	explicit HTTPRequestActivityState(HTTPRequestFixture &fx) : fx(fx) {
	}

	void CheckActive(duckdb_v2_http_response_handle response = nullptr) {
		const auto attempts = fx.provider->attempts;
		auto nested = response;
		CHECK(duckdb_v2_http_request_send(fx.request, &nested, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
		CHECK(nested == nullptr);
		CHECK(fx.provider->attempts == attempts);
		duckdb_v2_http_response_destroy(&nested);

		// A rejected nested send must not make the outer request editable.
		CHECK(duckdb_v2_http_headers_set(headers, "X-Test", 6, "bad", 3, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
		CHECK(duckdb_v2_http_headers_append(headers, "X-Test", 6, "bad", 3, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
		CHECK(duckdb_v2_http_headers_remove_all(headers, "X-Test", 6, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
		CHECK(duckdb_v2_http_request_set_body(fx.request, nullptr, 0, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
		CHECK(duckdb_v2_http_request_set_automatic_retries(fx.request, !automatic_retries, nullptr) ==
		      DUCKDB_V2_ERROR_INPUT_INVALID);
		CHECK(duckdb_v2_http_request_set_on_headers(fx.request, nullptr, nullptr, nullptr) ==
		      DUCKDB_V2_ERROR_INPUT_INVALID);
		CHECK(duckdb_v2_http_request_set_on_content(fx.request, nullptr, nullptr, nullptr) ==
		      DUCKDB_V2_ERROR_INPUT_INVALID);
		const auto original = fx.request;
		CHECK(duckdb_v2_http_request_destroy(&fx.request) == DUCKDB_V2_ERROR_INPUT_INVALID);
		CHECK(fx.request == original);

		DUCKDB_V2_HTTP_METHOD method = DUCKDB_V2_HTTP_METHOD_INVALID;
		CHECK(duckdb_v2_http_request_get_method(fx.request, &method, nullptr) == DUCKDB_V2_ERROR_NONE);
		CHECK(method == DUCKDB_V2_HTTP_METHOD_PUT);
		const char *url = nullptr;
		idx_t url_length = 0;
		REQUIRE(duckdb_v2_http_request_get_url(fx.request, &url, &url_length, nullptr) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(url != nullptr);
		CHECK(std::string(url, url_length) == "http://example.com/resource");
		const void *body = nullptr;
		idx_t body_size = 0;
		CHECK(duckdb_v2_http_request_get_body(fx.request, &body, &body_size, nullptr) == DUCKDB_V2_ERROR_NONE);
		CHECK(body == expected_body);
		CHECK(body_size == expected_body_size);

		duckdb_v2_http_headers_handle current = nullptr;
		CHECK(duckdb_v2_http_request_get_headers(fx.request, &current, nullptr) == DUCKDB_V2_ERROR_NONE);
		CHECK(current == headers);
		const char *value = nullptr;
		idx_t size = 0;
		CHECK(duckdb_v2_http_headers_get(current, "X-Test", 6, &value, &size, nullptr) == DUCKDB_V2_ERROR_NONE);
		CHECK(value == borrowed_value);
		CHECK(size == expected_value.size());
		CHECK(std::string(borrowed_value, expected_value.size()) == expected_value);
		idx_t count = 0;
		CHECK(duckdb_v2_http_headers_get_count(current, &count, nullptr) == DUCKDB_V2_ERROR_NONE);
		CHECK(count == 1);
	}

	static DUCKDB_V2_HTTP_RESPONSE_ACTION Headers(duckdb_v2_http_response_handle response, void *data,
	                                              duckdb_v2_error_info_handle *err) {
		auto &self = *static_cast<HTTPRequestActivityState *>(data);
		self.headers_calls++;
		self.CheckActive(response);
		if (self.fail_headers) {
			CHECK(duckdb_v2_error_info_set_code(*err, DUCKDB_V2_ERROR_IO_EOF) == DUCKDB_V2_ERROR_NONE);
			return DUCKDB_V2_HTTP_RESPONSE_ACTION_STOP;
		}
		return DUCKDB_V2_HTTP_RESPONSE_ACTION_CONTINUE;
	}

	static DUCKDB_V2_HTTP_RESPONSE_ACTION Content(const void *, idx_t, void *data, duckdb_v2_error_info_handle *err) {
		auto &self = *static_cast<HTTPRequestActivityState *>(data);
		self.content_calls++;
		self.CheckActive();
		if (self.fail_content) {
			CHECK(duckdb_v2_error_info_set_code(*err, DUCKDB_V2_ERROR_IO_EOF) == DUCKDB_V2_ERROR_NONE);
			return DUCKDB_V2_HTTP_RESPONSE_ACTION_STOP;
		}
		return DUCKDB_V2_HTTP_RESPONSE_ACTION_CONTINUE;
	}

	HTTPRequestFixture &fx;
	duckdb_v2_http_headers_handle headers = nullptr;
	const char *borrowed_value = nullptr;
	std::string expected_value = "first";
	const void *expected_body = nullptr;
	idx_t expected_body_size = 0;
	idx_t headers_calls = 0;
	idx_t content_calls = 0;
	bool fail_headers = false;
	bool fail_content = false;
	bool automatic_retries = true;
};

struct HTTPDeliveryState {
	static DUCKDB_V2_HTTP_RESPONSE_ACTION Headers(duckdb_v2_http_response_handle response, void *data,
	                                              duckdb_v2_error_info_handle *err) {
		auto &self = *static_cast<HTTPDeliveryState *>(data);
		self.headers_calls++;
		self.attempt_chunks = 0;
		self.content.clear();
		DUCKDB_V2_HTTP_RETRY_STOP_REASON reason;
		CHECK(duckdb_v2_http_response_get_retry_stop_reason(response, &reason, nullptr) == DUCKDB_V2_ERROR_NONE);
		CHECK(reason == DUCKDB_V2_HTTP_RETRY_STOP_REASON_NONE);
		const void *body = nullptr;
		idx_t size = 1;
		CHECK(duckdb_v2_http_response_get_body(response, &body, &size, nullptr) == DUCKDB_V2_ERROR_NONE);
		CHECK(body != nullptr);
		CHECK(size == 0);
		duckdb_v2_http_headers_handle headers = nullptr;
		CHECK(duckdb_v2_http_response_get_headers(response, &headers, nullptr) == DUCKDB_V2_ERROR_NONE);
		CHECK(duckdb_v2_http_headers_set(headers, "X-Test", 6, "bad", 3, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
		CHECK(duckdb_v2_http_headers_append(headers, "X-Test", 6, "bad", 3, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
		CHECK(duckdb_v2_http_headers_remove_all(headers, "X-Test", 6, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
		auto borrowed = response;
		CHECK(duckdb_v2_http_response_destroy(&borrowed) == DUCKDB_V2_ERROR_INPUT_INVALID);
		CHECK(borrowed == response);
		if (self.fail_headers) {
			CHECK(duckdb_v2_error_info_set_code(*err, self.error_code) == DUCKDB_V2_ERROR_NONE);
			CHECK(duckdb_v2_error_info_set_text(*err, "headers callback failed", 23) == DUCKDB_V2_ERROR_NONE);
		}
		return self.headers_action;
	}

	static DUCKDB_V2_HTTP_RESPONSE_ACTION Content(const void *data, idx_t size, void *user_data,
	                                              duckdb_v2_error_info_handle *err) {
		auto &self = *static_cast<HTTPDeliveryState *>(user_data);
		self.content_calls++;
		self.attempt_chunks++;
		CHECK(size > 0);
		self.content.append(static_cast<const char *>(data), size);
		if (self.fail_content) {
			CHECK(duckdb_v2_error_info_set_code(*err, self.error_code) == DUCKDB_V2_ERROR_NONE);
			CHECK(duckdb_v2_error_info_set_text(*err, "content callback failed", 23) == DUCKDB_V2_ERROR_NONE);
		}
		return self.stream_first && self.attempt_chunks == 1 ? DUCKDB_V2_HTTP_RESPONSE_ACTION_CONTINUE
		                                                     : self.content_action;
	}

	DUCKDB_V2_ERROR error_code = DUCKDB_V2_ERROR_INPUT_OUT_OF_RANGE;
	DUCKDB_V2_HTTP_RESPONSE_ACTION headers_action = DUCKDB_V2_HTTP_RESPONSE_ACTION_CONTINUE;
	DUCKDB_V2_HTTP_RESPONSE_ACTION content_action = DUCKDB_V2_HTTP_RESPONSE_ACTION_CONTINUE;
	idx_t headers_calls = 0;
	idx_t content_calls = 0;
	idx_t attempt_chunks = 0;
	std::string content;
	bool stream_first = false;
	bool fail_headers = false;
	bool fail_content = false;
};

} // namespace

TEST_CASE("V2 HTTP session: scope, snapshot and lifetime", "[capi_v2][http_session]") {
	HTTPSessionFixture fx(GENERATE(false, true));
	CAPTURE(fx.from_connection);
	auto provider = duckdb::make_shared_ptr<SessionTestProvider>();
	InstallSessionProvider(fx, provider);
	REQUIRE(RunSql(fx.conn, "SET LOCAL http_retry_throttled_wait_ms=123") == DUCKDB_V2_ERROR_NONE);
	std::string expected_scope;
	SECTION("empty scope") {
		REQUIRE(fx.Create(nullptr, 0) == DUCKDB_V2_ERROR_NONE);
	}
	SECTION("explicit-length scope") {
		expected_scope = std::string("s3://bucket/") + '\0' + "key";
		std::string scope = expected_scope + " trailing bytes";
		REQUIRE(fx.Create(scope.data(), expected_scope.size()) == DUCKDB_V2_ERROR_NONE);
		scope.assign(scope.size(), 'x');
	}
	REQUIRE(fx.session != nullptr);
	REQUIRE(provider->scope == expected_scope);
	REQUIRE(provider->client_context);
	REQUIRE(provider->active_transaction);
	REQUIRE(provider->live_parameters == 1);
	REQUIRE(provider->parameters->retry_throttled_wait_ms == 123);
	REQUIRE(RunSql(fx.conn, "SET LOCAL http_retry_throttled_wait_ms=456") == DUCKDB_V2_ERROR_NONE);
	REQUIRE(provider->parameters->retry_throttled_wait_ms == 123);
	REQUIRE(duckdb_v2_connection_destroy(&fx.conn) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(provider->live_parameters == 1);
	REQUIRE(provider->parameters->retry_throttled_wait_ms == 123);
	REQUIRE(duckdb_v2_http_session_destroy(&fx.session) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(fx.session == nullptr);
	REQUIRE(provider->live_parameters == 0);
	REQUIRE(duckdb_v2_http_session_destroy(&fx.session) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_session_destroy(nullptr) == DUCKDB_V2_ERROR_NONE);
}

TEST_CASE("V2 HTTP session: invalid arguments clear the output", "[capi_v2][http_session]") {
	EnvFixture fx;
	auto session = reinterpret_cast<duckdb_v2_http_session_handle>(&fx);
	REQUIRE(duckdb_v2_http_session_create_from_context(nullptr, nullptr, 0, &session, nullptr) ==
	        DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(session == nullptr);
	session = reinterpret_cast<duckdb_v2_http_session_handle>(&fx);
	REQUIRE(duckdb_v2_http_session_create_from_connection(nullptr, nullptr, 0, &session, nullptr) ==
	        DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(session == nullptr);
	REQUIRE(duckdb_v2_http_session_create_from_connection(fx.conn, nullptr, 0, nullptr, nullptr) ==
	        DUCKDB_V2_ERROR_INPUT_INVALID);
	session = reinterpret_cast<duckdb_v2_http_session_handle>(&fx);
	REQUIRE(duckdb_v2_http_session_create_from_connection(fx.conn, nullptr, 1, &session, nullptr) ==
	        DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(session == nullptr);
}

TEST_CASE("V2 HTTP session: provider exception leaves no session", "[capi_v2][http_session]") {
	HTTPSessionFixture fx;
	auto provider = duckdb::make_shared_ptr<SessionTestProvider>();
	provider->fail = true;
	InstallSessionProvider(fx, provider);
	REQUIRE(fx.Create(nullptr, 0) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(fx.session == nullptr);
	REQUIRE(fx.error != nullptr);
	const char *text = nullptr;
	idx_t length = 0;
	REQUIRE(duckdb_v2_error_info_get_text(fx.error, &text, &length) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(std::string(text, length).find("session provider initialization failed") != std::string::npos);
	REQUIRE(provider->live_parameters == 0);
}

TEST_CASE("V2 HTTP session: connection creation preserves transactions", "[capi_v2][http_session]") {
	HTTPSessionFixture fx(true);
	auto provider = duckdb::make_shared_ptr<SessionTestProvider>();
	InstallSessionProvider(fx, provider);
	auto &transaction = duckdb::capiv2::Convert(fx.conn)->context->transaction;
	REQUIRE(transaction.IsAutoCommit());
	REQUIRE_FALSE(transaction.HasActiveTransaction());
	REQUIRE(fx.Create(nullptr, 0) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(provider->active_transaction);
	REQUIRE(transaction.IsAutoCommit());
	REQUIRE_FALSE(transaction.HasActiveTransaction());
	REQUIRE(duckdb_v2_http_session_destroy(&fx.session) == DUCKDB_V2_ERROR_NONE);

	REQUIRE(RunSql(fx.conn, "BEGIN") == DUCKDB_V2_ERROR_NONE);
	auto &original = transaction.ActiveTransaction();
	REQUIRE(fx.Create(nullptr, 0) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(provider->active_transaction);
	REQUIRE(transaction.HasActiveTransaction());
	REQUIRE(&transaction.ActiveTransaction() == &original);
	REQUIRE_FALSE(transaction.IsAutoCommit());
	REQUIRE(RunSql(fx.conn, "ROLLBACK") == DUCKDB_V2_ERROR_NONE);
}

TEST_CASE("V2 HTTP request: methods, body and lifetime", "[capi_v2][http_request]") {
	auto method = GENERATE(DUCKDB_V2_HTTP_METHOD_GET, DUCKDB_V2_HTTP_METHOD_PUT, DUCKDB_V2_HTTP_METHOD_HEAD,
	                       DUCKDB_V2_HTTP_METHOD_DELETE, DUCKDB_V2_HTTP_METHOD_POST, DUCKDB_V2_HTTP_METHOD_OPTIONS,
	                       DUCKDB_V2_HTTP_METHOD_PATCH);
	CAPTURE(method);
	HTTPSessionFixture fx(true);
	auto provider = duckdb::make_shared_ptr<SessionTestProvider>();
	InstallSessionProvider(fx, provider);
	REQUIRE(fx.Create(nullptr, 0) == DUCKDB_V2_ERROR_NONE);
	provider->fail = true;
	REQUIRE(duckdb_v2_connection_destroy(&fx.conn) == DUCKDB_V2_ERROR_NONE);
	duckdb_v2_http_request_handle request = nullptr;
	{
		const std::string url = "https://example.com/path";
		// The URL range has no terminator and is released before the request.
		std::vector<char> url_range(url.begin(), url.end());
		REQUIRE(duckdb_v2_http_request_create(fx.session, method, url_range.data(), url_range.size(), &request,
		                                      &fx.error) == DUCKDB_V2_ERROR_NONE);
	}
	REQUIRE(request != nullptr);
	DUCKDB_V2_HTTP_METHOD actual_method = DUCKDB_V2_HTTP_METHOD_INVALID;
	REQUIRE(duckdb_v2_http_request_get_method(request, &actual_method, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(actual_method == method);
	const char *url = nullptr;
	idx_t url_length = 0;
	REQUIRE(duckdb_v2_http_request_get_url(request, &url, &url_length, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(url != nullptr);
	REQUIRE(std::string(url, url_length) == "https://example.com/path");
	const bool has_body = method == DUCKDB_V2_HTTP_METHOD_PUT || method == DUCKDB_V2_HTTP_METHOD_POST ||
	                      method == DUCKDB_V2_HTTP_METHOD_PATCH;
	const void *data = nullptr;
	idx_t size = 1;
	auto check_empty_body = [&]() {
		REQUIRE(duckdb_v2_http_request_get_body(request, &data, &size, &fx.error) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(data == nullptr);
		REQUIRE(size == 0);
	};
	auto check_body = [&](const void *expected, idx_t expected_size) {
		REQUIRE(duckdb_v2_http_request_get_body(request, &data, &size, &fx.error) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(data == expected);
		REQUIRE(size == expected_size);
		REQUIRE(std::string(static_cast<const char *>(data), size) ==
		        std::string(static_cast<const char *>(expected), expected_size));
	};
	check_empty_body();
	const uint8_t body[] = {'a', 0, 0xff};
	const uint8_t replacement[] = {0, 'b'};
	if (has_body) {
		REQUIRE(duckdb_v2_http_request_set_body(request, body, sizeof(body), &fx.error) == DUCKDB_V2_ERROR_NONE);
		check_body(body, sizeof(body));
		REQUIRE(duckdb_v2_http_request_set_body(request, nullptr, 1, &fx.error) == DUCKDB_V2_ERROR_INPUT_INVALID);
		check_body(body, sizeof(body));
		REQUIRE(duckdb_v2_http_request_set_body(request, replacement, sizeof(replacement), &fx.error) ==
		        DUCKDB_V2_ERROR_NONE);
		check_body(replacement, sizeof(replacement));
		REQUIRE(duckdb_v2_http_request_set_body(request, body, 0, &fx.error) == DUCKDB_V2_ERROR_NONE);
		check_body(body, 0);
		REQUIRE(duckdb_v2_http_request_set_body(request, nullptr, 0, &fx.error) == DUCKDB_V2_ERROR_NONE);
		check_empty_body();
		REQUIRE(duckdb_v2_http_request_set_body(request, body, sizeof(body), &fx.error) == DUCKDB_V2_ERROR_NONE);
		check_body(body, sizeof(body));
	} else {
		REQUIRE(duckdb_v2_http_request_set_body(request, body, sizeof(body), &fx.error) ==
		        DUCKDB_V2_ERROR_INPUT_INVALID);
		check_empty_body();
		REQUIRE(duckdb_v2_http_request_set_body(request, nullptr, 0, &fx.error) == DUCKDB_V2_ERROR_INPUT_INVALID);
		check_empty_body();
	}
	REQUIRE(duckdb_v2_http_request_destroy(&request) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(request == nullptr);
	REQUIRE(duckdb_v2_http_request_destroy(&request) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_request_destroy(nullptr) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(provider->live_parameters == 1);
}

TEST_CASE("V2 HTTP request: invalid arguments clear the output", "[capi_v2][http_request]") {
	HTTPSessionFixture fx(true);
	REQUIRE(fx.Create(nullptr, 0) == DUCKDB_V2_ERROR_NONE);
	const std::string url = "http://example.com";
	REQUIRE(duckdb_v2_http_request_create(nullptr, DUCKDB_V2_HTTP_METHOD_INVALID, nullptr, 1, nullptr, &fx.error) ==
	        DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(fx.error != nullptr);
	auto request = reinterpret_cast<duckdb_v2_http_request_handle>(&fx);
	REQUIRE(duckdb_v2_http_request_create(nullptr, DUCKDB_V2_HTTP_METHOD_GET, url.data(), url.size(), &request,
	                                      nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(request == nullptr);
	request = reinterpret_cast<duckdb_v2_http_request_handle>(&fx);
	REQUIRE(duckdb_v2_http_request_create(fx.session, DUCKDB_V2_HTTP_METHOD_GET, nullptr, 1, &request, &fx.error) ==
	        DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(request == nullptr);
	for (auto method : {DUCKDB_V2_HTTP_METHOD_INVALID, DUCKDB_V2_HTTP_METHOD_MAX_ENUM}) {
		request = reinterpret_cast<duckdb_v2_http_request_handle>(&fx);
		REQUIRE(duckdb_v2_http_request_create(fx.session, method, url.data(), url.size(), &request, &fx.error) ==
		        DUCKDB_V2_ERROR_INPUT_INVALID);
		REQUIRE(request == nullptr);
	}
	REQUIRE(duckdb_v2_http_request_set_body(nullptr, nullptr, 0, &fx.error) == DUCKDB_V2_ERROR_INPUT_INVALID);
}

TEST_CASE("V2 HTTP request: getter arguments and preserved error slot", "[capi_v2][http_request]") {
	HTTPRequestFixture fx;
	DUCKDB_V2_HTTP_METHOD method = DUCKDB_V2_HTTP_METHOD_INVALID;
	const char *url = nullptr;
	idx_t length = 0;
	const void *body = nullptr;
	idx_t size = 0;
	REQUIRE(duckdb_v2_http_request_get_method(nullptr, &method, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_request_get_method(fx.request, nullptr, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_request_get_url(nullptr, &url, &length, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_request_get_url(fx.request, nullptr, &length, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_request_get_url(fx.request, &url, nullptr, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_request_get_body(nullptr, &body, &size, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_request_get_body(fx.request, nullptr, &size, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_request_get_body(fx.request, &body, nullptr, nullptr) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_request_set_automatic_retries(nullptr, false, &fx.error) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(fx.error != nullptr);
	REQUIRE(duckdb_v2_error_info_set_text(fx.error, "previous error", 14) == DUCKDB_V2_ERROR_NONE);
	const auto previous_error = fx.error;
	auto check_error = [&]() {
		REQUIRE(fx.error == previous_error);
		DUCKDB_V2_ERROR code = DUCKDB_V2_ERROR_NONE;
		REQUIRE(duckdb_v2_error_info_get_code(fx.error, &code) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(code == DUCKDB_V2_ERROR_INPUT_INVALID);
		const char *text = nullptr;
		idx_t text_length = 0;
		REQUIRE(duckdb_v2_error_info_get_text(fx.error, &text, &text_length) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(text != nullptr);
		REQUIRE(std::string(text, text_length) == "previous error");
	};
	REQUIRE(duckdb_v2_http_request_get_method(fx.request, &method, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(method == DUCKDB_V2_HTTP_METHOD_GET);
	check_error();
	REQUIRE(duckdb_v2_http_request_get_url(fx.request, &url, &length, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(url != nullptr);
	REQUIRE(std::string(url, length) == "http://example.com/resource");
	check_error();
	REQUIRE(duckdb_v2_http_request_get_body(fx.request, &body, &size, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(body == nullptr);
	REQUIRE(size == 0);
	check_error();
	for (bool enabled : {false, true}) {
		REQUIRE(duckdb_v2_http_request_set_automatic_retries(fx.request, enabled, &fx.error) == DUCKDB_V2_ERROR_NONE);
		check_error();
	}
}

TEST_CASE("V2 HTTP request: borrowed headers", "[capi_v2][http_request]") {
	HTTPSessionFixture fx(true);
	REQUIRE(fx.Create(nullptr, 0) == DUCKDB_V2_ERROR_NONE);
	const std::string url = "https://example.com";
	duckdb_v2_http_request_handle request = nullptr;
	REQUIRE(duckdb_v2_http_request_create(fx.session, DUCKDB_V2_HTTP_METHOD_GET, url.data(), url.size(), &request,
	                                      &fx.error) == DUCKDB_V2_ERROR_NONE);
	duckdb_v2_http_headers_handle headers = nullptr;
	REQUIRE(duckdb_v2_http_request_get_headers(request, &headers, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(headers != nullptr);
	idx_t count = 0;
	REQUIRE(duckdb_v2_http_headers_get_count(headers, &count, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(count == 0);

	// Copy only the supplied ranges, including embedded zero bytes.
	char name[] = {'X', '-', '\0', 'N', '!'};
	char value[] = {'a', '\0', 'b', '!'};
	REQUIRE(duckdb_v2_http_headers_set(headers, name, 4, value, 3, &fx.error) == DUCKDB_V2_ERROR_NONE);
	name[0] = 'x';
	name[3] = 'n';
	value[0] = 'c';
	REQUIRE(duckdb_v2_http_headers_append(headers, name, 4, value, 3, &fx.error) == DUCKDB_V2_ERROR_NONE);
	name[0] = 'Y';
	value[0] = 'z';
	const char lookup[] = {'x', '-', '\0', 'n'};
	REQUIRE(duckdb_v2_http_headers_set(headers, "Empty", 5, nullptr, 0, &fx.error) == DUCKDB_V2_ERROR_NONE);
	const char *text = nullptr;
	idx_t length = 0;
	REQUIRE(duckdb_v2_http_headers_get(headers, lookup, sizeof(lookup), &text, &length, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(text != nullptr);
	REQUIRE(std::string(text, length) == std::string("a\0b", 3));
	REQUIRE(duckdb_v2_http_headers_get(headers, "EMPTY", 5, &text, &length, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(text != nullptr);
	REQUIRE(length == 0);
	REQUIRE(duckdb_v2_http_headers_get(headers, "missing", 7, &text, &length, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(text == nullptr);
	REQUIRE(length == 0);

	REQUIRE(duckdb_v2_http_headers_get_count(headers, &count, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(count == 3);
	std::vector<std::string> repeated_values;
	const char *field_name = nullptr;
	idx_t name_length = 0;
	for (idx_t i = 0; i < count; i++) {
		REQUIRE(duckdb_v2_http_headers_get_at(headers, i, &field_name, &name_length, &text, &length, &fx.error) ==
		        DUCKDB_V2_ERROR_NONE);
		REQUIRE(field_name != nullptr);
		REQUIRE(text != nullptr);
		const auto key = std::string(field_name, name_length);
		if (key == "Empty") {
			REQUIRE(length == 0);
		} else {
			REQUIRE((key == std::string("X-\0N", 4) || key == std::string(lookup, sizeof(lookup))));
			repeated_values.emplace_back(text, length);
		}
	}
	REQUIRE(repeated_values == std::vector<std::string>({std::string("a\0b", 3), std::string("c\0b", 3)}));
	REQUIRE(duckdb_v2_http_headers_get_at(headers, count, &field_name, &name_length, &text, &length, &fx.error) ==
	        DUCKDB_V2_ERROR_INPUT_OUT_OF_RANGE);

	REQUIRE(duckdb_v2_http_headers_set(headers, lookup, sizeof(lookup), nullptr, 1, &fx.error) ==
	        DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_headers_append(headers, nullptr, 1, "bad", 3, &fx.error) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_headers_remove_all(headers, nullptr, 1, &fx.error) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_headers_get(headers, lookup, sizeof(lookup), nullptr, &length, &fx.error) ==
	        DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_headers_get_at(headers, 0, &field_name, nullptr, &text, &length, &fx.error) ==
	        DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_headers_get_count(nullptr, &count, &fx.error) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_headers_get(headers, lookup, sizeof(lookup), &text, &length, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(std::string(text, length) == std::string("a\0b", 3));
	REQUIRE(duckdb_v2_http_headers_get_count(headers, &count, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(count == 3);

	REQUIRE(duckdb_v2_http_headers_set(headers, lookup, sizeof(lookup), "replacement", 11, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_headers_get_count(headers, &count, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(count == 2);
	REQUIRE(duckdb_v2_http_headers_get(headers, lookup, sizeof(lookup), &text, &length, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(std::string(text, length) == "replacement");
	REQUIRE(duckdb_v2_http_headers_append(headers, lookup, sizeof(lookup), "again", 5, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_headers_remove_all(headers, "X-\0N", 4, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_headers_remove_all(headers, "missing", 7, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_headers_get_count(headers, &count, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(count == 1);
	REQUIRE(duckdb_v2_http_headers_get(headers, lookup, sizeof(lookup), &text, &length, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(text == nullptr);
	REQUIRE(length == 0);
	REQUIRE(duckdb_v2_http_request_get_headers(request, nullptr, &fx.error) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_request_get_headers(nullptr, &headers, &fx.error) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(headers == nullptr);
	REQUIRE(duckdb_v2_http_request_destroy(&request) == DUCKDB_V2_ERROR_NONE);
}

TEST_CASE("V2 HTTP send: concrete methods and current body and headers", "[capi_v2][http_request]") {
	const auto method = GENERATE(DUCKDB_V2_HTTP_METHOD_GET, DUCKDB_V2_HTTP_METHOD_PUT, DUCKDB_V2_HTTP_METHOD_HEAD,
	                             DUCKDB_V2_HTTP_METHOD_DELETE, DUCKDB_V2_HTTP_METHOD_POST,
	                             DUCKDB_V2_HTTP_METHOD_OPTIONS, DUCKDB_V2_HTTP_METHOD_PATCH);
	CAPTURE(method);
	HTTPRequestFixture fx(method);
	const bool has_body = method == DUCKDB_V2_HTTP_METHOD_PUT || method == DUCKDB_V2_HTTP_METHOD_POST ||
	                      method == DUCKDB_V2_HTTP_METHOD_PATCH;
	std::string expected_body;
	std::string expected_header = "first";
	fx.provider->send = [&](duckdb::BaseRequest &request) {
		CHECK(request.url == "http://example.com/resource");
		CHECK(request.headers.GetHeaderValue("X-Test") == expected_header);
		CHECK(request.headers.GetHeaderValue("Content-Type") == "text/plain");
		duckdb::const_data_ptr_t body = nullptr;
		idx_t size = 0;
		switch (method) {
		case DUCKDB_V2_HTTP_METHOD_GET:
			CHECK(request.type == duckdb::RequestType::GET_REQUEST);
			break;
		case DUCKDB_V2_HTTP_METHOD_PUT: {
			CHECK(request.type == duckdb::RequestType::PUT_REQUEST);
			auto &put = request.Cast<duckdb::PutRequestInfo>();
			body = put.buffer_in;
			size = put.buffer_in_len;
			CHECK(put.content_type == "text/plain");
			break;
		}
		case DUCKDB_V2_HTTP_METHOD_HEAD:
			CHECK(request.type == duckdb::RequestType::HEAD_REQUEST);
			break;
		case DUCKDB_V2_HTTP_METHOD_DELETE:
			CHECK(request.type == duckdb::RequestType::DELETE_REQUEST);
			break;
		case DUCKDB_V2_HTTP_METHOD_POST: {
			CHECK(request.type == duckdb::RequestType::POST_REQUEST);
			auto &post = request.Cast<duckdb::PostRequestInfo>();
			body = post.buffer_in;
			size = post.buffer_in_len;
			break;
		}
		case DUCKDB_V2_HTTP_METHOD_OPTIONS:
			CHECK(request.type == duckdb::RequestType::OPTIONS_REQUEST);
			break;
		case DUCKDB_V2_HTTP_METHOD_PATCH: {
			CHECK(request.type == duckdb::RequestType::PATCH_REQUEST);
			auto &patch = request.Cast<duckdb::PatchRequestInfo>();
			body = patch.buffer_in;
			size = patch.buffer_in_len;
			CHECK(patch.content_type == "text/plain");
			break;
		}
		default:
			FAIL("Unexpected method");
		}
		const auto received = size ? std::string(reinterpret_cast<const char *>(body), size) : std::string();
		CHECK(received == expected_body);
		CHECK(request.request_body_length == expected_body.size());
		auto response = duckdb::make_uniq<duckdb::HTTPResponse>(duckdb::HTTPStatusCode::OK_200);
		response->headers.Append("X-Test", expected_header);
		response->body = received;
		return response;
	};
	duckdb_v2_http_headers_handle headers = nullptr;
	REQUIRE(duckdb_v2_http_request_get_headers(fx.request, &headers, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_headers_set(headers, "Content-Type", 12, "text/plain", 10, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	for (idx_t send = 0; send < 2; send++) {
		if (send == 1) {
			expected_header = "second";
			if (has_body) {
				expected_body = std::string("a\0b", 3);
				REQUIRE(duckdb_v2_http_request_set_body(fx.request, expected_body.data(), expected_body.size(),
				                                        &fx.error) == DUCKDB_V2_ERROR_NONE);
			}
		}
		REQUIRE(duckdb_v2_http_headers_set(headers, "X-Test", 6, expected_header.data(), expected_header.size(),
		                                   &fx.error) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(duckdb_v2_http_request_send(fx.request, &fx.response, &fx.error) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(fx.Body() == expected_body);
		REQUIRE(fx.StopReason() == DUCKDB_V2_HTTP_RETRY_STOP_REASON_NONE);
		if (send == 0) {
			REQUIRE(duckdb_v2_http_response_destroy(&fx.response) == DUCKDB_V2_ERROR_NONE);
		}
	}
	REQUIRE(fx.provider->attempts == 2);
	duckdb_v2_http_headers_handle response_headers = nullptr;
	REQUIRE(duckdb_v2_http_response_get_headers(fx.response, &response_headers, &fx.error) == DUCKDB_V2_ERROR_NONE);
	const char *borrowed_value = nullptr;
	idx_t borrowed_length = 0;
	REQUIRE(duckdb_v2_http_headers_get(response_headers, "X-Test", 6, &borrowed_value, &borrowed_length, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_request_destroy(&fx.request) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_session_destroy(&fx.session) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(fx.Body() == expected_body);
	REQUIRE(duckdb_v2_http_response_get_headers(fx.response, &headers, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(headers == response_headers);
	REQUIRE(duckdb_v2_http_headers_set(headers, "X-Test", 6, "bad", 3, &fx.error) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_headers_append(headers, "X-Test", 6, "bad", 3, &fx.error) == DUCKDB_V2_ERROR_INPUT_INVALID);
	REQUIRE(duckdb_v2_http_headers_remove_all(headers, "X-Test", 6, &fx.error) == DUCKDB_V2_ERROR_INPUT_INVALID);
	const char *value = nullptr;
	idx_t length = 0;
	REQUIRE(duckdb_v2_http_headers_get(headers, "x-test", 6, &value, &length, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(value == borrowed_value);
	REQUIRE(length == borrowed_length);
	REQUIRE(std::string(value, length) == "second");
}

TEST_CASE("V2 HTTP send: PUT and PATCH without Content-Type", "[capi_v2][http_request]") {
	const auto method = GENERATE(DUCKDB_V2_HTTP_METHOD_PUT, DUCKDB_V2_HTTP_METHOD_PATCH);
	CAPTURE(method);
	HTTPRequestFixture fx(method);
	const std::string body("a\0b", 3);
	REQUIRE(duckdb_v2_http_request_set_body(fx.request, body.data(), body.size(), &fx.error) == DUCKDB_V2_ERROR_NONE);
	fx.provider->send = [&](duckdb::BaseRequest &request) {
		CHECK_FALSE(request.headers.HasHeader("Content-Type"));
		if (method == DUCKDB_V2_HTTP_METHOD_PUT) {
			REQUIRE(request.type == duckdb::RequestType::PUT_REQUEST);
			const auto &put = request.Cast<duckdb::PutRequestInfo>();
			CHECK(put.content_type.empty());
			CHECK(put.buffer_in == duckdb::const_data_ptr_cast(body.data()));
			CHECK(put.buffer_in_len == body.size());
		} else {
			REQUIRE(request.type == duckdb::RequestType::PATCH_REQUEST);
			const auto &patch = request.Cast<duckdb::PatchRequestInfo>();
			CHECK(patch.content_type.empty());
			CHECK(patch.buffer_in == duckdb::const_data_ptr_cast(body.data()));
			CHECK(patch.buffer_in_len == body.size());
		}
		return duckdb::make_uniq<duckdb::HTTPResponse>(duckdb::HTTPStatusCode::OK_200);
	};
	REQUIRE(duckdb_v2_http_request_send(fx.request, &fx.response, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(fx.provider->attempts == 1);
	uint32_t status = 0;
	REQUIRE(duckdb_v2_http_response_get_status(fx.response, &status, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(status == 200);
}

TEST_CASE("V2 HTTP send: returned failures are distinct from API errors", "[capi_v2][http_request]") {
	HTTPRequestFixture fx;
	auto status = duckdb::HTTPStatusCode::NotFound_404;
	duckdb::HTTPRequestError request_error;
	std::string body = "missing";
	bool throws = false;
	bool denied = false;
	idx_t expected_attempts = 1;
	SECTION("completed HTTP failure") {
	}
	SECTION("retry refusal preserves HTTP result") {
		status = duckdb::HTTPStatusCode::InternalServerError_500;
		expected_attempts = 2;
	}
	SECTION("typed request error with empty diagnostic and body") {
		status = duckdb::HTTPStatusCode::OK_200;
		request_error = {duckdb::HTTPRequestErrorType::TRANSPORT, ""};
		body.clear();
		expected_attempts = 2;
	}
	SECTION("error-looking diagnostic is not an exception") {
		request_error = {duckdb::HTTPRequestErrorType::UNKNOWN,
		                 "{\"exception_type\":\"IO\",\"exception_message\":\"returned\"}"};
		expected_attempts = 2;
	}
	SECTION("thrown exception is an API error") {
		throws = true;
	}
	SECTION("access checks precede provider dispatch") {
		REQUIRE(RunSql(fx.conn, "SET enable_external_access=false") == DUCKDB_V2_ERROR_NONE);
		denied = true;
	}
	fx.provider->send = [&](duckdb::BaseRequest &) {
		if (throws) {
			throw duckdb::IOException("provider threw");
		}
		auto response = duckdb::make_uniq<duckdb::HTTPResponse>(status);
		response->request_error = request_error;
		response->body = body;
		return response;
	};
	auto code = duckdb_v2_http_request_send(fx.request, &fx.response, &fx.error);
	if (throws || denied) {
		REQUIRE(code != DUCKDB_V2_ERROR_NONE);
		if (denied) {
			REQUIRE(code == DUCKDB_V2_ERROR_CONFIGURATION_PERMISSION);
		}
		REQUIRE(fx.response == nullptr);
		REQUIRE(fx.provider->attempts == (denied ? 0 : 1));
		return;
	}
	REQUIRE(code == DUCKDB_V2_ERROR_NONE);
	REQUIRE(fx.provider->attempts == expected_attempts);
	REQUIRE(fx.StopReason() == (expected_attempts == 2 ? DUCKDB_V2_HTTP_RETRY_STOP_REASON_RETRY_LIMIT
	                                                   : DUCKDB_V2_HTTP_RETRY_STOP_REASON_NONE));
	REQUIRE(duckdb_v2_http_request_destroy(&fx.request) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_session_destroy(&fx.session) == DUCKDB_V2_ERROR_NONE);
	uint32_t actual_status = 0;
	REQUIRE(duckdb_v2_http_response_get_status(fx.response, &actual_status, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(actual_status == static_cast<uint32_t>(status));
	REQUIRE(fx.Body() == body);
	DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE type;
	REQUIRE(duckdb_v2_http_response_get_request_error_type(fx.response, &type, &fx.error) == DUCKDB_V2_ERROR_NONE);
	const char *message = nullptr;
	idx_t length = 0;
	REQUIRE(duckdb_v2_http_response_get_request_error_message(fx.response, &message, &length, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	if (request_error.GetType() == duckdb::HTTPRequestErrorType::NONE) {
		REQUIRE(type == DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE_NONE);
		REQUIRE(message == nullptr);
		REQUIRE(length == 0);
	} else {
		REQUIRE(type == (request_error.GetType() == duckdb::HTTPRequestErrorType::TRANSPORT
		                     ? DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE_TRANSPORT
		                     : DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE_UNKNOWN));
		REQUIRE(message != nullptr);
		REQUIRE(std::string(message, length) == request_error.GetMessage());
	}
}

TEST_CASE("V2 HTTP send: automatic retries are persistent and method-aware", "[capi_v2][http_request]") {
	const auto method = GENERATE(DUCKDB_V2_HTTP_METHOD_GET, DUCKDB_V2_HTTP_METHOD_POST, DUCKDB_V2_HTTP_METHOD_PATCH);
	CAPTURE(method);
	HTTPRequestFixture fx(method);
	bool enabled = true;
	fx.provider->send = [&](duckdb::BaseRequest &request) {
		CHECK(request.automatic_retries == enabled);
		return duckdb::make_uniq<duckdb::HTTPResponse>(duckdb::HTTPStatusCode::InternalServerError_500);
	};
	for (idx_t send = 0; send < 4; send++) {
		CAPTURE(send);
		if (send == 1 || send == 3) {
			enabled = send == 3;
			REQUIRE(duckdb_v2_http_request_set_automatic_retries(fx.request, enabled, &fx.error) ==
			        DUCKDB_V2_ERROR_NONE);
		}
		const auto attempts_before = fx.provider->attempts;
		REQUIRE(duckdb_v2_http_request_send(fx.request, &fx.response, &fx.error) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(fx.response != nullptr);
		const bool should_retry = enabled && method == DUCKDB_V2_HTTP_METHOD_GET;
		REQUIRE(fx.provider->attempts - attempts_before == (should_retry ? 2 : 1));
		uint32_t status = 0;
		REQUIRE(duckdb_v2_http_response_get_status(fx.response, &status, &fx.error) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(status == 500);
		REQUIRE(fx.StopReason() ==
		        (should_retry ? DUCKDB_V2_HTTP_RETRY_STOP_REASON_RETRY_LIMIT : DUCKDB_V2_HTTP_RETRY_STOP_REASON_NONE));
		REQUIRE(duckdb_v2_http_response_destroy(&fx.response) == DUCKDB_V2_ERROR_NONE);
	}
}

TEST_CASE("V2 HTTP request: editable only outside send", "[capi_v2][http_request]") {
	HTTPRequestFixture fx(DUCKDB_V2_HTTP_METHOD_PUT);
	HTTPRequestActivityState state(fx);
	bool provider_throws = false;
	bool retry = false;
	idx_t expected_attempts = 1;
	SECTION("success without a retry") {
	}
	SECTION("success through a retry") {
		retry = true;
		expected_attempts = 2;
	}
	SECTION("headers callback error") {
		state.fail_headers = true;
	}
	SECTION("content callback error") {
		state.fail_content = true;
	}
	SECTION("provider exception after callbacks") {
		provider_throws = true;
	}
	const std::string body("a\0b", 3);
	const std::string replacement("c\0d", 3);
	duckdb::reference<const std::string> expected_body(body);
	state.expected_body = body.data();
	state.expected_body_size = body.size();
	fx.provider->send = [&](duckdb::BaseRequest &request) {
		const bool retryable_response = !state.automatic_retries || (retry && fx.provider->attempts == 1);
		auto response = duckdb::make_uniq<duckdb::HTTPResponse>(
		    retryable_response ? duckdb::HTTPStatusCode::InternalServerError_500 : duckdb::HTTPStatusCode::OK_200);
		// Bound unexpected recursion if a nested send reaches the provider.
		CHECK(fx.provider->attempts <= expected_attempts);
		if (fx.provider->attempts > expected_attempts) {
			return response;
		}
		CHECK(request.headers.GetHeaderValue("X-Test") == state.expected_value);
		CHECK(request.automatic_retries == state.automatic_retries);
		const auto &put = request.Cast<duckdb::PutRequestInfo>();
		CHECK(put.buffer_in == duckdb::const_data_ptr_cast(expected_body.get().data()));
		CHECK(put.buffer_in_len == expected_body.get().size());
		if (request.OnResponseHeaders(std::move(response))) {
			request.OnResponseContent(duckdb::const_data_ptr_cast("body"), 4);
		}
		CHECK(request.automatic_retries == state.automatic_retries);
		if (provider_throws) {
			throw duckdb::IOException("provider threw after callbacks");
		}
		return request.FinalizeResponse();
	};
	REQUIRE(duckdb_v2_http_request_get_headers(fx.request, &state.headers, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_headers_set(state.headers, "X-Test", 6, state.expected_value.data(),
	                                   state.expected_value.size(), &fx.error) == DUCKDB_V2_ERROR_NONE);
	idx_t size = 0;
	REQUIRE(duckdb_v2_http_headers_get(state.headers, "X-Test", 6, &state.borrowed_value, &size, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_request_set_body(fx.request, body.data(), body.size(), &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_request_set_on_headers(fx.request, HTTPRequestActivityState::Headers, &state, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_request_set_on_content(fx.request, HTTPRequestActivityState::Content, &state, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	const auto code = duckdb_v2_http_request_send(fx.request, &fx.response, &fx.error);
	if (state.fail_headers || state.fail_content) {
		REQUIRE(code == DUCKDB_V2_ERROR_IO_EOF);
		REQUIRE(fx.response == nullptr);
	} else if (provider_throws) {
		REQUIRE(code != DUCKDB_V2_ERROR_NONE);
		REQUIRE(fx.response == nullptr);
	} else {
		REQUIRE(code == DUCKDB_V2_ERROR_NONE);
		REQUIRE(fx.response != nullptr);
	}
	REQUIRE(fx.provider->attempts == expected_attempts);
	REQUIRE(state.headers_calls == expected_attempts);
	const idx_t skipped_content_calls = state.fail_headers ? 1 : 0;
	REQUIRE(state.content_calls == expected_attempts - skipped_content_calls);
	REQUIRE(std::string(state.borrowed_value, size) == "first");
	REQUIRE(duckdb_v2_http_response_destroy(&fx.response) == DUCKDB_V2_ERROR_NONE);

	state.fail_headers = state.fail_content = provider_throws = retry = false;
	state.automatic_retries = false;
	REQUIRE(duckdb_v2_http_request_set_automatic_retries(fx.request, false, &fx.error) == DUCKDB_V2_ERROR_NONE);
	expected_attempts++;
	expected_body = replacement;
	state.expected_body = replacement.data();
	state.expected_body_size = replacement.size();
	state.expected_value = "second";
	REQUIRE(duckdb_v2_http_headers_remove_all(state.headers, "X-Test", 6, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_headers_append(state.headers, "X-Test", 6, "temporary", 9, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_headers_set(state.headers, "X-Test", 6, state.expected_value.data(),
	                                   state.expected_value.size(), &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_headers_get(state.headers, "X-Test", 6, &state.borrowed_value, &size, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_request_set_body(fx.request, replacement.data(), replacement.size(), &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_request_set_on_headers(fx.request, HTTPRequestActivityState::Headers, &state, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_request_set_on_content(fx.request, HTTPRequestActivityState::Content, &state, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_request_send(fx.request, &fx.response, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(fx.provider->attempts == expected_attempts);
	REQUIRE(state.headers_calls == expected_attempts);
	REQUIRE(state.content_calls == expected_attempts - skipped_content_calls);
	REQUIRE(std::string(state.borrowed_value, size) == "second");
	REQUIRE(duckdb_v2_http_request_set_automatic_retries(fx.request, true, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_request_destroy(&fx.request) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(fx.request == nullptr);
}

TEST_CASE("V2 HTTP callbacks: native routing, retained bytes and repeat sends", "[capi_v2][http_request]") {
	HTTPRequestFixture fx;
	HTTPDeliveryState state;
	const std::string tail(70 * 1024, 'x');
	std::string expected_body;
	idx_t expected_content_calls = 2;
	bool retry = false;
	bool request_error = false;
	SECTION("stream") {
	}
	SECTION("buffer from headers") {
		state.headers_action = DUCKDB_V2_HTTP_RESPONSE_ACTION_BUFFER;
		expected_body = "abc" + tail;
		expected_content_calls = 0;
	}
	SECTION("buffer after streaming one chunk") {
		state.stream_first = true;
		state.content_action = DUCKDB_V2_HTTP_RESPONSE_ACTION_BUFFER;
		expected_body = tail;
	}
	SECTION("bounded buffer from content") {
		state.content_action = DUCKDB_V2_HTTP_RESPONSE_ACTION_BUFFER_BOUNDED;
		expected_body = ("abc" + tail).substr(0, 64 * 1024);
		expected_content_calls = 1;
	}
	SECTION("stop at headers retains independent request error") {
		state.headers_action = DUCKDB_V2_HTTP_RESPONSE_ACTION_STOP;
		expected_content_calls = 0;
		request_error = true;
	}
	SECTION("stop at content") {
		state.content_action = DUCKDB_V2_HTTP_RESPONSE_ACTION_STOP;
		expected_content_calls = 1;
	}
	SECTION("bounded buffering does not suppress retries") {
		state.headers_action = DUCKDB_V2_HTTP_RESPONSE_ACTION_BUFFER_BOUNDED;
		expected_body = ("abc" + tail).substr(0, 64 * 1024);
		expected_content_calls = 0;
		retry = true;
	}
	fx.provider->send = [&](duckdb::BaseRequest &request) {
		auto response = duckdb::make_uniq<duckdb::HTTPResponse>(retry ? duckdb::HTTPStatusCode::InternalServerError_500
		                                                              : duckdb::HTTPStatusCode::OK_200);
		response->headers.Append("X-Test", "kept");
		if (request.OnResponseHeaders(std::move(response)) &&
		    request.OnResponseContent(duckdb::const_data_ptr_cast("abc"), 3)) {
			request.OnResponseContent(duckdb::const_data_ptr_cast(tail.data()), tail.size());
		}
		return request.FinalizeResponse(
		    request_error ? duckdb::HTTPRequestError(duckdb::HTTPRequestErrorType::TRANSPORT, "independent failure")
		                  : duckdb::HTTPRequestError());
	};
	REQUIRE(duckdb_v2_http_request_set_on_headers(fx.request, HTTPDeliveryState::Headers, &state, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_request_set_on_content(fx.request, HTTPDeliveryState::Content, &state, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	for (idx_t send = 1; send <= 2; send++) {
		REQUIRE(duckdb_v2_http_request_send(fx.request, &fx.response, &fx.error) == DUCKDB_V2_ERROR_NONE);
		const auto attempts = send * (retry ? 2 : 1);
		REQUIRE(fx.provider->attempts == attempts);
		REQUIRE(state.headers_calls == attempts);
		REQUIRE(state.content_calls == attempts * expected_content_calls);
		REQUIRE(state.content == (expected_content_calls == 2   ? "abc" + tail
		                          : expected_content_calls == 1 ? "abc"
		                                                        : ""));
		REQUIRE(fx.Body() == expected_body);
		duckdb_v2_http_headers_handle headers = nullptr;
		REQUIRE(duckdb_v2_http_response_get_headers(fx.response, &headers, &fx.error) == DUCKDB_V2_ERROR_NONE);
		const char *value = nullptr;
		idx_t length = 0;
		REQUIRE(duckdb_v2_http_headers_get(headers, "X-Test", 6, &value, &length, &fx.error) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(value != nullptr);
		REQUIRE(std::string(value, length) == "kept");
		REQUIRE(fx.StopReason() ==
		        (retry ? DUCKDB_V2_HTTP_RETRY_STOP_REASON_RETRY_LIMIT : DUCKDB_V2_HTTP_RETRY_STOP_REASON_NONE));
		DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE type;
		REQUIRE(duckdb_v2_http_response_get_request_error_type(fx.response, &type, &fx.error) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(type ==
		        (request_error ? DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE_TRANSPORT : DUCKDB_V2_HTTP_REQUEST_ERROR_TYPE_NONE));
		REQUIRE(duckdb_v2_http_response_destroy(&fx.response) == DUCKDB_V2_ERROR_NONE);
	}
	REQUIRE(duckdb_v2_http_request_set_on_headers(fx.request, nullptr, nullptr, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_request_set_on_content(fx.request, nullptr, nullptr, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_request_send(fx.request, &fx.response, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(fx.Body() == "abc" + tail);
	REQUIRE(state.headers_calls == (retry ? 4 : 2));
}

TEST_CASE("V2 HTTP callbacks: error slots precede actions and prevent retries", "[capi_v2][http_request]") {
	HTTPRequestFixture fx;
	HTTPDeliveryState state;
	bool in_content = false;
	bool slot_error = true;
	auto error_slot = &fx.error;
	auto action = DUCKDB_V2_HTTP_RESPONSE_ACTION_MAX_ENUM;
	SECTION("headers error with invalid action") {
	}
	SECTION("content error with invalid action") {
		in_content = true;
	}
	SECTION("invalid action without callback error") {
		slot_error = false;
	}
	SECTION("error with STOP") {
		action = DUCKDB_V2_HTTP_RESPONSE_ACTION_STOP;
	}
	SECTION("headers IO EOF error with STOP") {
		state.error_code = DUCKDB_V2_ERROR_IO_EOF;
		action = DUCKDB_V2_HTTP_RESPONSE_ACTION_STOP;
	}
	SECTION("content API error with invalid action") {
		in_content = true;
		state.error_code = DUCKDB_V2_ERROR_API;
	}
	SECTION("headers API error reuses an existing error slot") {
		state.error_code = DUCKDB_V2_ERROR_API;
		REQUIRE(duckdb_v2_http_request_set_body(nullptr, nullptr, 0, &fx.error) == DUCKDB_V2_ERROR_INPUT_INVALID);
		REQUIRE(fx.error != nullptr);
	}
	SECTION("content IO EOF error with STOP and no caller error slot") {
		in_content = true;
		state.error_code = DUCKDB_V2_ERROR_IO_EOF;
		action = DUCKDB_V2_HTTP_RESPONSE_ACTION_STOP;
		error_slot = nullptr;
	}
	if (in_content) {
		state.fail_content = slot_error;
		state.content_action = action;
	} else {
		state.fail_headers = slot_error;
		state.headers_action = action;
	}
	fx.provider->send = [&](duckdb::BaseRequest &request) {
		if (request.OnResponseHeaders(
		        duckdb::make_uniq<duckdb::HTTPResponse>(duckdb::HTTPStatusCode::InternalServerError_500))) {
			request.OnResponseContent(duckdb::const_data_ptr_cast("body"), 4);
		}
		return request.FinalizeResponse();
	};
	REQUIRE(duckdb_v2_http_request_set_on_headers(fx.request, HTTPDeliveryState::Headers, &state, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	REQUIRE(duckdb_v2_http_request_set_on_content(fx.request, HTTPDeliveryState::Content, &state, &fx.error) ==
	        DUCKDB_V2_ERROR_NONE);
	const auto existing_error = fx.error;
	const auto expected_error = slot_error ? state.error_code : DUCKDB_V2_ERROR_INPUT_INVALID;
	REQUIRE(duckdb_v2_http_request_send(fx.request, &fx.response, error_slot) == expected_error);
	REQUIRE(fx.response == nullptr);
	REQUIRE(fx.provider->attempts == 1);
	REQUIRE(state.headers_calls == 1);
	REQUIRE(state.content_calls == (in_content ? 1 : 0));
	if (existing_error) {
		REQUIRE(fx.error == existing_error);
	}
	if (error_slot) {
		DUCKDB_V2_ERROR code;
		REQUIRE(duckdb_v2_error_info_get_code(fx.error, &code) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(code == expected_error);
		const char *text = nullptr;
		idx_t length = 0;
		REQUIRE(duckdb_v2_error_info_get_text(fx.error, &text, &length) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(std::string(text, length).find(slot_error ? "callback failed" : "Invalid HTTP response action") !=
		        std::string::npos);
	} else {
		REQUIRE(fx.error == nullptr);
	}
	const auto failure_error = fx.error;
	state.fail_headers = state.fail_content = false;
	state.headers_action = DUCKDB_V2_HTTP_RESPONSE_ACTION_STOP;
	REQUIRE(duckdb_v2_http_request_send(fx.request, &fx.response, &fx.error) == DUCKDB_V2_ERROR_NONE);
	REQUIRE(fx.response != nullptr);
	REQUIRE(fx.provider->attempts == 2);
	REQUIRE(fx.Body().empty());
	REQUIRE(fx.error == failure_error);
	if (fx.error) {
		DUCKDB_V2_ERROR code;
		REQUIRE(duckdb_v2_error_info_get_code(fx.error, &code) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(code == expected_error);
	}
}

} // namespace test_capi_v2
