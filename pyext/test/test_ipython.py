import unittest
import nodel as nd

try:
    from IPython.core.interactiveshell import InteractiveShell
    from IPython.core.completer import provisionalcompleter
except ImportError:
    InteractiveShell = None


@unittest.skipIf(InteractiveShell is None, 'IPython is not installed')
class TestIPythonCompletion(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        import nodel.ipython
        cls.nodel_ipython = nodel.ipython
        cls.shell = InteractiveShell.instance()
        cls.nodel_ipython.register(cls.shell)
        x = nd.Object({'tea': 'Assam', 'tart': {'apple': 1, 'apricot': 2},
                       'cake': 1, 'two words': 2, 7: 'seven'})
        cls.shell.user_ns['x'] = x
        cls.shell.user_ns['d'] = {'x': x}

    def complete(self, line, cursor=None):
        cursor = len(line) if cursor is None else cursor
        with provisionalcompleter():
            completions = self.shell.Completer.completions(line, cursor)
            return [line[:c.start] + c.text for c in completions]

    def test_register_once(self):
        self.nodel_ipython.register(self.shell)
        self.assertEqual(len(self.nodel_ipython._registered(self.shell)), 2)

    def test_nested_attribute(self):
        self.assertEqual(self.complete('x.tart.ap'), ['x.tart.apple', 'x.tart.apricot'])

    def test_attribute_non_identifiers_as_subscripts(self):
        completions = self.complete('x.')
        self.assertIn('x.cake', completions)
        self.assertNotIn('x.two words', completions)
        self.assertIn("x['two words']", completions)
        self.assertEqual(self.complete('x.tw'), ["x['two words']"])
        self.assertEqual(self.complete('x.t'), ['x.tart', 'x.tea', "x['two words']"])

    def test_attribute_first_key_not_identifier(self):
        self.shell.user_ns['y'] = nd.Object({'1x': 1, 'a b': 2, 'class': 3, 'tea': 4})
        self.assertEqual(self.complete('y.'), ['y.tea', "y['1x']", "y['a b']", "y['class']"])
        self.shell.user_ns['z'] = nd.Object({'a.b': {'c d': 1}})
        self.assertEqual(self.complete('z.'), ["z['a.b']"])
        self.assertEqual(self.complete("z['a.b']."), ["z['a.b']['c d']"])

    def test_attribute_sorted(self):
        completions = self.complete('x.')
        self.assertEqual(completions, sorted(completions))

    def test_attribute_in_call_argument(self):
        self.assertEqual(self.complete('print(x.ca'), ['print(x.cake'])

    def test_subscript(self):
        self.assertEqual(self.complete("x['t"), ["x['tart']", "x['tea']", "x['two words']"])
        self.assertEqual(self.complete('x["tw'), ['x["two words"]'])

    def test_subscript_without_quote(self):
        self.assertEqual(self.complete('x['), ["x['cake']", "x['tart']", "x['tea']", "x['two words']"])

    def test_subscript_closing_already_present(self):
        self.assertEqual(self.complete("x['te']", 5), ["x['tea"])

    def test_mixed_path(self):
        self.assertEqual(self.complete("d['x'].ta"), ["d['x'].tart"])
        self.assertEqual(self.complete("d['x']['tart']['apr"), ["d['x']['tart']['apricot']"])

    def test_calls_not_evaluated(self):
        calls = []
        self.shell.user_ns['f'] = lambda: calls.append(1) or self.shell.user_ns['x']
        self.assertNotIn('f().tea', self.complete('f().te'))
        self.assertEqual(calls, [])

        self.nodel_ipython.evaluate_calls = True
        try:
            self.assertEqual(self.complete('f().te'), ['f().tea'])
        finally:
            self.nodel_ipython.evaluate_calls = False


if __name__ == '__main__':
    unittest.main()
