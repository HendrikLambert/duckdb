import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from scripts import generate_util
from scripts.node_metadata import load_metadata, serialization_record, utility_record

SERIALIZER = REPO_ROOT / 'scripts/generate_serialization.py'


class NodeMetadataTest(unittest.TestCase):
    def serialize(self, *nodes, error=None):
        with tempfile.TemporaryDirectory() as tmp:
            return self.serialize_in(Path(tmp), *nodes, error=error)

    def serialize_in(self, root, *nodes, error=None):
        source = root / 'schemas'
        source.mkdir()
        (source / 'example.json').write_text(json.dumps(nodes))
        run = subprocess.run(
            [sys.executable, SERIALIZER, '--source', 'schemas', '--target', '.'],
            cwd=root,
            capture_output=True,
            text=True,
        )
        if error is not None:
            self.assertNotEqual(run.returncode, 0)
            self.assertIn(error, run.stdout + run.stderr)
            return
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        return (root / 'serialize_example.cpp').read_text()

    def test_utility_selects_family_across_default_inputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name, records in {
                'src/include/duckdb/storage/serialization/base.json': [
                    {'class': 'ParsedExpression', 'class_type': 'expression_class', 'functions': ['Copy']},
                    {'class': 'Unrelated'},
                ],
                'extension/parquet/include/later.json': [{'class': 'LaterExpression', 'base': 'ParsedExpression'}],
                'extension/parquet/include/first.json': [
                    {
                        'class': 'FirstExpression',
                        'serialization_base': 'Unrelated',
                        'cpp_base': 'ParsedExpression',
                        'custom_implementation': True,
                        'members': [{'name': 'serialized_value', 'type': 'bool', 'serialization_only': True}],
                    },
                    {'class': 'SerializationOnlyExpression', 'base': 'ParsedExpression', 'serialization_only': True},
                    {
                        'class': 'DispatchExpression',
                        'base': 'ParsedExpression',
                        'custom_implementation': True,
                        'custom_switch_code': 'break;',
                    },
                ],
                'extension/json/include/second.json': [{'class': 'SecondExpression', 'base': 'ParsedExpression'}],
            }.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(json.dumps(records))
            (root / 'extension/json/include/test_enums.json').write_text('not a class schema')
            (root / 'extension/json/include/second.json.bak').write_text('not a class schema')
            nested = root / 'extension/parquet/include/nested.json'
            nested.mkdir()
            (nested / 'ignored.json').write_text('not a class schema')

            output = root / 'utility.cpp'
            with patch.object(generate_util, 'REPO_ROOT', root), patch.object(generate_util, 'OUTPUT_PATH', output):
                generate_util.main()
            cpp = output.read_text()
            self.assertLess(cpp.index('FirstExpression::Copy()'), cpp.index('LaterExpression::Copy()'))
            self.assertIn('SecondExpression::Copy()', cpp)
            self.assertNotIn('serialized_value', cpp)
            self.assertNotIn('SerializationOnlyExpression', cpp)
            self.assertNotIn('DispatchExpression', cpp)
            self.assertNotIn('Unrelated', cpp)

    def test_serialization_only_field_and_published_name(self):
        node = {
            'class': 'Example',
            'serialization_only': False,
            'serialize_skip': False,
            'members': [
                {
                    'id': 10,
                    'name': 'prefix',
                    'serialize_property': 'Prefix()',
                    'type': 'Identifier',
                    'serialization_only': True,
                },
                {
                    'id': 11,
                    'name': 'original_name',
                    'property': 'label',
                    'type': 'Identifier',
                    'serialization_only': False,
                },
            ],
            'methods': {'SetPrefix': ['prefix']},
            'finalize_deserialization': ['result->Finalize();'],
        }
        cpp = self.serialize(node)
        self.assertEqual(self.serialize({**node, 'serialization_only': True}), cpp)
        self.assertIn('WritePropertyWithDefault<Identifier>(10, "prefix", Prefix());', cpp)
        self.assertIn('WritePropertyWithDefault<Identifier>(11, "original_name", label);', cpp)
        self.assertIn(
            'auto prefix = deserializer.ReadPropertyWithDefault<Identifier>(10, "prefix");\n'
            '\tdeserializer.ReadPropertyWithDefault<Identifier>(11, "original_name", result->label);\n'
            '\tresult->SetPrefix(std::move(prefix));\n'
            '\tresult->Finalize();',
            cpp,
        )

        copy = '\n'.join(generate_util.generate_subclass_copy(utility_record(node)))
        self.assertIn('copy->label = label;', copy)
        self.assertNotIn('prefix', copy)
        self.assertNotIn('original_name', copy)

    def test_legacy_function_call_flag_is_copied_but_not_compared_or_hashed(self):
        groups = load_metadata(utility_record, root=REPO_ROOT)
        nodes = {node['class']: node for group in groups for node in group['records']}
        field = 'is_legacy_function_call'
        for name in ('FunctionExpression', 'WindowExpression'):
            with self.subTest(node=name):
                node = nodes[name]
                copy = generate_util.generate_subclass_copy(node)
                self.assertEqual(copy.count(f'\tcopy->{field} = {field};'), 1)
                self.assertNotIn(field, '\n'.join(generate_util.generate_subclass_equals(node)))
                self.assertNotIn(field, '\n'.join(generate_util.generate_subclass_hash(node)))

                without_flag = {**node, 'members': [m for m in node['members'] if m['name'] != field]}
                self.assertNotIn(field, '\n'.join(generate_util.generate_subclass_copy(without_flag)))

    def test_runtime_members_are_copied_but_not_serialized(self):
        base = {
            'class': 'ParsedExpression',
            'class_type': 'kind',
            'members': [
                {'id': 1, 'name': 'kind', 'type': 'ExpressionClass'},
                {'id': 2, 'name': 'cached', 'type': 'bool', 'serialize_skip': True},
            ],
        }
        leaf = {
            'class': 'ExampleExpression',
            'base': 'ParsedExpression',
            'enum': 'EXAMPLE',
            'constructor_method': 'ExampleExpression::Create',
            'members': [
                {'name': 'bound', 'type': 'bool', 'serialize_skip': True},
                {'id': 3, 'name': 'enabled', 'type': 'bool', 'serialize_skip': False},
                {'name': 'resolved', 'type': 'bool', 'serialize_skip': True},
            ],
        }
        cpp = self.serialize(base, leaf)
        self.assertIn('case ExpressionClass::EXAMPLE:', cpp)
        self.assertIn('WritePropertyWithDefault<bool>(3, "enabled", enabled);', cpp)
        self.assertIn('auto enabled = deserializer.ReadPropertyWithDefault<bool>(3, "enabled");', cpp)
        self.assertIn('ExampleExpression::Create(enabled);', cpp)
        for field in ('cached', 'bound', 'resolved'):
            self.assertNotIn(field, cpp)
        self.assertIn('\tcached = other.cached;', generate_util.generate_base_copy(utility_record(base)))
        copy = generate_util.generate_subclass_copy(utility_record(leaf))
        self.assertIn('\tcopy->bound = bound;', copy)
        self.assertIn('\tcopy->resolved = resolved;', copy)

    def test_runtime_class_is_not_serialized(self):
        base = {
            'class': 'ParsedExpression',
            'class_type': 'kind',
            'members': [{'id': 1, 'name': 'kind', 'type': 'ExpressionClass'}],
        }
        runtime = {
            'class': 'RuntimeExpression',
            'base': 'ParsedExpression',
            'enum': 'RUNTIME',
            'serialize_skip': True,
            'includes': ['runtime.hpp'],
            'members': [
                {'name': 'bound', 'type': 'bool'},
                {'name': 'cached', 'type': 'bool', 'serialize_skip': True},
            ],
        }
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cpp = self.serialize_in(root, base, runtime)
            (group,) = load_metadata(utility_record, root=root, source='schemas', target='.')
        self.assertIn('ParsedExpression::Serialize(', cpp)
        self.assertEqual(cpp, self.serialize(base))
        _, runtime_record = group['records']
        copy = generate_util.generate_subclass_copy(runtime_record)
        self.assertIn('unique_ptr<ParsedExpression> RuntimeExpression::Copy() const {', copy)
        self.assertIn('\tcopy->bound = bound;', copy)
        self.assertIn('\tcopy->cached = cached;', copy)

    def test_serialization_parent_alias(self):
        parent = {'class': 'Base', 'class_type': 'kind', 'members': [{'id': 1, 'name': 'kind', 'type': 'Kind'}]}
        leaf = {'class': 'Leaf', 'enum': 'LEAF', 'members': []}
        legacy = self.serialize(parent, {**leaf, 'base': 'Base'})
        split = {**leaf, 'serialization_base': 'Base', 'cpp_base': 'Intermediate'}
        self.assertEqual(self.serialize(parent, split), legacy)
        self.assertEqual(self.serialize(parent, {**split, 'base': 'Base'}), legacy)

    def test_select_serializes_an_inherited_field(self):
        schema = REPO_ROOT / 'src/include/duckdb/storage/serialization/statement.json'
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cpp = self.serialize_in(root, *json.loads(schema.read_text()))
            (group,) = load_metadata(utility_record, root=root, source='schemas', target='.')
        self.assertIn(
            'WritePropertyWithDefault<identifier_map_t<idx_t>>(101, "named_param_map", named_param_map);', cpp
        )
        self.assertNotIn('SQLStatement::Serialize(serializer)', cpp)
        nodes = {node['class']: node for node in group['records']}
        select = nodes['SelectStatement']
        owners = [
            node['class']
            for node in (nodes[select['base']], select)
            for member in node['members']
            if member['name'] == 'named_param_map'
        ]
        self.assertEqual(owners, ['SQLStatement'])

    def test_conflicting_parent_aliases_before_filtering(self):
        node = {'class': 'Example', 'base': 'A', 'serialization_base': 'B'}
        error = 'Example: base and serialization_base disagree'
        self.serialize({**node, 'serialize_skip': True}, error=error)
        with self.assertRaisesRegex(ValueError, error):
            utility_record({**node, 'serialization_only': True})

    def test_constructor_cannot_reference_runtime_member(self):
        self.serialize(
            {
                'class': 'Example',
                'constructor': ['cached'],
                'members': [{'name': 'cached', 'type': 'bool', 'serialize_skip': True}],
            },
            error='Constructor member "cached" was not found in members list',
        )

    def test_serialized_class_cannot_have_runtime_only_base(self):
        base = {
            'class': 'RuntimeBase',
            'class_type': 'kind',
            'serialize_skip': True,
            'members': [{'name': 'kind', 'type': 'Kind'}],
        }
        leaf = {'class': 'Leaf', 'base': 'RuntimeBase', 'enum': 'LEAF', 'members': []}
        for records in ((base, leaf), (leaf, base)):
            with self.subTest(first=records[0]['class']):
                self.serialize(*records, error='Unknown base class "RuntimeBase" for entry "Leaf"')

    def test_conflicting_class_and_member_annotations(self):
        error = 'Example.cached: serialization_only and serialize_skip cannot both be true'
        for root, member in [('serialization_only', 'serialize_skip'), ('serialize_skip', 'serialization_only')]:
            node = {'class': 'Example', root: True, 'members': [{'name': 'cached', 'type': 'bool', member: True}]}
            for view in (serialization_record, utility_record):
                with self.subTest(root=root, view=view.__name__), self.assertRaisesRegex(ValueError, error):
                    view(node)
            self.serialize(node, error=f'Failed to parse schemas/example.json: {error}')

    def test_invalid_annotations(self):
        for flags, error in [
            ({'serialization_only': 1}, 'serialization_only must be a boolean'),
            ({'serialize_skip': 'false'}, 'serialize_skip must be a boolean'),
            ({'serialization_only': True, 'serialize_skip': True}, 'serialization_only and serialize_skip'),
        ]:
            for context, node in [
                ('Example', {'class': 'Example', **flags}),
                ('Example.label', {'class': 'Example', 'members': [{'name': 'label', **flags}]}),
            ]:
                for view in (serialization_record, utility_record):
                    with self.subTest(flags=flags, context=context, view=view.__name__):
                        with self.assertRaisesRegex(ValueError, f'{context}: {error}'):
                            view(node)


if __name__ == '__main__':
    unittest.main()
