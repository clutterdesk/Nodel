"""IPython tab completion of nodel map keys.

Importing this module in an IPython session registers a completion matcher that
completes the keys of nodel maps, both as attributes and as subscripts:

    In [1]: import nodel, nodel.ipython
    In [2]: obj = nodel.Object({'tea': 'Assam', 'cake': 'scone'})
    In [3]: obj.t<TAB>          ->  obj.tea
    In [4]: obj['c<TAB>         ->  obj['cake']

Keys that are not valid attribute names are offered after a ``.`` as subscripts:

    In [5]: obj = nodel.Object({'two words': 1})
    In [6]: obj.<TAB>           ->  obj['two words']

It can also be loaded as an IPython extension with ``%load_ext nodel.ipython``, or
added to ``c.InteractiveShellApp.extensions`` in an IPython profile.

Static analysis (Jedi) cannot know the keys of a nodel map, so the matcher evaluates
the expression preceding the ``.`` or ``[`` in the user namespace. Expressions that
contain function calls are not evaluated unless ``nodel.ipython.evaluate_calls`` is
set to True, because a call may have side effects.
"""

import ast
import keyword
import re

import nodel

__all__ = ['register', 'unregister', 'load_ipython_extension', 'unload_ipython_extension',
           'evaluate_calls']

#: When True, expressions containing function calls are evaluated to find completions.
evaluate_calls = False

_IDENTIFIER = 'nodel.ipython.key_matcher'
_SUBSCRIPT_IDENTIFIER = 'nodel.ipython.subscript_matcher'

# <expr>.<partial attribute>
_ATTR_RE = re.compile(r'^(?P<prefix>.*)\.(?P<partial>[^\W\d]\w*)?$', re.DOTALL)

# <expr>[<quote><partial key>  or  <expr>[
_ITEM_RE = re.compile(r'''^(?P<prefix>.*)\[\s*(?:(?P<quote>['"])(?P<partial>[^'"\\]*))?$''',
                      re.DOTALL)


def _skip_string_backward(s, k):
    """Return the index of the quote opening the string literal that closes at index k."""
    quote = s[k]
    k -= 1
    while k >= 0:
        if s[k] == quote and (k == 0 or s[k - 1] != '\\'):
            return k
        k -= 1
    return -1


def _match_open_backward(s, k):
    """Return the index of the bracket matching the closing bracket at index k."""
    pairs = {')': '(', ']': '['}
    stack = [s[k]]
    k -= 1
    while k >= 0:
        c = s[k]
        if c in '\'"':
            k = _skip_string_backward(s, k)
            if k < 0: return -1
        elif c in pairs:
            stack.append(c)
        elif c in '([':
            if pairs[stack.pop()] != c: return -1
            if not stack: return k
        k -= 1
    return -1


def _trailing_expr(s):
    """Return the expression at the end of s, such as ``a.b['c'][0].d``, or None."""
    i = len(s)
    while i > 0:
        c = s[i - 1]
        if c.isalnum() or c in '_.':
            i -= 1
        elif c in ')]':
            i = _match_open_backward(s, i - 1)
            if i < 0: return None
        else:
            break

    expr = s[i:]
    if not expr or expr[0] == '.' or expr[0].isdigit():
        return None

    try:
        tree = ast.parse(expr, mode='eval')
    except SyntaxError:
        return None

    if not evaluate_calls and any(isinstance(node, ast.Call) for node in ast.walk(tree)):
        return None

    return expr


def _evaluate_map(shell, prefix):
    """Evaluate the expression at the end of prefix and return it, if it is a nodel map."""
    expr = _trailing_expr(prefix)
    if expr is None: return None
    try:
        obj = eval(expr, shell.user_global_ns, shell.user_ns)
    except Exception:
        return None
    return obj if nodel.is_map(obj) else None


def _sorted(names, limit):
    names = sorted(names)
    return names if limit is None else names[:limit]


def _str_keys(obj, partial):
    return [key for key in nodel.iter_keys(obj) if isinstance(key, str) and key.startswith(partial)]


def _key_completions(obj, partial, limit):
    return _sorted(_str_keys(obj, partial), limit)


def _is_attr_name(key):
    return key.isidentifier() and not keyword.iskeyword(key)


def _attr_completions(obj, partial, limit):
    names = {key for key in _str_keys(obj, partial) if _is_attr_name(key)}
    names.update(name for name in dir(obj)
                 if name.startswith(partial) and (partial or not name.startswith('_')))
    return _sorted(names, limit)


def _non_attr_keys(obj, partial, limit):
    return _sorted((key for key in _str_keys(obj, partial) if not _is_attr_name(key)), limit)


def _item_completion(key, quote, suffix):
    if quote is None:
        text = repr(key)
        closing = ']'
    else:
        text = key.replace('\\', '\\\\').replace(quote, '\\' + quote)
        closing = quote + ']'

    # don't duplicate closing characters that are already after the cursor
    if suffix.startswith(closing):
        closing = ''
    elif closing.endswith(']') and suffix.startswith(']'):
        closing = closing[:-1]

    return text + closing


def _make_matchers(shell):
    """Return the matchers that complete nodel map keys.

    The key matcher completes subscripts and attribute names. The subscript matcher
    completes keys that are not valid attribute names after a ``.`` by replacing the
    ``.`` with a subscript, as in ``obj.<TAB>`` -> ``obj['two words']``. It is a
    separate matcher because a matcher's completions all replace the same text.
    """
    from IPython.core.completer import SimpleCompletion

    def none():
        return {'completions': [], 'suppress': False}

    def key_matcher(context):
        before = context.text_until_cursor
        after = context.line_with_cursor[context.cursor_position:]
        try:
            m = _ITEM_RE.match(before)
            if m:
                obj = _evaluate_map(shell, m['prefix'])
                if obj is None: return none()
                quote = m['quote']
                partial = m['partial'] or ''
                keys = _key_completions(obj, partial, context.limit)
                return {
                    'completions': [SimpleCompletion(_item_completion(key, quote, after), type='key')
                                    for key in keys],
                    'matched_fragment': partial if quote else '',
                    'suppress': bool(keys),
                    'ordered': True,
                }

            m = _ATTR_RE.match(before)
            if m:
                obj = _evaluate_map(shell, m['prefix'])
                if obj is None: return none()
                partial = m['partial'] or ''
                names = _attr_completions(obj, partial, context.limit)
                return {
                    'completions': [SimpleCompletion(name, type='key') for name in names],
                    'matched_fragment': partial,
                    'suppress': bool(names),
                    'do_not_suppress': {_SUBSCRIPT_IDENTIFIER},
                    'ordered': True,
                }
        except Exception:
            pass
        return none()

    def subscript_matcher(context):
        before = context.text_until_cursor
        after = context.line_with_cursor[context.cursor_position:]
        try:
            m = _ATTR_RE.match(before)
            if m:
                obj = _evaluate_map(shell, m['prefix'])
                if obj is None: return none()
                partial = m['partial'] or ''
                keys = _non_attr_keys(obj, partial, context.limit)
                return {
                    'completions': [SimpleCompletion('[' + _item_completion(key, None, after), type='key')
                                    for key in keys],
                    'matched_fragment': '.' + partial,
                    'suppress': bool(keys),
                    'do_not_suppress': {_IDENTIFIER},
                    'ordered': True,
                }
        except Exception:
            pass
        return none()

    key_matcher.matcher_api_version = 2
    key_matcher.matcher_priority = 1
    key_matcher.matcher_identifier = _IDENTIFIER

    subscript_matcher.matcher_api_version = 2
    subscript_matcher.matcher_priority = 0.9
    subscript_matcher.matcher_identifier = _SUBSCRIPT_IDENTIFIER

    return [key_matcher, subscript_matcher]


def _registered(shell):
    return [m for m in shell.Completer.custom_matchers
            if getattr(m, 'matcher_identifier', None) in (_IDENTIFIER, _SUBSCRIPT_IDENTIFIER)]


def register(shell=None):
    """Register the nodel key matcher with an IPython shell (default: the running shell).

    Returns True, if the matcher is registered, or False, if there is no IPython shell.
    """
    if shell is None:
        try:
            from IPython import get_ipython
        except ImportError:
            return False
        shell = get_ipython()
        if shell is None:
            return False

    if not _registered(shell):
        shell.Completer.custom_matchers[0:0] = _make_matchers(shell)
    return True


def unregister(shell=None):
    """Remove the nodel key matcher from an IPython shell (default: the running shell)."""
    if shell is None:
        from IPython import get_ipython
        shell = get_ipython()
        if shell is None:
            return
    for matcher in _registered(shell):
        shell.Completer.custom_matchers.remove(matcher)


def load_ipython_extension(shell):
    register(shell)


def unload_ipython_extension(shell):
    unregister(shell)


register()
