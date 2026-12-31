#include "duckdb/main/capi_v2/capi_v2_internal.hpp"

#include "duckdb/common/file_lookup_info.hpp"
#include "duckdb/main/http/http_auth_provider.hpp"
#include "duckdb/main/http/http_transport_manager.hpp"
#include "duckdb/main/secret/secret.hpp"

#include <iterator>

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
		unique_ptr<HTTPTransportManager::Session> result;
		context.WithContext([&](ClientContext &client) {
			result = make_uniq<HTTPTransportManager::Session>(
			    CreateHTTPSession(client, string(Convert(path, path_length)), Convert(options)));
		});
		if (options) {
			auto &params = result->Parameters();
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
	return WithErrorHandler(err, [&]() {
		if (provider) {
			throw duckdb::NotImplementedException("HTTP authentication providers are not supported yet");
		}
		Convert(options)->auth_provider = nullptr;
	});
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
	return WithErrorHandler(err, [&]() { Convert(session)->Invalidate(); });
}

DUCKDB_V2_ERROR duckdb_v2_http_session_destroy(duckdb_v2_http_session_handle *session) {
	if (session && *session) {
		delete Convert(*session);
		*session = nullptr;
	}
	return DUCKDB_V2_ERROR_NONE;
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
