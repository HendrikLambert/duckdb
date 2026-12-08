"""Load the shared inputs for the serialization and utility generators."""

import json
from pathlib import Path


DEFAULT_DIRECTORIES = [
    ('src/include/duckdb/storage/serialization', 'src/storage/serialization'),
    ('extension/parquet/include', 'extension/parquet'),
    ('extension/json/include', 'extension/json'),
]


def load_metadata(record_view, root='.', source=None, target=None):
    """Group records by source and serializer target, omitting records for which record_view returns None."""
    root = Path(root)
    groups = []
    directories = DEFAULT_DIRECTORIES if source is None else [(source, target)]
    for source_dir, target_dir in directories:
        for path in sorted((root / source_dir).iterdir()):
            if path.suffix != '.json' or path.name.endswith('_enums.json') or not path.is_file():
                continue
            with path.open() as f:
                try:
                    records = []
                    for node in json.load(f):
                        record = record_view(node)
                        if record is not None:
                            records.append(record)
                except Exception as e:
                    raise ValueError(f'Failed to parse {path}: {e}') from e
            output = root / target_dir / ('serialize_' + path.name.replace('.json', '.cpp'))
            groups.append({'source': path, 'target': output, 'records': records})
    return groups


def _check_annotations(node):
    for flag in ('serialization_only', 'serialize_skip'):
        if not isinstance(node.get(flag, False), bool):
            raise ValueError(f"{node['class']}: {flag} must be a boolean")
    if node.get('serialization_only') and node.get('serialize_skip'):
        raise ValueError(f"{node['class']}: serialization_only and serialize_skip cannot both be true")
    for member in node.get('members', []):
        for flag in ('serialization_only', 'serialize_skip'):
            if not isinstance(member.get(flag, False), bool):
                raise ValueError(f"{node['class']}.{member['name']}: {flag} must be a boolean")
        serialization_only = node.get('serialization_only') or member.get('serialization_only')
        serialize_skip = node.get('serialize_skip') or member.get('serialize_skip')
        if serialization_only and serialize_skip:
            raise ValueError(
                f"{node['class']}.{member['name']}: serialization_only and serialize_skip cannot both be true"
            )


def _record_with_base(node, *, cpp):
    """Project the appropriate parent onto the generators' existing base key."""
    _check_annotations(node)
    record = node.copy()
    if 'serialization_base' in record:
        parent = record.pop('serialization_base')
        if 'base' in record and record['base'] != parent:
            raise ValueError(f"{node['class']}: base and serialization_base disagree")
        record['base'] = parent
    if 'cpp_base' in record:
        parent = record.pop('cpp_base')
        if cpp:
            record['base'] = parent
    return record


def serialization_record(node):
    record = _record_with_base(node, cpp=False)
    if record.get('serialize_skip'):
        return None
    record.pop('serialization_only', None)
    record.pop('serialize_skip', None)
    if 'members' in record:
        record['members'] = [
            {key: value for key, value in member.items() if key != 'serialization_only'}
            for member in record['members']
            if not member.get('serialize_skip')
        ]
    return record


def utility_record(node):
    record = _record_with_base(node, cpp=True)
    if record.get('serialization_only'):
        return None
    if 'members' in record:
        record['members'] = [member for member in record['members'] if not member.get('serialization_only')]
    return record
