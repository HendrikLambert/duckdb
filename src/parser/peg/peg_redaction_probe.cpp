#include "duckdb/parser/peg/peg_redaction_probe.hpp"

#include "duckdb/common/string_util.hpp"
#include "duckdb/parser/peg/parsed_grammar.hpp"
#include "duckdb/parser/peg/transformer/parse_result.hpp"

#include <algorithm>

namespace duckdb {
namespace {

// This is the structural part of the walk. Rules that collapsed need not be reconstructed.
template <class FUNC>
bool VisitMatchChildren(const ParseResult &node, FUNC &&visit) {
	switch (node.type) {
	case ParseResultType::LIST:
		for (auto &child : node.Cast<ListParseResult>().GetChildren()) {
			visit(child.get());
		}
		break;
	case ParseResultType::REPEAT:
		for (auto &child : node.Cast<RepeatParseResult>().GetChildren()) {
			visit(child.get());
		}
		break;
	case ParseResultType::OPTIONAL: {
		auto child = node.Cast<OptionalParseResult>().GetOptionalResult();
		if (child) {
			visit(*child);
		}
		break;
	}
	case ParseResultType::CHOICE:
		visit(node.Cast<ChoiceParseResult>().GetResult());
		break;
	default:
		return false;
	}
	return true;
}

PEGRuleId ProbeRule(const ParseResult &node) {
	return node.rule ? node.rule->rule_id : PEGRuleId::INVALID;
}

using ProbeNodes = vector<reference<const ParseResult>>;

// Expose the immediate fields in source order. Named operands are boundaries, even if they contain another list.
void ProbeFields(const ParseResult &owner, ProbeNodes &fields, ProbeNodes &pending) {
	fields.clear();
	auto push = [&](const ParseResult &child) {
		pending.emplace_back(child);
	};
	VisitMatchChildren(owner, push);
	while (!pending.empty()) {
		auto &node = pending.back().get();
		pending.pop_back();
		auto rule = ProbeRule(node);
		if ((!node.rule || rule == PEGRuleId::List || rule == PEGRuleId::Parens) && VisitMatchChildren(node, push)) {
			continue;
		}
		// The built-in List and Parens macros leave these delimiter tokens unnamed.
		if (!node.rule && node.type == ParseResultType::KEYWORD) {
			auto &token = node.Cast<KeywordParseResult>().keyword;
			if (token == "," || token == "(" || token == ")") {
				continue;
			}
		}
		fields.emplace_back(node);
	}
	std::reverse(fields.begin(), fields.end());
}

// Callers rely on the enclosing expression field's position, not the collapsed node's identity.
bool IsExpressionField(const ParseResult &node) {
	return ProbeRule(node) == PEGRuleId::Expression || (node.rule && node.collapsed);
}

bool IsFunctionNameToken(const ParseResult &node) {
	auto rule = ProbeRule(node);
	return rule == PEGRuleId::FunctionName || rule == PEGRuleId::ReservedFunctionName ||
	       rule == PEGRuleId::TableFunctionName || rule == PEGRuleId::ReservedTableFunctionName;
}

optional_ptr<const string> ProbeName(optional_ptr<const ParseResult> node, bool function_name = false) {
	while (node) {
		if (node->type == ParseResultType::CHOICE) {
			node = node->Cast<ChoiceParseResult>().GetResult();
		} else if (node->type == ParseResultType::LIST) {
			auto children = node->Cast<ListParseResult>().GetChildren();
			node = nullptr;
			for (auto &child : children) {
				// Select the function token itself, not a catalog or schema identifier.
				if (children.size() == 1 || (function_name && IsFunctionNameToken(child))) {
					if (node) {
						return nullptr;
					}
					node = child.get();
				}
			}
		} else if ((!function_name || IsFunctionNameToken(*node)) && node->type == ParseResultType::IDENTIFIER) {
			return node->Cast<IdentifierParseResult>().identifier.GetIdentifierName();
		} else if (!function_name && node->type == ParseResultType::KEYWORD) {
			return node->Cast<KeywordParseResult>().keyword;
		} else {
			return nullptr;
		}
	}
	return nullptr;
}

enum class ProbeScope : uint8_t { NONE, ATTACH, COPY, SECRET, PARQUET_ARGUMENT, PARQUET_POSITIONAL, PRAGMA_KEY };
struct ProbeFrame {
	reference<const ParseResult> node;
	ProbeScope scope;
};

bool IsParquetScanName(const string &name) {
	return StringUtil::CIEquals(name, "read_parquet") || StringUtil::CIEquals(name, "parquet_scan");
}

// CALL and FROM share the same name and argument fields. The enclosing statement isn't the role.
PEGRuleId ParquetArgumentField(const ProbeNodes &fields, ProbeScope &scope, bool &uncertain) {
	idx_t names = 0;
	idx_t argument_lists = 0;
	auto arguments = PEGRuleId::INVALID;
	for (auto &field : fields) {
		auto id = ProbeRule(field);
		if (id == PEGRuleId::TableFunctionArguments || id == PEGRuleId::FunctionExpressionArguments) {
			argument_lists++;
		}
		if (id != PEGRuleId::QualifiedTableFunction && id != PEGRuleId::FunctionIdentifier) {
			continue;
		}
		names++;
		// A nested call doesn't inherit the enclosing argument's role.
		scope = ProbeScope::NONE;
		auto name = ProbeName(field.get(), true);
		if (!name) {
			uncertain = true;
		} else if (IsParquetScanName(*name)) {
			arguments = id == PEGRuleId::QualifiedTableFunction ? PEGRuleId::TableFunctionArguments
			                                                    : PEGRuleId::FunctionExpressionArguments;
		}
	}
	if (arguments != PEGRuleId::INVALID && (names != 1 || argument_lists != 1)) {
		uncertain = true;
	}
	return arguments;
}

} // namespace

void PEGRedactionCollector::Collect(const ParseResult &root, idx_t statement_start, idx_t statement_end) {
	vector<ProbeFrame> pending {{root, ProbeScope::NONE}};
	auto mask = [&](optional_ptr<const ParseResult> operand) {
		auto loc = operand ? operand->GetLocation() : QueryLocation();
		if (!loc.IsValid() || !loc.length || loc.offset < statement_start || loc.offset > statement_end ||
		    loc.length > statement_end - loc.offset) {
			uncertain = true;
			return;
		}
		ranges.push_back(loc);
	};
	ProbeNodes fields, scratch;
	while (!pending.empty() && !uncertain) {
		auto frame = pending.back();
		pending.pop_back();
		auto &node = frame.node.get();
		auto rule = ProbeRule(node);
		ProbeFields(node, fields, scratch);
		auto find = [&](PEGRuleId id) {
			optional_ptr<const ParseResult> result;
			for (auto &field : fields) {
				if (ProbeRule(field) == id || (id == PEGRuleId::Expression && IsExpressionField(field))) {
					if (result) {
						uncertain = true;
					}
					result = field.get();
				}
			}
			return result;
		};
		auto scope = frame.scope;
		optional_ptr<const ParseResult> scoped_child;
		auto child_scope = ProbeScope::NONE;
		auto route = [&](PEGRuleId id, ProbeScope next, bool required = true) {
			if (child_scope != ProbeScope::NONE) {
				uncertain = true;
			}
			scoped_child = find(id);
			child_scope = next;
			if (required && !scoped_child) {
				uncertain = true;
			}
		};

		if (rule == PEGRuleId::AttachStatement) {
			// AttachOptions also occurs in other statements. Select this statement's option field only.
			route(PEGRuleId::AttachOptions, ProbeScope::ATTACH, false);
		} else if (rule == PEGRuleId::CreateSecretStmt) {
			// Deliberately mask every option value, independent of the secret provider.
			route(PEGRuleId::GenericCopyOptionList, ProbeScope::SECRET);
		} else if (rule == PEGRuleId::CopyGenericOptionList) {
			scope = ProbeScope::COPY;
		} else if (rule == PEGRuleId::ExportOptions) {
			if (fields.size() != 1) {
				uncertain = true;
			} else if (!find(PEGRuleId::SpecializedOptionList)) {
				route(PEGRuleId::GenericCopyOptionList, ProbeScope::COPY);
			}
		} else if (rule == PEGRuleId::MethodExpression) {
			auto name = ProbeName(find(PEGRuleId::ColLabel));
			if (!name || IsParquetScanName(*name)) {
				uncertain = true;
			}
		} else if (rule == PEGRuleId::PragmaFunction) {
			auto name = ProbeName(find(PEGRuleId::PragmaName));
			if (!name) {
				uncertain = true;
			} else if (StringUtil::CIEquals(*name, "add_parquet_key")) {
				route(PEGRuleId::PragmaParameters, ProbeScope::PRAGMA_KEY);
			}
		}

		if (scope == ProbeScope::ATTACH || scope == ProbeScope::COPY || scope == ProbeScope::SECRET) {
			if (rule == PEGRuleId::GenericCopyOption) {
				auto name = ProbeName(find(PEGRuleId::CopyOptionName));
				if (!name) {
					uncertain = true;
				} else if (scope == ProbeScope::SECRET ||
				           StringUtil::CIEquals(*name,
				                                scope == ProbeScope::ATTACH ? "encryption_key" : "encryption_config")) {
					mask(fields.size() == 2 ? find(PEGRuleId::GenericCopyOptionValue) : nullptr);
				}
				scope = ProbeScope::NONE;
			} else if (scope == ProbeScope::COPY &&
			           (rule == PEGRuleId::OrderByCopyOption || rule == PEGRuleId::PartitionedByCopyOption)) {
				scope = ProbeScope::NONE;
			} else if (fields.empty() ||
			           (rule != PEGRuleId::AttachOptions && rule != PEGRuleId::GenericCopyOptionList &&
			            rule != PEGRuleId::CopyGenericOptionList && rule != PEGRuleId::CopyGenericOption)) {
				uncertain = true;
			}
		} else if (scope == ProbeScope::PRAGMA_KEY) {
			// Only the two-expression call has a positional key operand.
			if (fields.size() != 2 || !IsExpressionField(fields[0]) || !IsExpressionField(fields[1])) {
				uncertain = true;
			} else {
				mask(fields[1].get());
			}
			scope = ProbeScope::NONE;
		} else if (scope == ProbeScope::PARQUET_ARGUMENT) {
			switch (rule) {
			case PEGRuleId::FunctionExpressionArgumentList:
				// ORDER BY and null treatment are siblings of the argument list.
				route(PEGRuleId::FunctionArgumentList, scope);
				for (auto &field : fields) {
					auto id = ProbeRule(field);
					if (scoped_child != &field.get() && id != PEGRuleId::DistinctOrAll &&
					    id != PEGRuleId::OrderByClause && id != PEGRuleId::IgnoreOrRespectNulls) {
						uncertain = true;
					}
				}
				scope = ProbeScope::NONE;
				break;
			case PEGRuleId::TableFunctionArguments:
			case PEGRuleId::FunctionArgumentList:
				if (fields.empty() || !std::all_of(fields.begin(), fields.end(), [](const ParseResult &field) {
					    return ProbeRule(field) == PEGRuleId::FunctionArgument;
				    })) {
					uncertain = true;
				}
				break;
			case PEGRuleId::FunctionExpressionArguments:
			case PEGRuleId::FunctionArgument:
				if (fields.size() != 1) {
					uncertain = true;
				}
				break;
			case PEGRuleId::NamedFunctionArgument: {
				auto name = ProbeName(find(PEGRuleId::TypeFuncName));
				auto operand = find(PEGRuleId::Expression);
				if (!name || !operand || fields.size() != 3 || !find(PEGRuleId::NamedParameterAssignment)) {
					uncertain = true;
				} else if (StringUtil::CIEquals(*name, "encryption_config")) {
					mask(operand);
				}
				scope = ProbeScope::NONE;
				break;
			}
			case PEGRuleId::PositionalFunctionArgument:
				scope = ProbeScope::PARQUET_POSITIONAL;
				if (fields.size() != 1 || !IsExpressionField(fields[0])) {
					uncertain = true;
				}
				break;
			default:
				uncertain = true;
				break;
			}
		} else if (scope == ProbeScope::PARQUET_POSITIONAL && rule == PEGRuleId::ComparisonExpressionTail) {
			// Binding can interpret a positional equality as a named argument. Don't guess its operand here.
			uncertain = true;
		}

		auto arguments = ParquetArgumentField(fields, scope, uncertain);
		if (arguments != PEGRuleId::INVALID) {
			route(arguments, ProbeScope::PARQUET_ARGUMENT);
		}
		for (auto &field : fields) {
			pending.push_back({field, scoped_child == &field.get() ? child_scope : scope});
		}
	}
}

PEGRedactionResult PEGRedactionCollector::Fallback(PEGRedactionStatus status) {
	return {status, "[REDACTED]", {}};
}

PEGRedactionResult PEGRedactionCollector::Mask(const string &original) {
	if (uncertain) {
		return Fallback(PEGRedactionStatus::UNCERTAIN_RANGE);
	}
	std::sort(ranges.begin(), ranges.end(), [](const QueryLocation &a, const QueryLocation &b) {
		return a.offset < b.offset || (a.offset == b.offset && a.length > b.length);
	});
	PEGRedactionResult result {PEGRedactionStatus::LIMITED_POLICY, {}, {}};
	for (auto loc : ranges) {
		if (loc.offset > original.size() || loc.length > original.size() - loc.offset) {
			return Fallback(PEGRedactionStatus::UNCERTAIN_RANGE);
		}
		if (!result.ranges.empty() && loc.offset < result.ranges.back().End()) {
			result.ranges.back() = result.ranges.back().Merge(loc);
		} else {
			result.ranges.push_back(loc);
		}
	}
	idx_t pos = 0;
	for (auto loc : result.ranges) {
		result.masked.append(original, pos, loc.offset - pos);
		result.masked += "[REDACTED]";
		pos = loc.End();
	}
	result.masked.append(original, pos, string::npos);
	return result;
}

} // namespace duckdb
