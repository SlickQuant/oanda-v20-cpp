"""Shared C++ naming and formatting for generated sources."""
import os
from functools import lru_cache
from pathlib import Path
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
TOKEN = re.compile(
    r'(^[ \t]*\#.*?$|//[^\n]*|/\*.*?\*/|R"(?P<delimiter>[^\s()\\]{0,16})\(.*?\)(?P=delimiter)"|'
    r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\')|'
    r'slick::net::(?:HttpSession|HttpStream|Http)(?:::\w+)*|[A-Za-z_]\w*|::|->|\s+|.',
    re.MULTILINE | re.DOTALL,
)


def snake(name):
    return re.sub(r'(?<!^)(?=[A-Z][a-z])|(?<=[a-z0-9])(?=[A-Z])', '_', name).lower()


def rewrite_tokens(source, names):
    return ''.join(names.get(m.group(), m.group()) if m.group(1) is None else m.group() for m in TOKEN.finditer(source))


@lru_cache(maxsize=1)
def formatter():
    candidates = [os.environ.get('CLANG_FORMAT'), shutil.which('clang-format'),
                  'C:/Program Files/LLVM/bin/clang-format.exe']
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            version = subprocess.check_output([candidate, '--version'], text=True)
            if not re.search(r'version 20\.1\.8\b', version):
                raise SystemExit('Use clang-format 20.1.8 for reproducible generation (set CLANG_FORMAT)')
            return candidate
    raise SystemExit('clang-format 20.1.8 is required for generation; set CLANG_FORMAT or add it to PATH')


def format_cpp(source, path):
    return subprocess.check_output(
        [formatter(), '--style=file', '--assume-filename=' + str(ROOT / path)],
        input=source.encode('utf-8'), cwd=ROOT,
    ).decode('utf-8').replace('\r\n', '\n')
