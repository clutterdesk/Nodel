import os
import shutil
import struct
import tempfile
import unittest
import urllib.parse
import nodel as nd


class TestHTable(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.path = os.path.join(self.dir, 'test.htbl')

    def tearDown(self):
        shutil.rmtree(self.dir)

    def uri(self, perm):
        return f'htable://?perm={perm}&path={urllib.parse.quote(self.path)}'

    def test_bind_save_reload(self):
        db = nd.bind(self.uri('rw'))
        db['tea'] = 'FTGFOP'
        db['list'] = [1, 2, 3]
        db[7] = {'x': 1}
        nd.save(db)

        db = nd.bind(self.uri('r'))
        self.assertEqual(db['tea'], 'FTGFOP')
        self.assertEqual(list(db['list']), [1, 2, 3])
        self.assertEqual(db[7]['x'], 1)
        self.assertEqual(set(nd.iter_keys(db)), {'tea', 'list', 7})

    def test_delete(self):
        db = nd.bind(self.uri('rw'))
        db['a'] = 1
        db['b'] = 2
        nd.save(db)

        db = nd.bind(self.uri('rw'))
        del db['a']
        nd.save(db)

        db = nd.bind(self.uri('r'))
        self.assertEqual(set(nd.iter_keys(db)), {'b'})

    def test_save_with_sync(self):
        db = nd.bind(self.uri('rw'))
        db['tea'] = 'FTGFOP'
        nd.save(db, sync=True)
        self.assertFalse(nd.is_unsaved(db))

        db = nd.bind(self.uri('r'))
        self.assertEqual(db['tea'], 'FTGFOP')

    def test_filesystem_extension(self):
        db = nd.bind(self.uri('rw'))
        db['tea'] = 'FTGFOP'
        nd.save(db)
        del db

        wd = nd.bind(f'file://?path={urllib.parse.quote(self.dir)}')
        self.assertEqual(wd['test.htbl']['tea'], 'FTGFOP')

    def file_entry_count(self):
        """The number of hash entries of the table in the file."""
        with open(self.path, 'rb') as f:
            # Pow2FileHeader: magic[8], version, root_exponent, reserved[3], root
            f.seek(64 + 8)
            root, = struct.unpack('=Q', f.read(8))
            # TableHeader: magic, version, entry_count, count
            f.seek(root)
            magic, _, entry_count = struct.unpack('=IIQ', f.read(16))
        self.assertEqual(magic, 0x32504854)
        return entry_count

    def test_default_entry_count(self):
        db = nd.bind(self.uri('rw'))
        db['tea'] = 'FTGFOP'
        nd.save(db)
        self.assertEqual(self.file_entry_count(), 1024)

    def test_entry_count(self):
        db = nd.bind(self.uri('rw') + '&entry_count=3')
        for i in range(20):
            db[i] = str(i)
        nd.save(db)
        del db
        self.assertEqual(self.file_entry_count(), 3)

        # an existing file keeps its own number of entries
        db = nd.bind(self.uri('rw') + '&entry_count=50')
        self.assertEqual(set(nd.iter_keys(db)), set(range(20)))
        db['tea'] = 'FTGFOP'
        nd.save(db)
        self.assertEqual(self.file_entry_count(), 3)

    def test_invalid_entry_count(self):
        for value in ('0', '-1', 'four'):
            with self.subTest(entry_count=value):
                with self.assertRaises(RuntimeError):
                    nd.bind(self.uri('rw') + f'&entry_count={value}')

    def test_large_value(self):
        db = nd.bind(self.uri('rw'))
        db['big'] = 'x' * (1 << 20)
        nd.save(db)

        db = nd.bind(self.uri('r'))
        self.assertEqual(len(db['big']), 1 << 20)

if __name__ == '__main__':
    unittest.main()
