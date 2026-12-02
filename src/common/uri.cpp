#include "duckdb/common/uri.hpp"
#include "duckdb/common/assert.hpp"
#include "duckdb/common/operator/cast_operators.hpp"
#include "duckdb/common/string_util.hpp"

#include <utility>

namespace duckdb {

static bool IsURISchemeChar(char c) {
	return StringUtil::CharacterIsAlphaNumeric(c) || c == '+' || c == '-' || c == '.';
}

static bool IsURIScheme(const string &uri_str, idx_t length) {
	// A scheme must start with an ASCII letter (RFC 3986, section 3.1).
	if (length == 0 || !StringUtil::CharacterIsAlpha(uri_str[0])) {
		return false;
	}
	bool valid = true;
	for (idx_t i = 1; i < length; i++) {
		valid &= IsURISchemeChar(uri_str[i]);
	}
	return valid;
}

URI URI::Parse(const string &uri_str) {
	return URI(uri_str);
}

URI::URI(string uri_str_p) : uri_str(std::move(uri_str_p)) {
	idx_t end = uri_str.size();
	auto fragment_start = uri_str.find('#');
	if (fragment_start != string::npos) {
		fragment = Component(fragment_start + 1, end - fragment_start - 1);
		end = fragment_start;
	}
	// A question mark in the fragment does not start a query.
	auto query_start = uri_str.find('?');
	if (query_start < end) {
		query = Component(query_start + 1, end - query_start - 1);
		end = query_start;
	}

	idx_t offset = 0;
	// A scheme can only precede the first path separator, query or fragment.
	auto scheme_end = uri_str.find_first_of(":/");
	if (scheme_end < end && uri_str[scheme_end] == ':' && IsURIScheme(uri_str, scheme_end)) {
		scheme = Component(0, scheme_end);
		offset = scheme_end + 1;
	}
	if (end - offset >= 2 && uri_str[offset] == '/' && uri_str[offset + 1] == '/') {
		auto authority_start = offset + 2;
		auto authority_end = uri_str.find('/', authority_start);
		if (authority_end == string::npos || authority_end > end) {
			authority_end = end;
		}
		authority = Component(authority_start, authority_end - authority_start);
		ParseAuthority();
		offset = authority_end;
	}
	path = Component(offset, end - offset);
}

void URI::ParseAuthority() {
	D_ASSERT(authority.IsPresent());
	auto offset = authority.offset;
	auto end = offset + authority.length;
	// Use the last '@' within the authority so malformed userinfo is redacted in full.
	auto at = uri_str.rfind('@', end - 1);
	if (at != string::npos && at >= offset) {
		user_info = Component(offset, at - offset);
		offset = at + 1;
	}

	auto port_separator = string::npos;
	if (offset < end && uri_str[offset] == '[') {
		// Colons inside an IP literal are not port separators.
		auto bracket = uri_str.find(']', offset + 1);
		if (bracket < end && bracket + 1 < end && uri_str[bracket + 1] == ':') {
			port_separator = bracket + 1;
		}
	} else {
		auto colon = uri_str.find(':', offset);
		if (colon < end && uri_str.find(':', colon + 1) >= end) {
			port_separator = colon;
		}
	}
	if (port_separator != string::npos) {
		host = Component(offset, port_separator - offset);
		port = Component(port_separator + 1, end - port_separator - 1);
	} else {
		host = Component(offset, end - offset);
	}
}

string URI::GetComponent(const Component &component) const {
	if (!component.IsPresent()) {
		return string();
	}
	D_ASSERT(component.offset <= uri_str.size());
	D_ASSERT(component.length <= uri_str.size() - component.offset);
	return uri_str.substr(component.offset, component.length);
}

bool URI::TryGetPortNumber(idx_t &port_out) const {
	auto port_str = GetPort();
	if (port_str.empty()) {
		return false;
	}
	bool valid = true;
	for (auto c : port_str) {
		valid &= StringUtil::CharacterIsDigit(c);
	}
	uint16_t parsed_port;
	// Use non-strict conversion to allow leading zeros (RFC 3986 section 3.2.3, port = *DIGIT).
	if (!valid || !TryCast::Operation<string_t, uint16_t>(port_str, parsed_port, false)) {
		return false;
	}
	port_out = parsed_port;
	return true;
}

URI URI::Redacted(URIRedactionFlags flags) const {
	auto redacted = uri_str;
	const auto mask = static_cast<uint8_t>(flags);
	auto redact_component = [&](const Component &component, URIRedactionFlags flag) {
		if (component.IsPresent() && (mask & static_cast<uint8_t>(flag)) != 0) {
			redacted.replace(component.offset, component.length, "redacted");
		}
	};

	// Replace from right to left so the remaining component offsets stay valid.
	redact_component(fragment, URIRedactionFlags::FRAGMENT);
	redact_component(query, URIRedactionFlags::QUERY);
	if (path.length > 0) {
		auto path_content = path;
		// Keep the leading slash so the path cannot become part of the authority.
		if (uri_str[path.offset] == '/') {
			path_content.offset++;
			path_content.length--;
		}
		redact_component(path_content, URIRedactionFlags::PATH);
	}
	redact_component(port, URIRedactionFlags::PORT);
	redact_component(host, URIRedactionFlags::HOST);
	redact_component(user_info, URIRedactionFlags::USER_INFO);
	redact_component(scheme, URIRedactionFlags::SCHEME);
	return URI(std::move(redacted));
}

} // namespace duckdb
