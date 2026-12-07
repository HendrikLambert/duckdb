`generate_serialization.py` and `generate_util.py` read the schema files directly in this directory, `extension/parquet/include` and `extension/json/include`. They skip enum files (`*_enums.json`) and do not scan subdirectories. The utility generator currently emits methods only for the `ParsedExpression` family.

To regenerate serialization code from the repository root:

```bash
python3 scripts/generate_serialization.py
```

A record normally describes a C++ class. A record marked `serialization_only: true` describes a compatibility case on the wire with no independent C++ class, such as `InvalidTypeInfo`. Serialization keeps its switch case, but the utility generator omits the record.

The ordered `members` array keeps each field's name, type, options and wire ID (if serialized) together. A member marked `serialization_only: true` describes a wire field, not a separate runtime member. Serialization still uses it, but `generate_util.py` skips it. For example, `TypeExpression` writes `catalog`, `schema` and `type_name` from `qualified_name` and passes them to `SetQualifiedName` on read. Its runtime members are `qualified_name` and `children`.

`constructor` and `methods` describe how to rebuild an object from wire fields. Their arguments can include `serialization_only` fields omitted from the utility view, so these lists are not declarations of the runtime API.

Conversely, a member marked `serialize_skip: true` exists in C++ but not on the wire. It remains available to the utility generator. The serializer ignores it, including when collecting `constructor_method` arguments. It needs no wire ID, and an existing ID on such a member is ignored.

On a class such as `PivotValueElement`, `serialize_skip: true` excludes the whole record from serialization. The utility view keeps the class and its members. No member needs a wire ID or its own `serialize_skip` flag.

The runtime description is partial: not all wire projections are distinguished from C++ fields, and `base` can describe wire inheritance rather than the immediate C++ base. `SelectStatement` is a standalone wire record that lists the inherited `named_param_map`. The `CreateMacroInfo` record names `CreateInfo` rather than its immediate base, `CreateFunctionInfo`.

`serialization_only` and `serialize_skip` are boolean flags. They cannot both be true on a class or member, or when one is set on a class and the other on one of its members.
