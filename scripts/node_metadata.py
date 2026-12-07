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
    for flag in ('wire_only', 'serialize_skip'):
        if not isinstance(node.get(flag, False), bool):
            raise ValueError(f"{node['class']}: {flag} must be a boolean")
    if node.get('wire_only') and node.get('serialize_skip'):
        raise ValueError(f"{node['class']}: wire_only and serialize_skip cannot both be true")
    for member in node.get('members', []):
        for flag in ('wire_only', 'serialize_skip'):
            if not isinstance(member.get(flag, False), bool):
                raise ValueError(f"{node['class']}.{member['name']}: {flag} must be a boolean")
        wire_only = node.get('wire_only') or member.get('wire_only')
        serialize_skip = node.get('serialize_skip') or member.get('serialize_skip')
        if wire_only and serialize_skip:
            raise ValueError(f"{node['class']}.{member['name']}: wire_only and serialize_skip cannot both be true")


def serialization_record(node):
    _check_annotations(node)
    if node.get('serialize_skip'):
        return None
    record = node.copy()
    record.pop('wire_only', None)
    record.pop('serialize_skip', None)
    if 'members' in node:
        record['members'] = [
            {key: value for key, value in member.items() if key != 'wire_only'}
            for member in node['members']
            if not member.get('serialize_skip')
        ]
    return record


def utility_record(node):
    _check_annotations(node)
    if node.get('wire_only'):
        return None
    if 'members' not in node:
        return node
    return {**node, 'members': [member for member in node['members'] if not member.get('wire_only')]}
