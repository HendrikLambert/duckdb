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
	const uint8_t body[] = {'a', 0, 0xff};
	const uint8_t replacement[] = {0, 'b'};
	if (method == DUCKDB_V2_HTTP_METHOD_PUT || method == DUCKDB_V2_HTTP_METHOD_POST ||
	    method == DUCKDB_V2_HTTP_METHOD_PATCH) {
		REQUIRE(duckdb_v2_http_request_set_body(request, body, sizeof(body), &fx.error) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(duckdb_v2_http_request_set_body(request, nullptr, 1, &fx.error) == DUCKDB_V2_ERROR_INPUT_INVALID);
		REQUIRE(duckdb_v2_http_request_set_body(request, replacement, sizeof(replacement), &fx.error) ==
		        DUCKDB_V2_ERROR_NONE);
		REQUIRE(duckdb_v2_http_request_set_body(request, body, 0, &fx.error) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(duckdb_v2_http_request_set_body(request, nullptr, 0, &fx.error) == DUCKDB_V2_ERROR_NONE);
		REQUIRE(duckdb_v2_http_request_set_body(request, body, sizeof(body), &fx.error) == DUCKDB_V2_ERROR_NONE);
	} else {
		REQUIRE(duckdb_v2_http_request_set_body(request, body, sizeof(body), &fx.error) ==
		        DUCKDB_V2_ERROR_INPUT_INVALID);
		REQUIRE(duckdb_v2_http_request_set_body(request, nullptr, 0, &fx.error) == DUCKDB_V2_ERROR_INPUT_INVALID);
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

} // namespace test_capi_v2
