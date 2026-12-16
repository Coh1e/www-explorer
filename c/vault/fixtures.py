"""Independent encrypted test inputs. Requires PyKeePass 4.2.0."""
from pathlib import Path
from pykeepass import create_database, PyKeePass
from pykeepass.kdbx_parsing.kdbx4 import kdf_uuids
from Cryptodome.Cipher import AES, Salsa20
from Cryptodome.Util.Padding import pad
from base64 import b64encode
from hashlib import sha256
from struct import pack
import gzip
import secrets
import sys

folder = Path('target/vault-fixtures')
folder.mkdir(exist_ok=True)
password = ''.join(chr(i) for i in range(65, 87))
def digest(b):
    return sha256(b).digest()

def old():
    def field(tag, value):
        return pack('<BH', tag, len(value)) + value
    seed, transform, inner, start = [secrets.token_bytes(32) for _ in range(4)]
    iv = secrets.token_bytes(16)
    header = pack('<III', 0x9aa2d903, 0xb54bfb67, 0x30001)
    header += field(2, bytes.fromhex('31c1f2e6bf714350be5805216afc5aff'))
    header += field(3, pack('<I',1)) + field(4,seed) + field(5,transform)
    header += field(6,pack('<Q',64)) + field(7,iv) + field(8,inner)
    header += field(9,start) + field(10,pack('<I',2)) + field(0,b'\r\n\r\n')
    stream = Salsa20.new(key=digest(inner),nonce=bytes.fromhex('e830094b97205d2a'))
    protected = b64encode(stream.encrypt(b'synthetic'))
    xml = b'''<?xml version="1.0" encoding="utf-8" standalone="yes"?>
<KeePassFile><Meta><HeaderHash>%s</HeaderHash><DatabaseName>Test</DatabaseName>
<RecycleBinEnabled>True</RecycleBinEnabled><RecycleBinUUID>AAAAAAAAAAAAAAAAAAAAAA==</RecycleBinUUID>
<Binaries><Binary ID="0" Compressed="True">%s</Binary></Binaries></Meta>
<Root><Group><UUID>AQEBAQEBAQEBAQEBAQEBAQ==</UUID><Name>Root</Name>
<Entry><UUID>AgICAgICAgICAgICAgICAg==</UUID>
<Times><CreationTime>2026-01-01T00:00:00Z</CreationTime></Times>
<String><Key>Title</Key><Value>Sample</Value></String>
<String><Key>Password</Key><Value Protected="True">%s</Value></String>
<Binary><Key>attachment</Key><Value Ref="0"/></Binary></Entry></Group>
<DeletedObjects/></Root></KeePassFile>''' % (b64encode(digest(header)), b64encode(gzip.compress(b'attachment')), protected)
    data = gzip.compress(xml)
    block = start + pack('<I',0) + digest(data) + pack('<I',len(data)) + data
    block += pack('<I',1) + bytes(36)
    kdf = AES.new(transform,AES.MODE_ECB)
    key = digest(digest(password.encode()))
    for _ in range(64):
        key = kdf.encrypt(key)
    body = AES.new(digest(seed+digest(key)),AES.MODE_CBC,iv).encrypt(pad(block,16))
    (folder/'old.kdbx').write_bytes(header+body)

def create():
    old()
    for alg in ['argon2','argon2id']:
        path = folder/(alg+'.kdbx')
        db = create_database(str(path),password=password)
        header = db.kdbx.header.value.dynamic_header
        kdf = header.kdf_parameters.data.dict
        kdf['$UUID'].value = kdf_uuids[alg]
        kdf['I'].value = 2
        kdf['M'].value = 1024*1024
        kdf['P'].value = 2
        if alg == 'argon2id':
            header.cipher_id.data = 'chacha20'
            header.encryption_iv.data = secrets.token_bytes(12)
        group = db.add_group(db.root_group,'Folder')
        entry = db.add_entry(group,'Sample','user','synthetic')
        entry.set_custom_property('opaque','extra',protect=True)
        entry.add_attachment(db.add_binary(b'attachment'),'attachment')
        entry.save_history()
        db.add_entry(group,'Other','second','untouched')
        db.save()

def verify(ext):
    for name in ('old','argon2','argon2id'):
        db = PyKeePass(str(folder/(name+ext)),password=password)
        entry = db.find_entries(title='Sample',first=True)
        assert entry.password == 'synthetic'
        assert entry.attachments[0].data == b'attachment'
        if name != 'old':
            assert entry.get_custom_property('opaque') == 'extra'
            assert entry.history[0].password == 'synthetic'
            assert db.find_entries(title='Other',first=True).password == 'untouched'
            assert db.encryption_algorithm == ('chacha20' if name=='argon2id' else 'aes256')
        if ext != '.kdbx':
            assert db.version >= (4,0)
    print('Independent KDBX checks passed')

if __name__ == '__main__':
    if len(sys.argv)==1:
        create()
        verify('.kdbx')
    else:
        verify(sys.argv[1])
