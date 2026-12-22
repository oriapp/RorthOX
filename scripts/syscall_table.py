"""Read and validate include/rorthox/syscalls.tbl (gen-syscalls.py and abi_lock.py use it)."""
import re

IDENT = r'[A-Za-z_][A-Za-z_0-9]*'
SCALAR = {'int', 'unsigned int', 'int32_t', 'uint32_t', 'size_t', 'char', 'int64_t', 'uint64_t'}
RESULT = {'void', 'int', 'uint32_t', 'void *'}
POINTER = re.compile(r'(?:const )?(?:void|char|int|uint32_t|struct ' + IDENT + r') __user \*')
SIGNATURE = re.compile(r'(.+?)\s*\((.*)\)\s*\Z')
ROW = re.compile(r'(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(.+)\Z')
# Promise bits are an ABI; abi.lock checks these bit numbers and names.
CATEGORIES = ('stdio', 'rpath', 'wpath', 'cpath', 'proc', 'tty', 'klog', 'debug')
ALWAYS_ALLOWED = {(9, 'exit'), (30, 'pledge')}
# A profile is all, none or the name of a Kconfig bool option (without CONFIG_).
OPTION = re.compile(r'[A-Z][A-Z0-9_]*')
# The most argument words a syscall can take; the kernel header passes it on as SYSCALL_MAX_ARGS.
MAX_ARGS = 6
# The bytes of one argument word (one register) on each architecture the generator knows.
WORD_BYTES = {'i686': 4, 'x86_64': 8}
# The scalars wider than a word on some architecture, with their bytes. On i686 each takes two
# words, low then high (the order of Linux i386); every other argument takes one. On x86_64 every
# argument is one word.
WIDE = {'int64_t': 8, 'uint64_t': 8}

# The values each scalar type can hold, for _In_range_.
LIMITS = {
    'int': (-2**31, 2**31 - 1), 'int32_t': (-2**31, 2**31 - 1), 'char': (-128, 127),
    'unsigned int': (0, 2**32 - 1), 'uint32_t': (0, 2**32 - 1), 'size_t': (0, 2**32 - 1),
    # The type table keeps range bounds as int64_t, so a uint64_t bound stops at INT64_MAX.
    'int64_t': (-2**63, 2**63 - 1), 'uint64_t': (0, 2**63 - 1),
}
# Names a range bound may use instead of a number.
CONSTANTS = {'INT32_MAX': 2**31 - 1, 'UINT32_MAX': 2**32 - 1}
# The annotations an argument may carry (FreeBSD syscalls.master, Microsoft SAL 2.0; _In_z_(N)
# and _Addr_ are RorthOX's own), each with the kind of argument it makes and what it takes:
# 'string' a byte count, 'length' a parameter name, 'range' two bounds, None nothing.
ANNOTATIONS = {
    '_In_z_': ('string', 'string'),
    '_In_reads_or_z_': ('string', 'string'),
    '_In_reads_bytes_': ('buf_in', 'length'),
    '_Out_writes_bytes_': ('buf_out', 'length'),
    '_Out_writes_z_': ('buf_out', 'length'),
    '_In_': ('obj_in', None),
    '_Out_': ('obj_out', None),
    '_Inout_': ('obj_inout', None),
    '_Addr_': ('addr', None),
    '_In_range_': (None, 'range'),
}
ANNOTATION = re.compile(r'(_[A-Za-z_]+_)(?:\(([^()]*)\))?\s+')
# Unsigned scalars, the only types a length parameter may have.
UNSIGNED = {'unsigned int', 'uint32_t', 'size_t'}
# The biggest kernel buffer a string row may ask for, with its NUL: one page.
STRING_MAX = 4096


def fail(line, reason):
    raise ValueError(f'syscalls.tbl:{line}: {reason}')


def split_args(raw, line):
    """Split at the commas outside parentheses (an annotation like _In_range_(0, 2) has one)."""
    args, depth, start = [], 0, 0
    for i, c in enumerate(raw):
        if c == '(':
            depth += 1
        elif c == ')':
            depth -= 1
            if depth < 0:
                fail(line, 'unbalanced parentheses')
        elif c == ',' and depth == 0:
            args.append(raw[start:i])
            start = i + 1
    if depth:
        fail(line, 'unbalanced parentheses')
    return args + [raw[start:]]


def number(text, line):
    text = text.strip()
    if text in CONSTANTS:
        return CONSTANTS[text]
    if not re.fullmatch(r'-?(?:0|[1-9][0-9]*|0x[0-9a-fA-F]+)', text):
        fail(line, f'invalid number {text}')
    return int(text, 0)


def annotations(arg, line):
    """Take the annotations off the front of one argument: [(name, operand)], the rest."""
    found = []
    while True:
        match = ANNOTATION.match(arg)
        if not match:
            return found, arg
        name, operand = match.groups()
        if name not in ANNOTATIONS:
            fail(line, f'unknown annotation {name}')
        if (operand is None) != (ANNOTATIONS[name][1] is None):
            fail(line, f'{name} needs an operand' if operand is None else f'{name} takes no operand')
        found.append((name, operand))
        arg = arg[match.end():]


def typed(params, notes, line):
    """The type facts of each argument from its type and annotations."""
    names = {name: kind for kind, name in params}
    facts = []
    for (kind, name), note in zip(params, notes):
        pointer = '__user' in kind
        fact = dict(name=name, kind=None, annotation='', length=None, max=None, cut=False,
                    nul=False, lo=None, hi=None)
        directions = [(a, operand) for a, operand in note if ANNOTATIONS[a][0]]
        ranges = [(a, operand) for a, operand in note if not ANNOTATIONS[a][0]]
        if pointer and len(directions) != 1:
            fail(line, f'user pointer {name} needs exactly one direction annotation')
        if not pointer and directions:
            fail(line, f'{directions[0][0]} on scalar argument {name}')
        if len(ranges) > 1 or (pointer and ranges):
            fail(line, f'_In_range_ is for one scalar argument, not {name}')
        fact['annotation'] = ' '.join(a + (f'({operand})' if operand is not None else '')
                                      for a, operand in note)
        if ranges:
            bounds = ranges[0][1].split(',')
            if len(bounds) != 2:
                fail(line, f'_In_range_ of {name} needs two bounds')
            lo, hi = (number(bound, line) for bound in bounds)
            low, high = LIMITS[kind]
            if not low <= lo <= hi <= high:
                fail(line, f'_In_range_ of {name} must satisfy {low} <= lo <= hi <= {high}')
            fact.update(lo=lo, hi=hi)
        if not pointer:
            fact['kind'] = {'int': 'int', 'int32_t': 'int', 'char': 'char', 'size_t': 'size',
                            'int64_t': 'int64', 'uint64_t': 'uint64'}.get(kind, 'uint')
            facts.append(fact)
            continue
        annotation, operand = directions[0]
        fact['kind'] = ANNOTATIONS[annotation][0]
        pointee = kind.replace('const ', '').replace(' __user *', '')
        if fact['kind'] == 'string':
            if kind != 'const char __user *':
                fail(line, f'{annotation} needs a const char __user * argument, not {name}')
            size = number(operand, line)
            if size < 1:
                fail(line, f'{annotation} of {name} needs a byte count of at least 1')
            # The kernel's buffer with the NUL: _In_z_(N) refuses a longer string,
            # _In_reads_or_z_(N) reads at most N bytes and cuts there.
            fact['cut'] = annotation == '_In_reads_or_z_'
            fact['max'] = size + 1 if fact['cut'] else size
            if fact['max'] > STRING_MAX:
                fail(line, f'{annotation} of {name} needs a buffer of at most {STRING_MAX} bytes')
        elif fact['kind'] in ('buf_in', 'buf_out'):
            if pointee not in ('void', 'char'):
                fail(line, f'{annotation} needs a void or char buffer, not {name}')
            length = operand.strip()
            if names.get(length) not in UNSIGNED:
                fail(line, f'{annotation} of {name} must name an unsigned scalar parameter')
            fact['length'] = [p for _, p in params].index(length)
            fact['nul'] = annotation == '_Out_writes_z_'
        elif fact['kind'] in ('obj_in', 'obj_out', 'obj_inout') and pointee in ('void', 'char'):
            # A char pointer is a string or a buffer, never one object of one byte.
            fail(line, f'{annotation} needs an object type, not {pointee}, for {name}')
        if annotation in ('_Out_writes_bytes_', '_Out_writes_z_', '_Out_', '_Inout_') and 'const ' in kind:
            fail(line, f'{annotation} on const argument {name}')
        facts.append(fact)
    return facts


def signature(text, line, arch):
    match = SIGNATURE.fullmatch(text)
    if not match:
        fail(line, 'invalid signature')
    result, raw = match.groups()
    result = ' '.join(result.split())
    if result not in RESULT:
        fail(line, f'type {result} is not one 32-bit word')
    if raw.strip() == 'void':
        return result, [], []
    args = split_args(raw, line)
    params, notes = [], []
    if len(args) > MAX_ARGS:
        fail(line, 'at most six argument words are supported')
    names = set()
    for arg in args:
        note, arg = annotations(' '.join(arg.split()), line)
        if '...' in arg or '[' in arg or ']' in arg or '(' in arg or ')' in arg:
            fail(line, 'variadic, array and function pointer arguments are not supported')
        match = re.fullmatch(r'(.+?)(?:\s*\*\s*|\s+)(%s)' % IDENT, arg)
        if not match:
            fail(line, f'invalid argument {arg}')
        name = match.group(2)
        if name in names:
            fail(line, f'duplicate parameter {name}')
        names.add(name)
        # The asterisk is part of the type, not of the parameter name.
        prefix = arg[:match.start(2)].strip()
        type_name = re.sub(r'\s*\*\s*$', ' *', prefix)
        type_name = ' '.join(type_name.split())
        if '*' in type_name and '__user' not in type_name:
            fail(line, 'pointer argument requires __user')
        if '__user' in type_name and '*' not in type_name:
            fail(line, '__user on a scalar argument')
        if type_name not in SCALAR and not POINTER.fullmatch(type_name):
            fail(line, f'type {type_name} is not a supported argument type')
        params.append((type_name, name))
        notes.append(note)
    facts = typed(params, notes, line)
    # Where each argument travels: its first word and its bytes (whole words).
    word_bytes, word = WORD_BYTES[arch], 0
    for (kind, _), fact in zip(params, facts):
        words = -(-WIDE.get(kind, word_bytes) // word_bytes)
        fact.update(word=word, bytes=words * word_bytes)
        word += words
    if word > MAX_ARGS:
        fail(line, 'at most six argument words are supported')
    return result, params, facts


def parse(table, options=None, arch='i686'):
    """The rows of table, sorted by number. With options (the Kconfig bool option names), a
    profile that is not all, none or one of them is an error. arch sets the word size."""
    if arch not in WORD_BYTES:
        raise ValueError(f'unknown architecture {arch}: the syscall table knows ' +
                         ', '.join(sorted(WORD_BYTES)))
    rows = []
    numbers, names, functions = set(), set(), set()
    description_allowed = False
    for line, text in enumerate(table.read_text().splitlines(), 1):
        if not text.strip() or text.lstrip().startswith('#'):
            description_allowed = False
            continue
        if text[0].isspace():
            if re.match(r'[0-9]+\s+[A-Za-z_][A-Za-z_0-9]*(?:\s|$)', text.lstrip()):
                fail(line, 'indented syscall row')
            if not description_allowed:
                fail(line, 'description without an immediately preceding row')
            rows[-1]['description'] = text.strip()
            description_allowed = False
            continue
        description_allowed = False
        match = ROW.fullmatch(text)
        if not match:
            fail(line, 'expected number name profile category function signature')
        nr, name, profile, category, function, sig = match.groups()
        if not re.fullmatch(r'0|[1-9][0-9]*', nr):
            fail(line, 'invalid syscall number')
        nr = int(nr)
        if nr in numbers:
            fail(line, f'duplicate number {nr}')
        numbers.add(nr)
        if (not re.fullmatch(r'[a-z][a-z0-9_]*', name)
                or name in {'count', 'vector'}
                or f'SYSCALL_{name.upper()}' in names):
            fail(line, f'invalid, reserved or duplicate name {name}')
        names.add(f'SYSCALL_{name.upper()}')
        if function != '-':
            if not re.fullmatch(IDENT, function) or function in functions:
                fail(line, f'invalid or duplicate user function {function}')
            functions.add(function)
        if profile not in ('all', 'none') and (not OPTION.fullmatch(profile)
                                               or options is not None and profile not in options):
            fail(line, f'unknown profile {profile}')
        if category == '-' and (nr, name) not in ALWAYS_ALLOWED:
            fail(line, f'category - is reserved for exit (9) and pledge (30): {nr} {name}')
        if category != '-' and category not in CATEGORIES:
            fail(line, f'unknown category {category} for {nr} {name}')
        if (nr, name) in ALWAYS_ALLOWED and category != '-':
            fail(line, f'{nr} {name} must use category -')
        result, params, facts = signature(sig, line, arch)
        rows.append(dict(nr=nr, name=name, line=line, profile=profile, category=category, function=function,
                         result=result, params=params, types=facts, description='',
                         nwords=sum(fact['bytes'] for fact in facts) // WORD_BYTES[arch]))
        description_allowed = True
    if not rows:
        fail(1, 'empty table')
    for nr in range(len(rows)):
        if nr not in numbers:
            fail(rows[-1]['line'], f'missing syscall number {nr}')
    return sorted(rows, key=lambda row: row['nr'])
