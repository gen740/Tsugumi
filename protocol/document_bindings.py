"""Preserve document field presence in flatc's Swift and TS object APIs.

flatc 25.12 maps an absent vector to [] in both languages. This is significant
in editable documents (e.g. inputs is forbidden on a Draft, but [] is valid
on a Code Card). Swift also generates a nonoptional native property for an
optional enum, which fails to compile. Limit the adjustments to document types.
"""

import re
import subprocess
import sys
from pathlib import Path

from document_values import swift_values, ts_values

SCHEMAS = ("project_document", "card_document", "comments_document")


def fields(schema):
    source = re.sub(r"//[^\n]*", "", schema.read_text())
    enums = set(re.findall(r"enum (\w+)", source))
    for table, body in re.findall(r"table (\w+)\s*\{([^}]*)}", source):
        vectors, optional_enums = [], []
        for name, field_type, options in re.findall(r"(\w+)\s*:\s*(\[?\w+\]?)([^;]*);", body):
            if field_type.startswith("[") and "required" not in options:
                vectors.append(name)
            if field_type in enums and "= null" in options:
                optional_enums.append(name)
        yield table, vectors, optional_enums


def swift(source, table, vectors, enums):
    section = re.search(rf"public struct Tsugumi_Document_{table}:.*?\n}}\n(?=public struct |\Z)",
                        source, re.S)
    if not section:
        raise ValueError(f"missing Swift binding for {table}")
    code = section.group()
    for field in enums:
        name = field.replace("IO", "Io")
        code = re.sub(rf"(public var {name}: Tsugumi_Document_\w+)\n", r"\1?\n", code)
        code = re.sub(rf"    {name} = \.\w+\n", "", code)
    for name in vectors:
        code = code.replace(f"  public var {name}: FlatbufferVector",
                            f"  fileprivate var has_{name}: Bool {{ _accessor.offset(VTOFFSET.{name}.v) != 0 }}\n  public var {name}: FlatbufferVector")
        code = re.sub(rf"(public var {name}: \[[^\n]+\])\n", r"\1?\n", code)
        code = code.replace(f"for var i in obj.{name} {{", f"for var i in obj.{name} ?? [] {{")
        code = code.replace(f"let __{name} = builder.createVector", f"let __{name} = obj.{name} == nil ? Offset() : builder.createVector")
        code = code.replace(f"obj.{name}.compactMap", f"(obj.{name} ?? []).compactMap")
        pattern = rf"    {name} = \[\]\n    (?:for val in _t\.{name}\{{\n        {name}\.append\(val\.unpack\(\)\)\n    \}}|{name}\.append\(contentsOf: _t\.{name}\))"
        code, count = re.subn(pattern, lambda match: f"    {name} = _t.has_{name} ? " +
                              (f"_t.{name}.map {{ $0.unpack() }}" if "for val" in match[0] else f"Array(_t.{name})") + " : nil", code)
        if count != 1:
            raise ValueError(f"unexpected flatc unpack for {table}.{name}")
        code = code.replace(f"    {name} = []\n", "")
    return source[:section.start()] + code + source[section.end():]


def typescript(code, table, vectors):
    for name in vectors:
        offset = re.search(rf"\n{name}Length\(\):number \{{\s*const offset = this.bb!.__offset\(this.bb_pos, (\d+)\)", code)[1]
        read = rf"(this\.bb!\.create(?:Obj|Scalar)List<[^>]+>\(this\.{name}\.bind\(this\), this\.{name}Length\(\)\))"
        code, count = re.subn(read, rf"(this.bb!.__offset(this.bb_pos, {offset}) ? \1 : null)", code)
        if count != 2:
            raise ValueError(f"unexpected flatc unpack for {table}.{name}")
        code = re.sub(rf"(public {name}: [^\n]+?\[\]) = \[\]", r"\1|null = null", code)
        code = re.sub(rf"(const {name} = )([^;]+);", rf"\1this.{name} === null ? 0 : \2;", code)
    return code


def main():
    language, out, *command = sys.argv[1:]
    out = Path(out)
    if command:
        subprocess.run(command, check=True)
    for name in SCHEMAS:
        schema = Path(__file__).with_name(name + ".fbs")
        if language == "swift":
            path = out / (name + "_generated.swift")
            content = path.read_text()
            for table, vectors, enums in fields(schema):
                if vectors or enums:
                    content = swift(content, table, vectors, enums)
            path.write_text(content + swift_values(schema.read_text()))
        else:
            for table, vectors, _ in fields(schema):
                if vectors:
                    filename = re.sub(r"(?<!^)(?=[A-Z])", "-", table).lower()
                    path = out / "tsugumi" / "document" / (filename + ".ts")
                    path.write_text(typescript(path.read_text(), table, vectors))

    if language == "ts":
        (out / "document-values.ts").write_text(ts_values(
            Path(__file__).with_name(name + ".fbs").read_text() for name in SCHEMAS))


if __name__ == "__main__":
    main()
