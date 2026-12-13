"""Tests of the network filesystem schemes, "sftp" and "smb".

The round-trip tests need a server, and are skipped unless these environment
variables are set, each to the URI of a writable directory, without a query:
- NODEL_TEST_SFTP_URI, for example "sftp://localhost/tmp/nodel".  The host key
  must be in ~/.ssh/known_hosts, and a key must be accepted (ssh-agent, or a
  key file in ~/.ssh).
- NODEL_TEST_SMB_URI, for example "smb://user@localhost/share/nodel".  The
  password is read from the file named by NTLM_USER_FILE.

The other tests need only an extension built with libssh or libsmb2.
"""
import os
import unittest
import nodel as nd


def has_scheme(scheme):
    try:
        nd.bind(f'{scheme}://example.invalid/share/dir')  # connects only when used
        return True
    except RuntimeError as exc:
        if 'URI scheme not found' in str(exc):
            return False
        raise


class RoundTrip:
    """Round-trip tests, for a scheme whose test URI is in the environment variable ENV."""
    ENV = None

    def setUp(self):
        self.base = os.environ.get(self.ENV)
        if not self.base:
            self.skipTest(f'{self.ENV} is not set')
        self.dir = f'nodel_pytest_{os.getpid()}'

    def tearDown(self):
        base = nd.bind(f'{self.base}?perm=rw')
        if self.dir in base:
            del base[self.dir]
            nd.save(base)

    def test_round_trip(self):
        base = nd.bind(f'{self.base}?perm=rw')
        base[self.dir] = {
            'tea.json': {'country': 'India', 'region': 'Assam'},
            'tea.txt': 'FTGFOP',
            'sub': {'more.txt': 'SFTGFOP'},
            'tea.zip': {'in_zip.json': {'tea': 'Ceylon'}},
        }
        nd.save(base)

        reread = nd.bind(f'{self.base}/{self.dir}?perm=rw')
        self.assertEqual(sorted(nd.iter_keys(reread)), ['sub', 'tea.json', 'tea.txt', 'tea.zip'])
        self.assertEqual(reread['tea.json'].region, 'Assam')
        self.assertEqual(reread['tea.txt'], 'FTGFOP')
        self.assertEqual(reread.sub['more.txt'], 'SFTGFOP')
        self.assertEqual(reread['tea.zip']['in_zip.json'].tea, 'Ceylon')

        del reread['sub']
        nd.save(reread)
        self.assertFalse('sub' in nd.bind(f'{self.base}/{self.dir}'))

    def test_read_only_by_default(self):
        base = nd.bind(f'{self.base}?perm=rw')
        base[self.dir] = {}
        nd.save(base)
        wd = nd.bind(f'{self.base}/{self.dir}')
        with self.assertRaises(RuntimeError):
            wd['tea.txt'] = 'Assam'


@unittest.skipUnless(has_scheme('sftp'), 'built without libssh')
class TestSftpRoundTrip(RoundTrip, unittest.TestCase):
    ENV = 'NODEL_TEST_SFTP_URI'


@unittest.skipUnless(has_scheme('sftp'), 'built without libssh')
class TestSftpUri(unittest.TestCase):
    def test_paths(self):
        self.assertEqual(nd.fpath(nd.bind('sftp://example.invalid/a/b')), '/a/b')
        self.assertEqual(nd.fpath(nd.bind('sftp://example.invalid?path=a/b')), 'a/b')

    def test_password_rejected(self):
        with self.assertRaises(RuntimeError):
            nd.bind('sftp://tea:secret@example.invalid/a')


@unittest.skipUnless(has_scheme('smb'), 'built without libsmb2')
class TestSmbRoundTrip(RoundTrip, unittest.TestCase):
    ENV = 'NODEL_TEST_SMB_URI'


@unittest.skipUnless(has_scheme('smb'), 'built without libsmb2')
class TestSmbUri(unittest.TestCase):
    def test_paths(self):
        self.assertEqual(nd.fpath(nd.bind('smb://example.invalid/share/a/b')), 'a/b')
        self.assertEqual(nd.fpath(nd.bind('smb://example.invalid?path=share/a/b')), 'a/b')

    def test_no_share(self):
        with self.assertRaises(RuntimeError):
            nd.bind('smb://example.invalid')

    def test_password_rejected(self):
        with self.assertRaises(RuntimeError):
            nd.bind('smb://tea:secret@example.invalid/share')


if __name__ == '__main__':
    unittest.main()
