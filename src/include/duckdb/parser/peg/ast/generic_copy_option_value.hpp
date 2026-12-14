#pragma once

#include "duckdb/common/query_location.hpp"
#include "duckdb/common/vector.hpp"
#include "duckdb/parser/parsed_expression.hpp"
#include "duckdb/parser/result_modifier.hpp"

namespace duckdb {

struct GenericCopyOptionValue {
	bool has_value = false;
	bool is_order_list = false;
	vector<OrderByNode> order_list;
	unique_ptr<ParsedExpression> expression;
	//! Source range of the whole option operand, including any enclosing parentheses
	QueryLocation value_location;
};

} // namespace duckdb
