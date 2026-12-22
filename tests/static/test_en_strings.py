"""Check product localization keys and the generated macOS strings table."""
from functools import cache
import json
from pathlib import Path
import re
import runpy
import shutil
import subprocess
from textwrap import dedent
import warnings

ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "ui/shared/i18n/strings.py"
GENERATOR = runpy.run_path(str(TOOL))
ARGUMENT = GENERATOR["ARGUMENT"]
SPEC = re.compile(r"%(?:(\d+)\$)?((?:ll|l|h)?[@dDuUxXoOfeEgGcCsSpaA])")
MAC_TOKEN = re.compile(rf"%%|{SPEC.pattern}")


def unique_keys(pairs):
    result = dict(pairs)
    assert len(result) == len(pairs), "duplicate translation key"
    return result


def specifiers(text):
    arguments = (match.groups() for match in MAC_TOKEN.finditer(text) if match[2])
    return {
        (int(position) if position else index, kind)
        for index, (position, kind) in enumerate(arguments, 1)
    }


def test_every_translation_takes_the_arguments_of_its_source():
    dictionary = json.loads(
        TOOL.with_name("en.json").read_text(encoding="utf-8"),
        object_pairs_hook=unique_keys,
    )
    for ja, entry in dictionary.items():
        en = entry if isinstance(entry, str) else entry["text"]
        assert set(ARGUMENT.findall(ja)) == set(ARGUMENT.findall(en)), ja
        if isinstance(entry, dict):
            assert ARGUMENT.findall(ja) == [str(i) for i in range(len(entry["mac"]))], ja
            assert all(SPEC.fullmatch("%" + kind) for kind in entry["mac"]), ja

    table = GENERATOR["mac_strings"](dictionary)
    # A reordered integer must not be read as an object by Swift.
    wrong = {ja: en for ja, en in table.items() if specifiers(ja) != specifiers(en)}
    assert not wrong


def test_escaped_percent_does_not_consume_a_mac_argument():
    table = GENERATOR["mac_strings"]({"結果 {0}": {"text": "Result %{0}", "mac": ["@"]}})
    ja, en = next(iter(table.items()))
    assert specifiers(en) == set()
    assert specifiers(ja) == {(1, "@")}
    assert specifiers("%% %@") == specifiers("%@")


# Swift's compiler checks the typed format specifiers in the Mac build. Here
# each interpolation is a numbered argument, as in the shared dictionary.
SWIFT_CODE = re.compile(r'//[^\n]*|/\*.*?\*/|(#*)("""|")|[()]', re.DOTALL)
ESCAPES = {"n": "\n", "r": "\r", "t": "\t", "0": "\0"}


@cache
def string_tokens(delimiter, escape):
    return re.compile(re.escape(delimiter) + "|" + re.escape(escape) + ".", re.DOTALL)


def swift_literals(source):
    keys = set()

    def string(start, hashes, quotes):
        delimiter = quotes + hashes
        escape = "\\" + hashes
        parts = []
        argument = 0
        tokens = string_tokens(delimiter, escape)
        while match := tokens.search(source, start):
            parts.append(source[start:match.start()])
            start = match.end()
            if match[0] == delimiter:
                break
            if match[0] == escape + "(":
                parts.append(f"{{{argument}}}")
                argument += 1
                start = code(start, depth=1)
            else:
                parts.append(ESCAPES.get(match[0][-1], match[0][-1]))
        key = "".join(parts)
        if quotes == '"""':
            key = dedent(key.removeprefix("\n")).removesuffix("\n")
        return key, start

    def code(start, depth=0):
        while match := SWIFT_CODE.search(source, start):
            start = match.end()
            token = match[0]
            if match[2]:
                key, start = string(start, match[1], match[2])
                # Xcode preview names and scripted chat samples are developer data.
                prefix = source[source.rfind("\n", 0, match.start()) + 1:match.start()].rstrip()
                if not (prefix.endswith(('#Preview(', '.previewDisplayName(', '.summaryJa =')) or 'showSample(question:' in prefix):
                    keys.add(key)
            elif depth and token == '(':
                depth += 1
            elif depth and token == ')':
                depth -= 1
                if depth == 0:
                    break
        return start

    code(0)
    return keys


def test_product_strings_have_english_translations():
    dictionary = json.loads(TOOL.with_name("en.json").read_text(encoding="utf-8"))
    used = set()
    missing = []

    def check(path, keys):
        for key in sorted(keys):
            if key in dictionary:
                used.add(key)
            elif GENERATOR["JAPANESE"].search(key):
                missing.append(f"{path.relative_to(ROOT)}: {key!r}")

    mac_keys = {GENERATOR["mac_format"](key, entry["mac"]): key
                for key, entry in dictionary.items() if isinstance(entry, dict)}
    for folder in ("ui/macos/Sources", "ui/macos/ViewPresentation/Sources",
                   "vm/macos/runtime/Sources", "client/swift/Sources"):
        for path in (ROOT / folder).rglob("*.swift"):
            keys = swift_literals(path.read_text(encoding="utf-8"))
            check(path, {mac_keys.get(key, key) for key in keys})

    # The static suite supplies TypeScript without installing the Web app.
    typescript = ROOT / "ui/web/node_modules/typescript"
    if not typescript.is_dir():
        tsc = shutil.which("tsc")
        assert tsc, "Run tests/check-fast.sh --no-nix for the pinned TypeScript parser"
        typescript = Path(tsc).parents[1] / "lib/node_modules/typescript"
    web = subprocess.check_output(
        ["node", Path(__file__).with_name("web_strings.cjs"), typescript],
        cwd=ROOT, text=True,
    )
    for file, keys in json.loads(web).items():
        check(ROOT / file, set(keys))

    # Qt also uses Japanese literals in menu models and CLI error messages.
    for path in (ROOT / "ui/qt").iterdir():
        if path.suffix in {".qml", ".cc"} and path.name != "tests.cc":
            strings = re.findall(r'"([^"\n]*)"', path.read_text(encoding="utf-8"))
            check(path, {s for s in strings if GENERATOR["JAPANESE"].search(s)})

    catalog = ROOT / "hostd/agent/Shared/agent.json"
    controls = json.loads(catalog.read_text(encoding="utf-8"))["guide"]["controls"]
    check(catalog, {control["label"] for control in controls})

    # CMake fails on a missing label, including non-Japanese dashboard keys.
    labels = subprocess.run(
        ["cmake", "-P", ROOT / "workerd/cmake/dashboard.cmake"], capture_output=True, text=True,
    )
    assert labels.returncode == 0, labels.stderr
    dashboard = json.loads(labels.stderr)
    assert dashboard, "No dashboard localization keys extracted"
    used.update(dashboard)

    unused = sorted(dictionary.keys() - used)
    if unused:
        warnings.warn(f"{len(unused)} unused en.json keys:\n" + "\n".join(unused))
    assert not missing, "Missing en.json keys:\n" + "\n".join(missing)
