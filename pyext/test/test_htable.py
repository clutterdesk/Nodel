import os
import shutil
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


if __name__ == '__main__':
    unittest.main()
