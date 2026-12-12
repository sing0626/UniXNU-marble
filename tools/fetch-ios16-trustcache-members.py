#!/usr/bin/env python3
"""Fetch only the BuildManifest and two trust caches from the public 20H392 IPSW.

Uses HTTP Range reads of Apple's restore ZIP; the IPSW is never fully downloaded
or written. Output stays on the build host and must not be committed or
uploaded: it feeds tools/export-marble8796-cryptex-amfi.py, which verifies the
pinned SHA-256 and BuildManifest SHA-384 digests before emitting anything.
"""
import argparse
import io
import json
from pathlib import Path
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
LOCK = json.loads((ROOT / 'sources.lock.json').read_text(encoding='utf-8'))
URL = LOCK['iphone_input_qualification']['iphone-ios16716-20H392']['source']
MEMBERS = ('BuildManifest.plist', 'Firmware/087-86698-044.dmg.trustcache',
           'Firmware/087-86715-047.dmg.trustcache')


class RangeFile(io.RawIOBase):
    """Read-only seekable view of a remote file through HTTP Range requests."""

    def __init__(self, url):
        self.url, self.pos = url, 0
        with urllib.request.urlopen(urllib.request.Request(url, method='HEAD'), timeout=60) as r:
            self.size = int(r.headers['Content-Length'])

    def seekable(self):
        return True

    def readable(self):
        return True

    def tell(self):
        return self.pos

    def seek(self, offset, whence=0):
        self.pos = {0: offset, 1: self.pos + offset, 2: self.size + offset}[whence]
        return self.pos

    def readinto(self, buffer):
        end = min(self.pos + len(buffer), self.size)
        if end <= self.pos:
            return 0
        request = urllib.request.Request(self.url, headers={'Range': f'bytes={self.pos}-{end - 1}'})
        with urllib.request.urlopen(request, timeout=120) as r:
            if r.status != 206:
                raise OSError(f'server ignored Range request (HTTP {r.status})')
            data = r.read()
        if len(data) != end - self.pos:
            raise OSError('short Range response')
        buffer[:len(data)] = data
        self.pos += len(data)
        return len(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--out', required=True, type=Path, help='new private output directory')
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=False)
    remote = io.BufferedReader(RangeFile(URL), buffer_size=1 << 20)
    with zipfile.ZipFile(remote) as ipsw, \
            zipfile.ZipFile(args.out / 'ipsw-members.zip', 'w', zipfile.ZIP_STORED) as subset:
        for name in MEMBERS:
            data = ipsw.read(name)  # zipfile checks each member's CRC-32
            if name == 'BuildManifest.plist':
                (args.out / name).write_bytes(data)
            subset.writestr(name, data)
    print(json.dumps({'source_url': URL, 'members': list(MEMBERS), 'out': str(args.out)}))


if __name__ == '__main__':
    main()
