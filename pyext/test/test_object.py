import unittest
import math
import sys
import nodel as nd

import logging 
logging.basicConfig(level=logging.DEBUG, stream=sys.stdout)


class TestObject(unittest.TestCase):
    def test_ctor(self):
        examples = [None, True, 7, 3.14, 'tea', [1, 2, 3]]
        for example in examples:
            obj = nd.Object(example)
            self.assertEqual(obj, example)
            self.assertEqual(str(obj), str(example))

        example = {'tea': 'Assam'}
        obj = nd.Object(example)
        self.assertEqual(obj, example)
        self.assertEqual(str(obj), '{"tea": "Assam"}')
                
    def test_index_conversion(self):
        self.assertEqual([1, 'bing!', 3][nd.Object(1)], 'bing!')
        
    def test_string_basic(self):
        obj = nd.Object("tea")
        self.assertTrue(nd.is_str(obj))
        self.assertEqual(str(obj), "tea")
        self.assertEqual(repr(obj), '"tea"')
    
    def test_string_with_nulls(self):
        obj = nd.Object("tea\0time")
        self.assertTrue(nd.is_str(obj))
        self.assertEqual(str(obj), "tea\x00time")
        self.assertEqual(repr(obj), '"tea\x00time"')
        
    def test_string_concat(self):
        obj = nd.new("tea")
        self.assertEqual(obj + "time", "teatime")

    def test_string_concat_inplace(self):
        obj = nd.new({'word': 'tea'})
        obj.word += 'time'
        self.assertEqual(obj.word, "teatime")

    def test_string_bool(self):
        self.assertTrue(nd.new('tea'))
        self.assertTrue(nd.new('false'))
        self.assertTrue(nd.new('0'))
        self.assertFalse(nd.new(''))

    def test_string_index(self):
        obj = nd.new('tea')
        self.assertEqual(obj[0], 't')
        self.assertEqual(obj[-1], 'a')
        with self.assertRaises(IndexError):
            obj[3]
        with self.assertRaises(IndexError):
            obj[-4]

    def test_string_index_unicode(self):
        obj = nd.new('café')
        self.assertEqual(obj[3], 'é')
        self.assertEqual(obj[-1], 'é')

    def test_string_len_unicode(self):
        self.assertEqual(len(nd.new('café')), 4)
        self.assertEqual(len(nd.new('茶🍵')), 2)

    def test_string_reversed(self):
        self.assertEqual(list(reversed(nd.new('tea'))), ['a', 'e', 't'])
        self.assertEqual(''.join(reversed(nd.new('café'))), 'éfac')

    def test_string_methods(self):
        obj = nd.new('tea time')
        self.assertEqual(obj.upper(), 'TEA TIME')
        self.assertEqual(obj.split(), ['tea', 'time'])
        self.assertEqual(obj.replace('t', 'T'), 'Tea Time')
        self.assertTrue(obj.startswith('tea'))
        self.assertEqual(obj.find('time'), 4)
        self.assertEqual(obj.count('t'), 2)
        self.assertEqual(nd.new('-').join(['a', 'b']), 'a-b')
        self.assertEqual(nd.new('{}!').format('hi'), 'hi!')
        self.assertEqual(nd.new('café').encode(), 'café'.encode())
        self.assertTrue(nd.new('42').isdigit())
        self.assertEqual(obj, 'tea time')  # unchanged

    def test_string_method_missing(self):
        with self.assertRaises(AttributeError):
            nd.new('tea').no_such_method

    def test_non_map_attribute_missing(self):
        for obj in [nd.new([1]), nd.Object(5), nd.Object(1.5), nd.Object(True), nd.Object(None)]:
            with self.assertRaises(AttributeError):
                obj.foo
            self.assertFalse(hasattr(obj, 'foo'))

    def test_map_attribute_missing(self):
        obj = nd.new({'a': 1})
        self.assertEqual(obj.a, 1)
        self.assertIsNone(obj.foo)

    def test_string_percent_format(self):
        self.assertEqual(nd.new('tea%d') % 5, 'tea5')
        self.assertEqual(nd.new('%s-%s') % ('a', 'b'), 'a-b')
        self.assertEqual(nd.new('%s') % nd.new('x'), 'x')
        self.assertEqual(nd.new('%d') % nd.Object(7), '7')
        self.assertEqual('a%sb' % nd.new('x'), 'axb')
        with self.assertRaises(TypeError):
            nd.new('%d %d') % 1

    def test_string_percent_format_inplace(self):
        obj = nd.new({'s': 'tea%d'})
        obj.s %= 5
        self.assertEqual(obj.s, 'tea5')

    def test_format_spec(self):
        obj = nd.new('tea')
        self.assertEqual(f'{obj:>5}', '  tea')
        self.assertEqual(format(obj, '^7'), '  tea  ')
        self.assertEqual(f'{obj}', 'tea')
        self.assertEqual(f'{nd.Object(3.14159):.2f}', '3.14')
        self.assertEqual(f'{nd.Object(42):05d}', '00042')

    def test_string_repeat(self):
        obj = nd.new('tea')
        self.assertEqual(obj * 2, 'teatea')
        self.assertEqual(2 * obj, 'teatea')
        self.assertEqual(obj * nd.Object(2), 'teatea')
        self.assertEqual(nd.Object(2) * obj, 'teatea')
        self.assertEqual(obj * 0, '')
        self.assertEqual(obj * -1, '')
        self.assertEqual(type(obj * 2), str)
        with self.assertRaises(TypeError):
            obj * 'x'

    def test_list_repeat(self):
        obj = nd.new([1, 2])
        self.assertEqual(obj * 2, [1, 2, 1, 2])
        self.assertEqual(2 * obj, [1, 2, 1, 2])
        self.assertEqual(obj * -1, [])

    def test_string_repeat_inplace(self):
        obj = nd.new('tea')
        obj *= 2
        self.assertEqual(obj, 'teatea')

    def test_float_remainder_inplace(self):
        obj = nd.Object(7.5)
        obj %= 2.0
        self.assertEqual(obj, 1.5)

    def test_string_slice(self):
        obj = nd.new('0123456789')
        self.assertEqual(obj[:3], '012')
        self.assertEqual(obj[:5:2], '024')
        self.assertEqual(obj[::-1], '9876543210')
        self.assertEqual(obj[:-2], '01234567')

    def test_string_slice_replace(self):
        obj = nd.new('0123456789')
        obj[::2] = 'xx'
        self.assertEqual(obj, 'x1x3579')
        obj = nd.new('0123456789')
        obj[::2] = 'x' * 10
        self.assertEqual(obj, 'x1x3x5x7x9')
        obj = nd.new('0123456789')
        obj[::3] = ''
        self.assertEqual(obj, '124578')
        obj[::] = ''
        self.assertEqual(obj, '')
        
    def test_string_len(self):
        self.assertEqual(len(nd.new('foo')), 3)

    def test_len_non_container(self):
        for example in [None, True, 5, 3.14]:
            with self.assertRaises(TypeError):
                len(nd.Object(example))
        
    def test_string_to_native(self):
        obj = nd.Object("teatime")
        s = nd.native(obj)
        self.assertIsInstance(s, str)
        self.assertEqual(s[:3], "tea")

    def test_float_arith(self):
        x, y = nd.Object(7.0), nd.Object(3.0)
        # avoid testing richcompare, here
        self.assertEqual(x + y, 10.0)
        self.assertEqual(x - y, 4.0)
        self.assertEqual(x * y, 21.0)
        self.assertEqual(x / y, nd.native(x) / nd.native(y))
        self.assertEqual(x // y, 2.0)
        self.assertEqual(x % y, 1.0)
        q, m = divmod(x, y)
        self.assertEqual(q, 2.0)
        self.assertEqual(m, 1.0)
        self.assertEqual(x ** y, nd.native(x) ** nd.native(y))
        self.assertEqual(-x, -7.0)
        self.assertEqual(+x, 7.0)

    def test_list_len(self):
        self.assertEqual(len(nd.Object([1, 2, 3])), 3)
            
    def test_list_subscript(self):
        list = nd.Object([1, 2, 3])
        self.assertEqual((list[0], list[1], list[2]), (1, 2, 3))
        self.assertEqual(list[:2], [1, 2])
        self.assertEqual(list[:-1], [1, 2])
        self.assertEqual(list[1:], [2, 3])
        self.assertEqual(list[-1:], [3])
        self.assertEqual(list[::2], [1, 3])
        self.assertEqual(list[:], [1, 2, 3])
        self.assertEqual(list[::], [1, 2, 3])
        self.assertEqual(list[-1::-1], [3, 2, 1])
        self.assertEqual(list[-1:-1:-1], [])
        
    def test_list_iter(self):
        list = nd.Object([1, 2, 3])
        it = iter(list)
        self.assertEqual(next(it), 1)
        self.assertEqual(next(it), 2)
        self.assertEqual(next(it), 3)

    def test_list_with_opaque(self):
        class X:
            pass
        x = X()
        list = nd.Object([x, x])
        self.assertIs(list[0], x)
        self.assertIs(list[1], x)

    def test_list_add(self):
        list = nd.new([1, 2, 3])
        self.assertEqual(list + [4, 5], [1, 2, 3, 4, 5])
        list = nd.new([1, 2, 3])
        self.assertEqual([4, 5] + list, [4, 5, 1, 2, 3])

    def test_list_add_inplace(self):
        list = nd.new([1, 2, 3])
        list += [4, 5]
        self.assertEqual(list, [1, 2, 3, 4, 5])

    def test_list_repeat_inplace(self):
        list = nd.new([{}, []])
        list *= 3
        self.assertEqual(list, [{}, [], {}, [], {}, []])
        for i in range(len(list)):
            self.assertEqual(nd.id(nd.parent(list[i])), nd.id(list))
            self.assertEqual(nd.path(list[i]), f'[{i}]')
        list[0]['k'] = 1
        self.assertEqual(list[2], {})
        list *= 0
        self.assertEqual(list, [])

    def test_list_del_subscript(self):
        list = nd.Object(['X', 'Y'])
        del list[1]
        self.assertEqual(len(list), 1)
        self.assertEqual(list[0], 'X')

    def test_list_slice_assign_python_list(self):
        for slice_, indices in ((slice(0, 1), (0, 1)), (slice(0, 4, 2), (0, 2))):
            list = nd.Object([0, 1, 2, 3])
            list[slice_] = [[], {}]
            for i in indices:
                self.assertEqual(nd.id(nd.parent(list[i])), nd.id(list))
                self.assertEqual(nd.path(list[i]), f'[{i}]')

    def test_list_slice_assign_nodel_object(self):
        list = nd.Object([0])
        other = nd.Object([{}, {}])
        list[0:1] = other
        self.assertEqual(nd.id(nd.parent(list[0])), nd.id(list))
        self.assertEqual(nd.id(nd.parent(other[0])), nd.id(other))
        other[0]['k'] = 1
        self.assertEqual(list[0], {})

    def test_map_len(self):
        self.assertEqual(len(nd.Object({'x': 1, 'y': 2, 'z': 3})), 3)
        
    def test_map_subscript(self):
        map = nd.Object({'x': 1, 'y': 2, 'z': 3})
        self.assertEqual(map['x'], 1)
        self.assertEqual(map['y'], 2)
        self.assertEqual(map['z'], 3)
        
    @unittest.expectedFailure
    def test_map_object_subscript(self):
        map = nd.Object({'x': 1, 'y': 2, 'z': 3})
        self.assertEqual(map[nd.Object('z')], 3)
        
    def test_map_attr_subscript(self):
        map = nd.Object({'x': 1, 'y': 2, 'z': 3})
        self.assertEqual(map.x, 1)
        self.assertEqual(map.y, 2)
        self.assertEqual(map.z, 3)
        
    def test_map_with_opaque(self):
        class X:
            pass
        x = X()
        map = nd.Object({'x': x})
        self.assertIs(map.x, x)

    def test_map_del_subscript(self):
        map = nd.Object({'x': 'X', 'y': 'Y'})
        del map['y']
        self.assertEqual(len(map), 1)
        self.assertEqual(map.x, 'X')
        self.assertFalse('y' in map)

    def test_map_del_attr(self):
        map = nd.Object({'x': 'X', 'y': 'Y'})
        del map.y
        self.assertEqual(len(map), 1)
        self.assertEqual(map.x, 'X')
        self.assertFalse('y' in map)
        
        
if __name__ == '__main__':
    unittest.main()
