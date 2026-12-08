`generate_serialization.py`, `generate_util.py` and `generate_parsed_ast_visitor.py` read the schema files directly in this directory, `extension/parquet/include` and `extension/json/include`. They skip enum files (`*_enums.json`) and do not scan subdirectories. The utility generator currently emits methods only for the `ParsedExpression` family.

To regenerate serialization code from the repository root:

```bash
python3 scripts/generate_serialization.py
```

A record normally describes a C++ class. A record marked `serialization_only: true` describes a compatibility case on the wire with no independent C++ class, such as `InvalidTypeInfo`. Serialization keeps its switch case, but the utility generator omits the record.

The ordered `members` array keeps each field's name, type, options and wire ID (if serialized) together. A member marked `serialization_only: true` describes a wire field, not a separate runtime member. Serialization still uses it, but `generate_util.py` skips it. For example, `TypeExpression` writes `catalog`, `schema` and `type_name` from `qualified_name` and passes them to `SetQualifiedName` on read. Its runtime members are `qualified_name` and `children`.

`constructor` and `methods` describe how to rebuild an object from wire fields. Their arguments can include `serialization_only` fields omitted from the utility view, so these lists are not declarations of the runtime API.

Conversely, a member marked `serialize_skip: true` exists in C++ but not on the wire. It remains available to the utility generator. The serializer ignores it, including when collecting `constructor_method` arguments. It needs no wire ID, and an existing ID on such a member is ignored.

On a class such as `PivotValueElement`, `serialize_skip: true` excludes the whole record from serialization. The utility view keeps the class and its members. No member needs a wire ID or its own `serialize_skip` flag.

On a class record, `serialization_base` names the parent used for serialization and deserialization. `cpp_base` names the C++ parent for inherited-member traversal. If `cpp_base` is omitted, the structural view uses `serialization_base`. A runtime-only class with a parent uses `cpp_base`. The legacy record key `base` is accepted as an alias for `serialization_base`. If both are present their values must match. Member-level `base` is unchanged.

For example, `SelectStatement` has only `cpp_base: SQLStatement`. It serializes independently, including `named_param_map` as wire field 101, but inherits that member from `SQLStatement` in C++. `CreateMacroInfo` has `serialization_base: CreateInfo` and `cpp_base: CreateFunctionInfo`. The runtime description is still partial: not every C++ parent or wire projection is identified.

The const visitor supports only `ConstantExpression`, `FunctionExpression` and their reachable helpers (`FunctionArgument`, `OrderModifier` and `OrderByNode`). Class names in the structural view it indexes must be unique across the default input directories.

For pointer-shaped members, the visitor currently tests and dereferences the accessor result, so it needs a pointer-like result. The utility generator can use a reference getter for a required child.

`serialization_only` and `serialize_skip` are boolean flags. They cannot both be true on a class or member, or when one is set on a class and the other on one of its members.
