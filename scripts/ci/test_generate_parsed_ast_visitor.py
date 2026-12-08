import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SCHEMA = Path('src/include/duckdb/storage/serialization')
SCRIPT = Path('scripts/generate_parsed_ast_visitor.py')
HEADER = Path('src/include/duckdb/parser/parsed_ast_visitor.hpp')
SOURCE = Path('src/parser/parsed_ast_visitor.cpp')


class ParsedASTGeneratorTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.caller = Path(temp.name)
        self.root = self.caller / 'tree'
        for path in [SCRIPT, Path('scripts/node_metadata.py')]:
            (self.root / path.parent).mkdir(parents=True, exist_ok=True)
            shutil.copyfile(REPO / path, self.root / path)
        for directory in [SCHEMA, Path('extension/parquet/include'), Path('extension/json/include')]:
            (self.root / directory).mkdir(parents=True)
            for path in (REPO / directory).glob('*.json'):
                shutil.copy(path, self.root / directory)
        for path in [HEADER, SOURCE]:
            (self.root / path.parent).mkdir(parents=True)

    def generate(self, error=None):
        run = subprocess.run(
            [sys.executable, '-B', self.root / SCRIPT], cwd=self.caller, capture_output=True, text=True
        )
        if error is None:
            self.assertEqual(run.returncode, 0, run.stderr)
        else:
            self.assertNotEqual(run.returncode, 0)
            self.assertIn(error, run.stderr)
            self.assertFalse((self.root / SOURCE).exists())
            self.assertFalse((self.root / HEADER).exists())

    def test_checkout_output_from_external_directory(self):
        self.generate()
        for path in [HEADER, SOURCE]:
            self.assertEqual((self.root / path).read_bytes(), (REPO / path).read_bytes())

    def test_lowering_follows_member_order_accessor_and_nullability(self):
        path = self.root / SCHEMA / 'parsed_expression.json'
        records = json.loads(path.read_text())
        members = next(r['members'] for r in records if r['class'] == 'FunctionExpression')
        arguments = next(m for m in members if m['name'] == 'arguments')
        members.remove(arguments)
        members.insert(0, arguments)
        members.insert(1, {'name': 'extra', 'type': 'ParsedExpression*', 'accessor': 'Extra()', 'serialize_skip': True})
        path.write_text(json.dumps(records))
        self.generate()
        cpp = (self.root / SOURCE).read_text()
        start = cpp.index('::VisitChildren(const FunctionExpression &')
        body = cpp[start : cpp.index('\n}', start)]
        sites = [
            'node.GetArguments()',
            'node.Extra()',
            'Walk(*child)',
            'VisitUnsupported("FunctionExpression.extra")',
            'node.Filter()',
            'node.OrderBy()',
        ]
        positions = [body.index(site) for site in sites]
        self.assertEqual(positions, sorted(positions))
        self.assertNotIn('VisitUnsupported("FunctionExpression.filter")', body)

    def test_only_reachable_helpers_get_hooks(self):
        path = self.root / SCHEMA / 'parsed_expression.json'
        records = json.loads(path.read_text())
        members = next(r['members'] for r in records if r['class'] == 'FunctionExpression')
        next(m for m in members if m['name'] == 'order_bys')['serialization_only'] = True
        path.write_text(json.dumps(records))
        self.generate()
        header = (self.root / HEADER).read_text()
        self.assertNotIn('OrderModifier', header)
        self.assertNotIn('OrderByNode', header)
        self.assertIn('Visit(const FunctionArgument &', header)

    def test_unrecognized_member_in_reachable_helper(self):
        path = self.root / SCHEMA / 'nodes.json'
        records = json.loads(path.read_text())
        members = next(r['members'] for r in records if r['class'] == 'OrderByNode')
        for typ in ['UnreviewedValue', 'unique_ptr<BoundOrderByNode>']:
            with self.subTest(typ=typ):
                members.append({'name': 'extra', 'type': typ})
                path.write_text(json.dumps(records))
                self.generate(error='OrderByNode.extra: unsupported')
                members.pop()

    def test_duplicate_across_input_groups(self):
        path = self.root / 'extension/json/include/duplicate.json'
        path.write_text(json.dumps([{'class': 'OrderByNode'}]))
        self.generate(error='Duplicate definition of OrderByNode')


if __name__ == '__main__':
    unittest.main()
