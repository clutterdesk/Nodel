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
        return f'htbl://?perm={perm}&path={urllib.parse.quote(self.path)}'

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

    def test_create_by_assigning_to_directory(self):
        wd = nd.bind(f'file://?perm=rw&path={urllib.parse.quote(self.dir)}')
        wd['test.htbl'] = nd.omap()
        wd['test.htbl']['tea'] = 'FTGFOP'
        self.assertFalse(os.path.exists(self.path))
        nd.save(wd)
        self.assertTrue(os.path.exists(self.path))

        db = nd.bind(self.uri('r'))
        self.assertEqual(db['tea'], 'FTGFOP')

    def test_iterate_through_directory(self):
        db = nd.bind(self.uri('rw'))
        db['tea'] = 'FTGFOP'
        db[7] = 1
        nd.save(db)
        del db

        wd = nd.bind(f'file://?path={urllib.parse.quote(self.dir)}')
        self.assertEqual(dict(nd.iter_items(wd['test.htbl'])), {'tea': 'FTGFOP', 7: 1})

    def file_page_size(self):
        """The page size of the table in the file."""
        with open(self.path, 'rb') as f:
            # Pow2FileHeader: magic[8], version, root_exponent, reserved[3], root
            f.seek(64 + 8)
            root, = struct.unpack('=Q', f.read(8))
            # TableHeader: magic, version, global_depth, page_exponent, ...
            f.seek(root)
            magic, _, _, page_exponent = struct.unpack('=IIBB', f.read(10))
        self.assertEqual(magic, 0x32504854)
        return 1 << page_exponent

    def test_default_page_size(self):
        db = nd.bind(self.uri('rw'))
        db['tea'] = 'FTGFOP'
        nd.save(db)
        self.assertEqual(self.file_page_size(), 4096)

    def test_page_size(self):
        db = nd.bind(self.uri('rw') + '&page_size=512')
        for i in range(200):
            db[i] = str(i)
        nd.save(db)
        del db
        self.assertEqual(self.file_page_size(), 512)

        # an existing file keeps its own page size
        db = nd.bind(self.uri('rw') + '&page_size=8192')
        self.assertEqual(set(nd.iter_keys(db)), set(range(200)))
        db['tea'] = 'FTGFOP'
        nd.save(db)
        self.assertEqual(self.file_page_size(), 512)

    def test_invalid_page_size(self):
        for value in ('0', '-1', 'four', '1000', '128'):
            with self.subTest(page_size=value):
                with self.assertRaises(RuntimeError):
                    nd.bind(self.uri('rw') + f'&page_size={value}')

    def test_large_value(self):
        db = nd.bind(self.uri('rw'))
        db['big'] = 'x' * (1 << 20)
        nd.save(db)

        db = nd.bind(self.uri('r'))
        self.assertEqual(len(db['big']), 1 << 20)

if __name__ == '__main__':
    unittest.main()
