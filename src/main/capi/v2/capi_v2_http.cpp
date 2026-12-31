#include "duckdb/main/capi_v2/capi_v2_internal.hpp"

#include "duckdb/main/http/http_transport_manager.hpp"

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

static auto Convert(duckdb_v2_http_headers_handle headers) -> CV2HTTPHeaders * {
	return reinterpret_cast<CV2HTTPHeaders *>(headers);
}

static auto Convert(CV2HTTPHeaders *headers) -> duckdb_v2_http_headers_handle {
	return reinterpret_cast<duckdb_v2_http_headers_handle>(headers);
}

} // namespace duckdb::capiv2

using namespace duckdb::capiv2;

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
