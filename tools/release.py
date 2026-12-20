"""Build and validate the four C5 draft release assets from the repository root."""

import gzip
import hashlib
import json
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

# Use the existing C5 build tree for all generated files.
BUILD = Path('firmware/build')
# Stable asset names allow version-specific and latest-release URLs.
BOARD = 'adsb-p4-nano-wifi6-db'
# Each file must start here and end before the next reserved region.
LAYOUT = {
    '0x2000': ('bootloader/bootloader.bin', 0x8000),
    '0x8000': ('partition_table/partition-table.bin', 0x9000),
    '0x29000': ('ota_data_initial.bin', 0x2B000),
    '0x230000': ('adsb_p4.bin', 0x830000),
}


def require(condition, message):
    """Stop before staging invalid assets, even under optimized Python."""
    if not condition:
        raise SystemExit(message)


def validate(version):
    """Check the build identity and reconstruct the complete raw image independently."""
    # IDF records the resolved configuration here.
    project = json.loads((BUILD / 'project_description.json').read_text())
    require((project['target'], project['project_name'], project['project_version'], project['app_bin'])
            == ('esp32p4', 'adsb_p4', version, 'adsb_p4.bin'), 'Wrong application build')
    # Compare the generated map with the qualified layout, not user-supplied offsets.
    flash = json.loads((BUILD / 'flasher_args.json').read_text())
    require(flash['flash_settings'] == dict(flash_mode='dio', flash_freq='80m', flash_size='16MB')
            and flash['extra_esptool_args']['chip'] == 'esp32p4'
            and flash['flash_files'] == {k: v[0] for k, v in LAYOUT.items()}, 'Wrong flash configuration')
    # Erased padding includes NVS and the entire recovery reservation.
    expected = bytearray()
    for offset, (name, end) in LAYOUT.items():
        # The application is last and cannot exceed its 6 MiB slot.
        start = int(offset, 16)
        # Read the original component, never a previously packaged file.
        part = (BUILD / name).read_bytes()
        require(0 < len(part) <= end - start and len(expected) <= start, f'Invalid size: {name}')
        expected.extend(b'\xff' * (start - len(expected)))
        expected.extend(part)
    # The P4 image header precedes the first segment and IDF descriptor.
    app = expected[0x230000:]
    require(len(app) >= 288 and app[0] == 0xE9 and 1 <= app[1] <= 16
            and app[12:14] == b'\x12\x00' and app[32:36] == bytes.fromhex('3254cdab')
            and app[48:80].partition(b'\0')[0] == version.encode()
            and app[80:112].partition(b'\0')[0] == b'adsb_p4', 'Wrong application descriptor')
    require(expected[0x2000] == 0xE9 and expected[0x2002:0x2004] == b'\x02\x4f'
            and expected == (BUILD / 'merged-binary.bin').read_bytes(), 'Wrong merged image')
    return expected, app


def source_archive(work, destination):
    """Add verified third-party sources outside the live component directories."""
    # Git supplies only committed project files, including lockfiles and notices.
    archive = work / 'source.tar'
    subprocess.run(['git', 'archive', '--format=tar', '-o', archive, 'HEAD'], check=True)
    # Collect exact dependencies and rebuild instructions alongside the source.
    driver = Path('firmware/components/esp_rtl_sdr')
    # The build has already checked this revision and its working files.
    revision = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=driver, text=True).strip()
    # Keep driver checkout and reference copy separate for a clean rebuild.
    notes = [f'esp-rtl-sdr {revision} plus firmware/patches/esp_rtl_sdr/receiver.patch',
             'ESP-IDF https://github.com/espressif/esp-idf/tree/v5.5.4',
             'Follow README.md to run ./tools/build.sh c5 with network access.',
             'Compare: diff -r -x .git third-party/esp-rtl-sdr firmware/components/esp_rtl_sdr']
    with tarfile.open(archive, 'a') as tar:
        for member in tar.getmembers():
            require(member.isfile() or member.isdir(), f'Unexpected archive link: {member.name}')
        for name in subprocess.check_output(['git', 'ls-files', '-z'], cwd=driver, text=True).split('\0')[:-1]:
            tar.add(driver / name, f'third-party/esp-rtl-sdr/{name}', recursive=False)
        # Only include resolved components, not leftover local directories.
        lock = Path('firmware/dependencies.lock').read_text()
        # IDF stores registry component names with a double underscore on disk.
        components = re.findall(r'^  ([\w-]+/[\w-]+):\n    component_hash: ([a-f0-9]{64})$', lock, re.M)
        require(components and len(components) == lock.count('    component_hash:'), 'Unexpected IDF lock format')
        for package, digest in components:
            # Verify the installed component against the committed resolution.
            component = Path('firmware/managed_components') / package.replace('/', '__')
            require((component / '.component_hash').read_text().strip() == digest, f'Wrong component: {package}')
            for path in sorted(component.rglob('*')):
                if not {'.git', '__pycache__', 'build', '.env'} & set(path.parts) and path.is_file():
                    tar.add(path, f'third-party/{path.relative_to("firmware")}', recursive=False)
        # The EPPP remote manifest specifies Apache-2.0 without a separate license file.
        tar.add('firmware/managed_components/espressif__eppp_link/LICENSE', 'third-party/Apache-2.0.txt')
        for package in ('preact', '@preact/signals', '@preact/signals-core'):
            # Bun's frozen installation supplies exact versions and original notices.
            module = Path('ui/node_modules') / package
            # Record the npm source tarball, including its immutable package version.
            version = json.loads((module / 'package.json').read_text())['version']
            notes.append(f'https://registry.npmjs.org/{package}/-/{module.name}-{version}.tgz')
            tar.add(module / 'LICENSE', f'third-party/ui/{package}/LICENSE')
        (work / 'SOURCES.txt').write_text('\n'.join(notes) + '\n')
        tar.add(work / 'SOURCES.txt', 'third-party/SOURCES.txt')
        for member in tar.getmembers():
            require(member.isfile() or member.isdir(), f'Unexpected archive link: {member.name}')
    with archive.open('rb') as source, gzip.open(destination, 'wb') as result:
        shutil.copyfileobj(source, result)


def main(tag):
    """Build once and replace only a previous set of generated release assets."""
    # Check the exact source version before starting Docker.
    version = tag.removeprefix('v')
    require(re.fullmatch(r'v[0-9]+\.[0-9]+\.[0-9]+', tag)
            and re.findall(r'^set\(PROJECT_VER "([^"]+)"\)$', Path('firmware/CMakeLists.txt').read_text(), re.M)
            == [version], 'Expected vX.Y.Z matching PROJECT_VER')
    subprocess.run(['git', 'diff', '--exit-code', '--quiet', 'HEAD'], check=True)
    subprocess.run(['./tools/build.sh', 'c5', '--release'], check=True)
    subprocess.run(['git', 'diff', '--exit-code', '--quiet', 'HEAD'], check=True)
    # Publish exactly the bytes that passed validation.
    install, ota = validate(version)
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        # Stage separately so failed packaging cannot mix versions.
        stage = Path(tmp) / 'release'
        stage.mkdir()
        (stage / f'{BOARD}-install.bin').write_bytes(install)
        (stage / f'{BOARD}-ota.bin').write_bytes(ota)
        source_archive(Path(tmp), stage / 'adsb-p4-source.tar.gz')
        # Use standard sha256sum syntax with paths relative to the download directory.
        sums = ''.join(f'{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.name}\n' for p in sorted(stage.iterdir()))
        (stage / 'SHA256SUMS.txt').write_text(sums)
        # Never delete unrelated files from a preexisting directory.
        output = BUILD / 'release'
        if output.exists():
            require(not output.is_symlink() and {p.name for p in output.iterdir()} == {p.name for p in stage.iterdir()},
                    'Unexpected release directory contents')
            output.rename(Path(tmp) / 'previous')
        stage.rename(output)


if __name__ == '__main__':
    require(len(sys.argv) == 2, 'Usage: python3 tools/release.py vX.Y.Z')
    main(sys.argv[1])
