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

    def file_size_bytes(self):
        """The block size width recorded in the file header."""
        with open(self.path, 'rb') as f:
            header = f.read(28)
        # FileHeader: magic, version, last_block, root, size_bytes, ...
        magic, _, _, _, size_bytes = struct.unpack('=4sIQQI', header)
        self.assertEqual(magic, b'HBLK')
        return size_bytes

    def test_default_size_bytes(self):
        db = nd.bind(self.uri('rw'))
        db['tea'] = 'FTGFOP'
        nd.save(db)
        self.assertEqual(self.file_size_bytes(), 8)

    def test_size_bytes(self):
        for n in (2, 4, 8):
            with self.subTest(size_bytes=n):
                if os.path.exists(self.path):
                    os.remove(self.path)
                db = nd.bind(self.uri('rw') + f'&size_bytes={n}')
                db['tea'] = 'FTGFOP'
                db['list'] = [1, 2, 3]
                nd.save(db)
                del db
                self.assertEqual(self.file_size_bytes(), n)

                # an existing file is bound with its own width
                db = nd.bind(self.uri('r'))
                self.assertEqual(db['tea'], 'FTGFOP')
                self.assertEqual(list(db['list']), [1, 2, 3])

    def test_size_bytes_mismatch(self):
        db = nd.bind(self.uri('rw') + '&size_bytes=4')
        db['tea'] = 'FTGFOP'
        nd.save(db)
        del db

        db = nd.bind(self.uri('r') + '&size_bytes=8')
        with self.assertRaises(Exception):
            db['tea']

    def test_invalid_size_bytes(self):
        with self.assertRaises(RuntimeError):
            nd.bind(self.uri('rw') + '&size_bytes=3')
        with self.assertRaises(RuntimeError):
            nd.bind(self.uri('rw') + '&size_bytes=four')

    def test_size_bytes_2_limits_value_size(self):
        db = nd.bind(self.uri('rw') + '&size_bytes=2')
        db['tea'] = 'FTGFOP'
        nd.save(db)

        db['big'] = 'x' * (1 << 20)
        with self.assertRaises(Exception):
            nd.save(db)

        db = nd.bind(self.uri('r'))
        self.assertEqual(db['tea'], 'FTGFOP')
        self.assertIsNone(db['big'])

    def test_filesystem_detects_size_bytes(self):
        db = nd.bind(self.uri('rw') + '&size_bytes=2')
        db['tea'] = 'FTGFOP'
        nd.save(db)
        del db

        wd = nd.bind(f'file://?path={urllib.parse.quote(self.dir)}')
        self.assertEqual(wd['test.htbl']['tea'], 'FTGFOP')


if __name__ == '__main__':
    unittest.main()
