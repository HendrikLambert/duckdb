#pragma once

#include "duckdb/common/query_location.hpp"
#include "duckdb/common/string.hpp"
#include "duckdb/common/types/value.hpp"
#include "duckdb/parser/parsed_expression.hpp"
#include "duckdb/parser/expression/constant_expression.hpp"

#include "duckdb/common/identifier.hpp"
namespace duckdb {

struct GenericCopyOption {
	Identifier name;
	vector<Value> children; // Default value
	unique_ptr<ParsedExpression> expression = nullptr;
	//! Source range of the whole option operand, invalid when absent or unknown
	QueryLocation value_location;

	GenericCopyOption() {

	};

	GenericCopyOption(const string &name_p, const Value &value) : name(name_p) {
		children.push_back(value);
	}

	GenericCopyOption(const GenericCopyOption &other)
	    : name(other.name), children(other.children), expression(other.expression ? other.expression->Copy() : nullptr),
	      value_location(other.value_location) {
	}

	GenericCopyOption &operator=(const GenericCopyOption &other) {
		if (this == &other) {
			return *this;
		}

		name = other.name;
		children = other.children;
		expression = other.expression ? other.expression->Copy() : nullptr;
		value_location = other.value_location;

		return *this;
	}
	GenericCopyOption(GenericCopyOption &&other) noexcept = default;
	GenericCopyOption &operator=(GenericCopyOption &&other) noexcept = default;

	unique_ptr<ParsedExpression> GetFirstChildOrExpression() const {
		if (!children.empty()) {
			return ConstantExpression::FromValue(children[0]);
		}
		if (!expression) {
			throw InvalidInputException("No expression in GenericCopyOption");
		}
		return expression->Copy();
	}
};

} // namespace duckdb
