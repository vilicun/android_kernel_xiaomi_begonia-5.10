#!/usr/bin/env python3
"""Stage Xiaomi VNDK-SP 30 for the Begonia AOSP 16 vendor image.

Run on a disposable vendor staging tree before merging file contexts and
building EROFS. Supply the extracted Xiaomi com.android.vndk.current APEX
directory and the vendor root. No device operations are performed.
"""
import argparse
import filecmp
from pathlib import Path
import re
import shutil


def stage(apex, vendor):
    manifest = apex / 'etc/vndksp.libraries.30.txt'
    names = sorted(set(manifest.read_text().splitlines()))
    if not {'libcutils.so', 'android.hidl.memory@1.0-impl.so'} <= set(names):
        raise ValueError('unexpected VNDK-SP manifest')
    contexts = vendor / 'etc/selinux/vendor_file_contexts'
    previous = contexts.read_text()
    rules = []
    copies = []
    for name in names:
        if not re.fullmatch(r'[a-zA-Z0-9@_.+-]+\.so', name):
            raise ValueError(f'invalid VNDK-SP entry {name!r}')
        for arch in ('lib', 'lib64'):
            rel = Path(arch) / name
            if not (apex / rel).is_file():
                rel = Path(arch) / 'hw' / name
            src, dst = apex / rel, vendor / rel
            if not src.is_file() or src.is_symlink():
                raise ValueError(f'missing regular VNDK-SP source {src}')
            if dst.is_symlink() or (dst.exists() and not filecmp.cmp(src, dst, shallow=False)):
                raise ValueError(f'refusing to replace different vendor library {dst}')
            if not dst.exists():
                copies.append((src, dst))
            rule = f'/vendor/{re.escape(str(rel))} u:object_r:same_process_hal_file:s0'
            if rule not in previous.splitlines():
                rules.append(rule)
    for src, dst in copies:
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)
    if rules:
        with contexts.open('a') as out:
            out.write('\n# Begonia Xiaomi VNDK-SP 30\n' + '\n'.join(rules) + '\n')
    print(f'{len(copies)} files copied, {len(rules)} file contexts added')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('apex', type=Path)
    parser.add_argument('vendor', type=Path)
    args = parser.parse_args()
    stage(args.apex, args.vendor)
