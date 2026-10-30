"""Read-only access to the owned retail PC caches (version 7) for sounds that
the Xbox caches do not carry (the fuel rod gun's audio lives only in the PC
multiplayer maps). Same method surface as halo.Cache so xbox_sound.SoundTag
works unchanged; tag layouts still come from the Invader definitions.

Retail PC caches are uncompressed: a 2 KB header, then the file with the tag
data at (tag data offset, size) loading at PC_TAG_BASE. Tag instances are the
same 32-byte records as Xbox. Sound sample data is inline (retail build; no
sounds.map), addressed by file offset from each permutation's 'samples' field.
"""
import os
import re
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import halo  # noqa: E402
import sources  # noqa: E402

PC_TAG_BASE = 0x40440000
PC_MAPS = getattr(sources, 'PC_MAPS', None) or Path(os.environ.get('HCE_GBA_PC_MAPS', sources.XBOX_MAPS.parent.parent / 'pc' / 'maps'))
MAX_FILE = 64 << 20


class _Tag:
    __slots__ = ('index', 'datum', 'group', 'name', 'address')

    @property
    def group_name(self):
        return self.group.to_bytes(4, 'big').decode('latin-1')

    def __repr__(self):
        return '<%s %s @%#x>' % (self.group_name, self.name, self.address)


class _Map:
    def __init__(self, path):
        self.path = Path(path)
        size = self.path.stat().st_size
        if not 2048 < size <= MAX_FILE:
            raise ValueError('PC cache size outside supported bounds')
        self.data = self.path.read_bytes()
        h = self.data[:2048]
        if h[:4] != b'daeh' or h[-4:] != b'toof':
            raise ValueError('not a Halo cache header')
        version, declared, _, tag_offset, tag_size = struct.unpack_from('<5I', h, 4)
        if version != 7:
            raise ValueError('expected retail PC cache version 7, got %d' % version)
        if declared != size or tag_offset < 2048 or tag_offset + tag_size > size:
            raise ValueError('PC cache tag bounds invalid')
        raw = h[0x20:0x40]
        self.name = raw.split(b'\0', 1)[0].decode('latin-1')
        if not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_-]{0,30}', self.name):
            raise ValueError('unsafe PC cache name')
        self.build = h[0x40:0x60].split(b'\0')[0].decode('latin-1')
        self.tag_data = self.data[tag_offset:tag_offset + tag_size]
        array, scenario, _, count = struct.unpack_from('<IiII', self.tag_data, 0)
        if not 0 < count < 8192:
            raise ValueError('PC cache tag count invalid')
        self.tags = []
        for i in range(count):
            o = array - PC_TAG_BASE + i * 32
            group, _p1, _p2, datum, name, address, _ext, _pad = struct.unpack_from('<IIIiIIII', self.tag_data, o)
            t = _Tag()
            t.index, t.datum, t.group, t.address = i, datum, group, address
            t.name = self.cstring(name)
            self.tags.append(t)

    def read(self, address, size):
        o = address - PC_TAG_BASE
        if not 0 <= o <= o + size <= len(self.tag_data):
            raise KeyError('%#x+%#x outside PC tag data' % (address, size))
        return self.tag_data[o:o + size]

    def cstring(self, address):
        o = address - PC_TAG_BASE
        return self.tag_data[o:self.tag_data.index(b'\0', o)].decode('latin-1')

    def tag(self, datum):
        if datum in (0xFFFFFFFF, -1):
            return None
        i = datum & 0xFFFF
        return self.tags[i] if 0 <= i < len(self.tags) else None


class PCCache:
    """halo.Cache look-alike over one retail PC cache."""

    def __init__(self, name, folder=None, defs=None):
        self.name = name
        self.path = Path(folder if folder is not None else PC_MAPS) / (name + '.map')
        if not self.path.is_file():
            raise FileNotFoundError('Owned PC cache not found: %s (set HCE_GBA_PC_MAPS)' % self.path)
        self.defs = defs if defs is not None else halo.definitions()
        self.map = _Map(self.path)
        self.by_name = {(t.group_name, t.name): t for t in self.map.tags}
        self._fields = {}

    def read(self, address, size):
        return self.map.read(address, size)

    def fields(self, kind):
        if kind not in self._fields:
            self._fields[kind] = {f.name: o for o, f in self.defs.fields(kind)}
        return self._fields[kind]

    def size(self, kind):
        return self.defs.size(kind)

    def block(self, at, kind, limit=4096):
        count, pointer = struct.unpack('<iI', self.read(at, 8))
        if not 0 <= count <= limit:
            raise ValueError('block count %d outside limit for %s' % (count, kind))
        size = self.size(kind)
        if count:
            self.read(pointer, count * size)
        return [pointer + i * size for i in range(count)]

    def dependency(self, at, group=None):
        datum = struct.unpack('<I', self.read(at + 12, 4))[0]
        tag = self.map.tag(datum)
        if group and tag is not None and tag.group_name != group:
            raise ValueError('dependency is %s, wanted %s' % (tag.group_name, group))
        return tag

    def tag(self, group, name):
        t = self.by_name.get((group, name))
        if t is None:
            raise KeyError('%s %s not in %s.map' % (group, name, self.name))
        return t

    def find(self, group, needle):
        return [t for t in self.map.tags if t.group_name == group and needle in t.name]

    def string(self, address):
        return self.read(address, 32).split(b'\0')[0].decode('ascii', 'replace')
