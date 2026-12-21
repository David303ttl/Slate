# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Fail-closed source checks for the current production language boundary."""

from pathlib import Path
from functools import lru_cache
import re

from slate_tools.common.paths import ROOT
from slate_tools.build.source_tokens import NUMBER, LITERALS, without_comments

FORBIDDEN = (
    (r"\b(malloc|calloc|realloc|free|aligned_alloc|alloca|strdup|strndup|asprintf|vasprintf|new|delete|throw|try|catch|dynamic_cast|typeid)\b", "allocation/exceptions/RTTI"),
    (r"\b__builtin_(?:alloca(?:_with_align(?:_and_max)?)?|malloc|calloc|realloc|free)\b", "allocation/exceptions/RTTI"),
    (r"#\s*include\s*[<\"](vector|map|unordered_map|list|deque|set|unordered_set|string|iostream|sstream|thread|mutex|memory_resource)[>\"]", "allocating runtime"),
    (r"\b(\w*oversampl\w*|\w*decimat\w*|\w*substeps?\w*|internal_sample_rate|upsampl\w*|downsampl\w*)\b", "non-native DSP rate"),
    (r"\b(?:sample_rate(?:_hz)?|processing_rate(?:_hz)?)\s*\*", "non-native DSP rate multiplication"),
    (r"\bvirtual\b", "unreviewed virtual dispatch"),
)
SOURCE_SUFFIXES = {".c", ".cpp", ".h", ".def"}
LARGE_LAYOUT_BYTES = 4096
CORE_REGISTER_START_ADDRESS = 0xE0000000
CORE_REGISTER_END_ADDRESS = 0xE0100000
PERIPHERAL_REGISTER_RANGES = ((0x40000000, 0x40030000), (0x40040000, 0x40070000), (0x50000000, 0x50040000))
CONSTANT_DECLARATION = re.compile(r'\b(?:constexpr|(?:static\s+)?const)\s+[\w:]+(?:\s+const)?\s*[*&]?\s*(\w+)\s*(?:\[[^;{}]*\])?\s*=')
SIGNED_MULTIPLY_HEADER = Path('firmware/platform/signed_multiply.h')
REGISTER_ONLY_SMMLA = re.compile(
    r'\b__asm__\("smmla %0, %1, %2, %3"\s*:\s*"=r"\(result\)\s*:\s*'
    r'"r"\(left\),\s*"r"\(right\),\s*"r"\(accumulator\)\);')


def statements(code):
    """Yield declaration/control prefixes with lexical scopes, excluding directives."""
    code = re.sub(r'^\s*#.*$', '', code, flags=re.M)
    scopes = []
    start = 0
    for match in re.finditer(r'[{};]', code):
        prefix = code[start:match.start()].strip()
        delimiter = match[0]
        yield prefix, delimiter, tuple(scopes)
        if delimiter == '{':
            namespace = re.search(r'\bnamespace\s*([\w:]*)\s*$', prefix)
            if namespace:
                scopes.append(('namespace', namespace[1] or '<anonymous>'))
            elif re.search(r'\benum\b', prefix):
                scopes.append(('enum', ''))
            elif re.search(r'\b(?:struct|class|union)\s+\w+[^()]*$', prefix):
                scopes.append(('type', prefix.split()[1]))
            elif '=' in prefix or (scopes and scopes[-1][0] == 'initializer'):
                scopes.append(('initializer', ''))
            else:
                scopes.append(('block', ''))
        elif delimiter == '}' and scopes:
            scopes.pop()
        start = match.end()


def constant_owners(code):
    for prefix, _, scopes in statements(code):
        if any(kind in {'block', 'initializer', 'enum'} for kind, _ in scopes):
            continue
        for declaration in CONSTANT_DECLARATION.finditer(prefix):
            before = prefix[:declaration.start()]
            if before.count('(') > before.count(')'):
                continue
            namespace = '::'.join(name for kind, name in scopes if kind in {'namespace', 'type'})
            yield namespace + '::' + declaration[1]


def inspect_mutable_state(path, code):
    for prefix, delimiter, scopes in statements(code):
        if not prefix or any(kind in {'type', 'enum', 'initializer'} for kind, _ in scopes):
            continue
        if delimiter == '{' and re.fullmatch(r'(?:struct|class|union)\s+\w+(?:\s*:[^{}]+)?', prefix):
            continue
        # A declaration needs a type and object name; expressions/returns are not objects.
        declaration = re.match(r'(?:(?:static|const|volatile|constexpr)\s+)*(?:[\w:]+)\s*([*&]\s*(?:const\s+)?)?\s+(\w+)\s*(?:[=\[{;]|$)', prefix)
        pointer = re.match(r'(?:(?:static|const|volatile|constexpr)\s+)*[\w:]+\s*([*&]\s*(?:const\s+)?)(\w+)\s*(?:[=\[{;]|$)', prefix)
        declaration = pointer or declaration
        if not declaration or prefix.startswith(('return ', 'using ', 'typedef ', 'extern ')):
            continue
        anonymous = any(kind == 'namespace' and name == '<anonymous>' for kind, name in scopes) and not any(kind == 'block' for kind, _ in scopes)
        persistent = bool(re.match(r'static\b', prefix)) or anonymous
        is_pointer = declaration[1] is not None
        immutable = bool(re.search(r'\bconstexpr\b', prefix)) or (bool(re.search(r'\bconst\b', declaration[1])) if is_pointer else bool(re.search(r'\bconst\b', prefix)))
        if persistent and not immutable:
            raise RuntimeError(f'{path}: hidden static mutable state: {prefix}')


def integer_literal(token):
    token = token.replace("'", "").rstrip("uUlL")
    try:
        return int(token, 0) if token.lower().startswith(("0x", "0b")) else int(token, 8 if len(token) > 1 and token.startswith("0") else 10)
    except ValueError:
        return None


def inspect_constants(path, code):
    # Remove only constant declarations, not functions or adjacent statements.
    declarations = r"\b(?:constexpr|static\s+const)\s+[\w:]+(?:\s+const)?\s+\w+\s*=\s*[^;{}]+;"
    code = re.sub(declarations, "", code)
    # Named compile-time numeric arrays (algorithm tables) contain no executable expressions.
    arrays = r"\bconstexpr\s+[\w:]+\s+\w+\s*\[[\w: +*/()-]+\]\s*=\s*\{([^{}]*)\};"
    def numeric_array(match):
        remainder = NUMBER.sub('', match[1])
        return '' if re.fullmatch(r'[\s,+-]*', remainder) else match[0]
    code = re.sub(arrays, numeric_array, code)
    code = re.sub(r"^\s*#\s*define\s+\w+\s+[^;{}\n]+$", "", code, flags=re.M)
    code = re.sub(r'\benum(?:\s+class)?(?:\s+\w+)?(?:\s*:\s*[\w:]+)?\s*\{[^{}]*\}', '', code)
    for match in NUMBER.finditer(code):
        literal = match[0].rstrip("uUlL") if match[0].lower().startswith("0x") else re.sub(r"[uUlLfF]+$", "", match[0])
        if literal not in {"0", "1"}:
            raise RuntimeError(f"{path}: unexplained numeric literal {match[0]}")


def inspect_fp64(path, code):
    """Production source uses binary32 and integer arithmetic exclusively."""
    if re.search(r'\b(?:double|_(?:Float|Decimal)\d+x?|__(?:float\d+|ibm128))\b|'
                 r'\b(?:__)?mode(?:__)?\s*\(\s*(?:__)?(?:DF|TF|XF|DC|TC|XC)(?:__)?\s*\)', code):
        raise RuntimeError(f'{path}: forbidden FP64 type')
    for match in NUMBER.finditer(code):
        token = match[0].replace("'", '').lower()
        floating = '.' in token or ('p' in token if token.startswith('0x') else 'e' in token)
        if floating and not token.endswith('f'):
            raise RuntimeError(f'{path}: forbidden FP64 literal {match[0]}')


@lru_cache(maxsize=None)
def inspect_source(path: Path, source: str) -> None:
    uncommented = without_comments(source)
    code = re.sub(LITERALS, '""', uncommented)
    inspect_fp64(path, code)
    if '##' in code or re.search(r'\\[uU][0-9a-fA-F]{4}', code):
        raise RuntimeError(f'{path}: unsupported preprocessor token construction')
    if path != Path('firmware/platform/registers.h'):
        for match in NUMBER.finditer(code):
            value = integer_literal(match[0])
            if value is not None and (CORE_REGISTER_START_ADDRESS <= value < CORE_REGISTER_END_ADDRESS or
                                      any(start <= value < end for start, end in PERIPHERAL_REGISTER_RANGES)):
                raise RuntimeError(f'{path}: shared register address outside register owner')
    if 'platform' in path.parts and path.name != 'board_pins.h' and re.search(
            r'^\s*#\s*define\s+SLATE_\w*_(?:PIN|GPIO_PORT|GPIO_CLOCKS)\s', code, re.M):
        raise RuntimeError(f'{path}: board pin outside pin owner')
    if "generated" not in path.parts:
        inspect_mutable_state(path, code)
        inspect_constants(path, code)
        if re.search(r"#\s*define\s+SLATE_(?:LAYOUT|PARAMETER|APPLICATION)_", code):
            raise RuntimeError(f"{path}: duplicate generated authority")
    for pattern, rule in FORBIDDEN:
        checked = uncommented if rule == "allocating runtime" else code
        if rule == "allocation/exceptions/RTTI":
            checked = re.sub(r'^\s*#\s*include\s*<new>\s*$', '', checked, flags=re.M)
            # Explicit single-object lifetime in caller-owned storage. Arrays,
            # allocating expressions and operator definitions remain forbidden.
            checked = re.sub(r'\bnew\s*\(\s*[A-Za-z_]\w*\s*\)\s+'
                             r'(?:[A-Za-z_]\w*::)*[A-Za-z_]\w*(?=\s*(?:\{|;))',
                             'construct_in_place', checked)
        if re.search(pattern, checked, re.I):
            raise RuntimeError(f"{path}: forbidden {rule}")
    if "generated" not in path.parts and re.search(r"\bstatic\s+(?!const(?:expr)?\b)[\w:<>]+\s+\w+\s*[={]", code):
        raise RuntimeError(f"{path}: hidden static mutable state or dynamic initialization")
    if "generated" not in path.parts and re.search(
            r"^(?!(?:extern|typedef|using|return)\b)(?:static\s+)?(?:const\s+)?[\w:<>]+\s+\w+\s*=\s*[\w:]+\s*\(", code, re.M):
        raise RuntimeError(f"{path}: dynamic initialization requires explicit initialization")
    if "platform" not in path.parts and re.search(r"#\s*include\s*[<\"][^>\"]*(stm32|cmsis|core_cm|system_stm32)", uncommented, re.I):
        raise RuntimeError(f"{path}: device header outside platform")
    if "platform" not in path.parts and re.search(r"\b(?:__asm__|asm)\b", code):
        raise RuntimeError(f"{path}: target assembly outside platform")
    if path.suffix == ".c" and "platform" not in path.parts:
        raise RuntimeError(f"{path}: application/service logic must be C++17")
    if path.suffix == ".cpp" and "platform" in path.parts:
        raise RuntimeError(f"{path}: startup/device boundary must be C11")


def check(root=ROOT) -> None:
    root = root.resolve()
    for template in sorted((root / 'tools/slate_tools/generation/templates').glob('*.in')):
        code = re.sub(LITERALS, '""', without_comments(template.read_text(encoding='utf-8')))
        inspect_fp64(template.relative_to(root), code)
    sources = sorted((root / "firmware").rglob("*"))
    source_text = {path: path.read_text(encoding="utf-8") for path in sources
                   if path.is_file() and path.suffix in SOURCE_SUFFIXES}
    uncommented = {path: without_comments(content) for path, content in source_text.items()}
    headers = {p.resolve(): p for p in sources if p.suffix in {".h", ".def"}}
    graph, owners = {}, {}
    generated_macros = {name for p in headers if "generated" in p.relative_to(root).parts
                        for name in re.findall(r"^\s*#\s*define\s+(\w+)", source_text[headers[p]], re.M)}
    generated_constants = {name for p in headers if 'generated' in p.relative_to(root).parts
                           for name in constant_owners(re.sub(LITERALS, '""', uncommented[headers[p]]))}
    canonical, canonical_sizes = set(), set()
    target = root / "firmware/generated/target/memory_layout.h"
    if target.exists():
        for name, value in re.findall(r'^#define\s+(\w+)\s+([^\n]+)', target.read_text(encoding='utf-8'), re.M):
            if 'ADDRESS' in name or name.endswith('_SIZE_BYTES'):
                destination = canonical if 'ADDRESS' in name else canonical_sizes
                destination.update(integer_literal(m[0]) for m in NUMBER.finditer(value)
                                 if integer_literal(m[0]) is not None and integer_literal(m[0]) >= LARGE_LAYOUT_BYTES)

    for path in sources:
        if not path.is_file() or path.name == ".gitkeep":
            continue
        if path.suffix not in SOURCE_SUFFIXES:
            if path.suffix not in {".ld", ".json"}:
                raise RuntimeError(f"{path}: unsupported production source format")
            continue
        source = source_text[path]
        inspect_source(path.relative_to(root), source)
        code = re.sub(LITERALS, '""', uncommented[path])
        if "generated" not in path.relative_to(root).parts:
            for match in NUMBER.finditer(code):
                line = code[code.rfind('\n', 0, match.start()) + 1:match.start()]
                allocation = bool(re.search(r'\b\w*(?:bytes|size|capacity|buffer|length)\w*\b|\[\s*$', line, re.I))
                if integer_literal(match[0]) in canonical or (allocation and integer_literal(match[0]) in canonical_sizes):
                    raise RuntimeError(f"{path}: copied generated layout value {match[0]}")
            declarations = re.findall(r"^\s*#\s*define\s+(\w+)\s+[^\n]+", code, re.M) + list(constant_owners(code))
            for declaration in declarations:
                name = declaration
                if name in generated_macros or name in generated_constants:
                    raise RuntimeError(f"{path}: duplicate generated authority {name}")
                if name in owners:
                    raise RuntimeError(f"{path}: duplicate constant owner {name}: {owners[name]}")
                owners[name] = path
        if re.search(r'^\s*#\s*include\s+(?![<"\s])', uncommented[path], re.M):
            raise RuntimeError(f"{path}: unsupported macro include")
        dependencies = []
        for delimiter, name in re.findall(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', uncommented[path], re.M):
            relative = (path.parent / name).resolve()
            candidates = [relative] if delimiter == '"' and relative in headers else [p for p in headers if p.as_posix().endswith('/' + name)]
            if not candidates and delimiter == '<':
                continue
            if len(candidates) != 1:
                raise RuntimeError(f"{path}: unresolved or ambiguous local include {name}")
            dependencies.append(candidates[0])
        graph[path.resolve()] = dependencies
    device_headers = set()
    for resolved, path in headers.items():
        header_source = uncommented[path]
        if path.relative_to(root) == SIGNED_MULTIPLY_HEADER:
            header_source = REGISTER_ONLY_SMMLA.sub('', header_source)
        if re.search(r'#\s*include\s*[<"][^>"]*(stm32|cmsis|core_cm|system_stm32)|'
                     r'\bSLATE_REGISTER\b|\b(?:__asm__|asm)\b', header_source, re.I):
            device_headers.add(resolved)

    visiting, traits = set(), {}

    def analyze(path):
        if path in visiting:
            raise RuntimeError(f"{path}: cyclic production dependency")
        if path in traits:
            return traits[path]
        visiting.add(path)
        parts = path.relative_to(root).parts
        result = [path if 'application' in parts else None,
                  path if 'engines' in parts else None,
                  path if path in device_headers else None]
        for dependency in graph.get(path, []):
            child = analyze(dependency)
            for index, witness in enumerate(child):
                if result[index] is None:
                    result[index] = witness
        visiting.remove(path)
        traits[path] = tuple(result)
        return traits[path]

    for path in graph:
        analyze(path)

    def dependency_trait(origin, index):
        return next((analyze(dependency)[index] for dependency in graph[origin]
                     if analyze(dependency)[index] is not None), None)

    for origin in graph:
        origin_parts = origin.relative_to(root).parts
        application = dependency_trait(origin, 0)
        if 'generated' in origin_parts and application is not None:
            raise RuntimeError(f'{origin}: generated metadata depends on application implementation')
        if {'platform', 'common'} & set(origin_parts) and application is not None:
            raise RuntimeError(f'{origin}: lower layer depends on application implementation')
        if 'core' in origin_parts and dependency_trait(origin, 1) is not None:
            raise RuntimeError(f'{origin}: shared core depends on engine implementation')
        if 'platform' not in origin_parts and dependency_trait(origin, 2) is not None:
            raise RuntimeError(f"{origin}: transitive device header outside platform")
    print("PASS production source language/runtime/rate/dependency checks")
