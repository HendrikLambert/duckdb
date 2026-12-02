//===----------------------------------------------------------------------===//
//                         DuckDB
//
// duckdb/common/uri.hpp
//
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb/common/string.hpp"
#include "duckdb/common/typedefs.hpp"

namespace duckdb {

enum class URIRedactionFlags : uint8_t {
	NONE = 0,
	SCHEME = 1 << 0,
	USER_INFO = 1 << 1,
	HOST = 1 << 2,
	PORT = 1 << 3,
	PATH = 1 << 4,
	QUERY = 1 << 5,
	FRAGMENT = 1 << 6,
	DEFAULT = USER_INFO | QUERY | FRAGMENT,
	ALL = SCHEME | USER_INFO | HOST | PORT | PATH | QUERY | FRAGMENT
};

constexpr URIRedactionFlags operator|(URIRedactionFlags a, URIRedactionFlags b) {
	return static_cast<URIRedactionFlags>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}

//! A URI or relative reference. Preserves the original text.
class URI {
public:
	static URI Parse(const string &uri_str);

	//! The original text, with no normalization or implicit scheme or path.
	const string &ToString() const {
		return uri_str;
	}

	bool HasScheme() const {
		return scheme.IsPresent();
	}
	bool HasAuthority() const {
		return authority.IsPresent();
	}
	bool HasUserInfo() const {
		return user_info.IsPresent();
	}
	bool HasPort() const {
		return port.IsPresent();
	}
	bool HasQuery() const {
		return query.IsPresent();
	}
	bool HasFragment() const {
		return fragment.IsPresent();
	}

	//! Components exclude their delimiters. Absent components return an empty string.
	string GetScheme() const {
		return GetComponent(scheme);
	}
	string GetAuthority() const {
		return GetComponent(authority);
	}
	//! Scheme and authority, with delimiters intact.
	string GetSchemeAndAuthority() const {
		return uri_str.substr(0, path.offset);
	}
	string GetUserInfo() const {
		return GetComponent(user_info);
	}
	//! IP literals retain their brackets.
	string GetHost() const {
		return GetComponent(host);
	}
	//! Port text is preserved, without numeric conversion or range validation.
	string GetPort() const {
		return GetComponent(port);
	}
	//! Parse a decimal port in [0, 65535], allowing leading zeros. Leaves output unchanged on failure.
	bool TryGetPortNumber(idx_t &port_out) const;
	string GetPath() const {
		return GetComponent(path);
	}
	//! Path, query and fragment, with delimiters intact.
	string GetPathAndSuffix() const {
		return uri_str.substr(path.offset);
	}
	string GetQuery() const {
		return GetComponent(query);
	}
	string GetFragment() const {
		return GetComponent(fragment);
	}

	//! Replace selected components with "redacted", defaulting to userinfo, query and fragment.
	//! Paths keep their leading slash. Empty paths stay empty.
	URI Redacted(URIRedactionFlags flags = URIRedactionFlags::DEFAULT) const;

private:
	struct Component {
		Component() = default;
		Component(idx_t offset, idx_t length) : offset(offset), length(length) {
		}

		bool IsPresent() const {
			return offset != string::npos;
		}

		//! An absent component has no offset, a present component may have zero length.
		idx_t offset = string::npos;
		idx_t length = 0;
	};

private:
	explicit URI(string uri_str);
	void ParseAuthority();
	string GetComponent(const Component &component) const;

private:
	string uri_str;
	Component scheme;
	Component authority;
	Component user_info;
	Component host;
	Component port;
	Component path;
	Component query;
	Component fragment;
};

} // namespace duckdb
