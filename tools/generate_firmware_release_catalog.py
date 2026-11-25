#!/usr/bin/env python3
"""Register real ESP-IDF build identities for the controller's firmware indicator.

Reads the application descriptor from app.bin, and verifies its ELF SHA-256
against the actual .elf. Does not build, flash, contact boards or read passwords.
Format: https://docs.espressif.com/projects/esp-idf/en/v6.0/esp32/api-reference/system/app_image_format.html
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct


ROOT = Path(__file__).resolve().parents[1]


def release_version(root=ROOT):
    match = re.search(r'set\(PROJECT_VER\s+"([^"]+)"\)', (root / 'CMakeLists.txt').read_text())
    if not match:
        raise ValueError('Cannot read firmware PROJECT_VER')
    return match.group(1)


def build_record(directory, version):
    directory = Path(directory)
    config = json.loads((directory / 'config/sdkconfig.json').read_text(encoding='utf-8'))
    info = json.loads((directory / 'project_description.json').read_text(encoding='utf-8'))
    if not isinstance(config, dict) or not isinstance(info, dict):
        raise ValueError(f'{directory}: invalid build metadata')
    device = config.get('FACTORY_DEVICE_ID', config.get('CONFIG_FACTORY_DEVICE_ID', ''))
    if not isinstance(device, str) or not re.fullmatch(r'ESP(?:0[1-9]|1[0-5])', device):
        raise ValueError(f'{directory}: invalid compiled device ID')
    if info.get('project_name') != 'factory_countdown_timer':
        raise ValueError(f'{directory}: not a factory timer application build')
    app = directory / info.get('app_bin', 'factory_countdown_timer.bin')
    elf = directory / info.get('app_elf', 'factory_countdown_timer.elf')
    raw = app.read_bytes()
    # ESP image header (24) + first segment header (8), followed by esp_app_desc_t.
    if len(raw) < 288 or raw[0] != 0xE9 or not 1 <= raw[1] <= 16:
        raise ValueError(f'{directory}: incomplete or invalid application image')
    first_length = struct.unpack_from('<I', raw, 28)[0]
    if first_length < 256 or first_length + 32 > len(raw) or struct.unpack_from('<I', raw, 32)[0] != 0xABCD5432:
        raise ValueError(f'{directory}: application descriptor missing')
    def text(offset):
        return raw[32 + offset:32 + offset + 32].split(b'\0', 1)[0].decode('ascii')
    if text(16) != version or text(48) != 'factory_countdown_timer':
        raise ValueError(f'{directory}: binary version/project does not match firmware {version}')
    if info.get('project_version', version) != version:
        raise ValueError(f'{directory}: project metadata is for a different firmware version')
    sha = raw[176:208].hex()  # app_desc + 144, the exact SHA used by STATUS.
    if sha[:8] == '00000000' or hashlib.sha256(elf.read_bytes()).hexdigest() != sha:
        raise ValueError(f'{directory}: binary/ELF hash mismatch or missing ELF identity')
    return {'deviceId': device, 'buildId': sha[:8], 'elfSha256': sha}


def update_catalog(directories, output, version):
    # Validate every input before touching an existing catalog.
    records = [build_record(directory, version) for directory in directories]
    output = Path(output)
    previous = json.loads(output.read_text(encoding='utf-8')) if output.exists() else {}
    if not isinstance(previous, dict):
        raise ValueError('Invalid existing catalog; catalog was not changed')
    if previous and previous.get('schemaVersion') != 1:
        raise ValueError('Unsupported existing catalog schema; catalog was not changed')
    existing = previous.get('builds', []) if previous.get('firmwareVersion') == version else []
    if not isinstance(existing, list) or not all(isinstance(row, dict) for row in existing):
        raise ValueError('Invalid existing catalog entries; catalog was not changed')
    merged = {}
    for row in existing + records:
        device, build, sha = row['deviceId'], row['buildId'], row['elfSha256']
        if not re.fullmatch(r'ESP(?:0[1-9]|1[0-5])', device) or not re.fullmatch(r'[0-9a-fA-F]{64}', sha) or \
                not re.fullmatch(r'[0-9a-fA-F]{8}', build) or build == '00000000' or not sha.lower().startswith(build.lower()):
            raise ValueError('Invalid existing firmware catalog entry; catalog was not changed')
        key = (device, build.lower())
        if key in merged and merged[key]['elfSha256'] != sha.lower():
            raise ValueError('Ambiguous short build identity; catalog was not changed')
        merged[key] = {'deviceId': device, 'buildId': build.lower(), 'elfSha256': sha.lower()}
    if len(merged) > 1024:
        raise ValueError('Too many catalog entries')
    result = {'schemaVersion': 1, 'firmwareVersion': version, 'builds': [merged[key] for key in sorted(merged)]}
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = output.with_suffix(output.suffix + '.tmp')
    temporary.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    temporary.replace(output)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', nargs='+', type=Path,
                        help='Completed IDF build directories; defaults to build/build-* in the firmware folder')
    default_output = ROOT.parent / 'controller_v6_22_13/windows-controller/FactoryTimer.Controller/Assets/firmware_release_catalog.json'
    if not default_output.parent.is_dir():
        default_output = ROOT / 'firmware_release_catalog.json'
    parser.add_argument('--output', type=Path, default=default_output)
    args = parser.parse_args()
    directories = args.build_dir or sorted(p for p in ROOT.glob('build*') if (p / 'project_description.json').is_file())
    if not directories:
        parser.error('No completed firmware builds found; specify --build-dir')
    try:
        version = release_version()
        catalog = update_catalog(directories, args.output, version)
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.exit(1, f'FIRMWARE_CATALOG=FAIL {error}\n')
    print(f'FIRMWARE_CATALOG=PASS VERSION={version} BUILDS={len(catalog["builds"])} OUTPUT={args.output.resolve()}')


if __name__ == '__main__':
    main()
