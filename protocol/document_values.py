"""Generate the projections between native document tables and the editors' lossless JSON values."""

import re


def document_schema(source):
    source = re.sub(r"//[^\n]*", "", source)
    enums = {name: [case.strip() for case in body.split(",") if case.strip()]
             for name, body in re.findall(r"enum (\w+):\w+\s*\{([^}]*)}", source)}
    tables = {name: re.findall(r"(\w+)\s*:\s*(\[?\w+\]?)([^;]*);", body)
              for name, body in re.findall(r"table (\w+)\s*\{([^}]*)}", source)}
    return enums, tables


def native_name(key):
    return re.sub(r"_(\w)", lambda match: match[1].upper(), key.replace("IO", "Io"))


# flatc's Swift generator appends "_" to a case named like a Swift keyword.
SWIFT_KEYWORDS = {"none", "default", "case", "true", "false", "nil", "self", "Type", "init"}


def swift_case(case):
    return case + "_" if case in SWIFT_KEYWORDS else case


def swift_values(source):
    enums, tables = document_schema(source)
    lines = []
    for name, cases in enums.items():
        lines += [f"extension Tsugumi_Document_{name} {{",
                  "  fileprivate init?(fileName: String) {", "    switch fileName {"]
        lines += [f'    case "{case}": self = .{swift_case(case)}' for case in cases]
        lines += ["    default: return nil", "    }", "  }",
                  "  fileprivate var fileName: String {", "    switch self {"]
        lines += [f'    case .{swift_case(case)}: return "{case}"' for case in cases]
        lines += ["    }", "  }", "}"]
    for name, fields in tables.items():
        write, read = [], []
        for key, kind, options in fields:
            field = native_name(key)
            j = f'value["{key}"]'
            vector = kind.startswith("[")
            base = kind.strip("[]")
            forward = {"string": ".string(x)", "bool": ".bool(x)", "ulong": ".uint(x)",
                       "double": ".documentDouble(x)"}.get(base, ".string(x.fileName)" if base in enums else "x.fileValue")
            reverse = {"string": "x.string", "bool": "x.bool", "ulong": "x.uint64", "double": "x.double"}.get(
                base, f"x.string.flatMap(Tsugumi_Document_{base}.init(fileName:))" if base in enums
                else f"Tsugumi_Document_{base}T(fileValue: x)")
            if vector:
                forward = ".array(x.compactMap { x in x.map { x in " + forward + " } })"
                expr = j + "?.array?.compactMap { x in " + reverse + " }"
            else:
                expr = j + ".flatMap { x in " + reverse + " }"
            if "= true" in options:
                write.append(f'    if !{field} {{ value["{key}"] = .bool(false) }}')
                read.append(f'    {field} = {j}?.bool ?? true')
            elif base in enums and not vector and "= null" not in options:
                # An enum with a default: its first case, which is not written.
                first = "." + swift_case(enums[base][0])
                write.append(f'    if {field} != {first} {{ let x = {field}; value["{key}"] = {forward} }}')
                read.append(f'    {field} = {expr} ?? {first}')
            elif "required" in options:
                write.append(f'    do {{ let x = {field}; value["{key}"] = {forward} }}')
                read.append(f'    if let x = ({expr}) {{ {field} = x }}')
            else:
                write.append(f'    if let x = {field} {{ value["{key}"] = {forward} }}')
                read.append(f'    {field} = {expr}')
        lines += [f"extension Tsugumi_Document_{name}T {{", "  public var fileValue: JSONValue {",
                  "    var value = JSONValue.object([])", *write, "    return value", "  }",
                  "  public convenience init(fileValue value: JSONValue) {", "    self.init()", *read, "  }", "}"]
    return "\n".join(lines) + "\n"


def ts_values(sources):
    lines = ["import * as D from './tsugumi/document'", "import { arr, bool, dbl, get, J, num, numText, obj, documentDouble, str } from '../json'",
             "declare const TextDecoder: new () => { decode(value: Uint8Array): string }",
             "const stringValue = (value: string | Uint8Array) => typeof value === 'string' ? value : new TextDecoder().decode(value)"]
    for source in sources:
        enums, tables = document_schema(source)
        for name, fields in tables.items():
            write, read = [], []
            for key, kind, options in fields:
                field = native_name(key)
                j = f"get(value, '{key}')"
                vector = kind.startswith("[")
                base = kind.strip("[]")
                forward = {"string": "stringValue(x)", "bool": "x", "ulong": "num(x)", "double": "documentDouble(x)"}.get(
                    base, f"D.{base}[x]" if base in enums else f"file{base}(x)")
                reverse = {"string": "str(x)", "bool": "bool(x)", "ulong": "BigInt(numText(x)!)", "double": "dbl(x)"}.get(
                    base, f"D.{base}[str(x) as keyof typeof D.{base}]" if base in enums else f"wire{base}(x)")
                expr = f"(arr(x) ?? []).map(x => {reverse}!)" if vector else reverse
                if vector:
                    forward = f"x.map(x => {forward})"
                guard = "x !== true" if "= true" in options else "x != null"
                fallback = "true" if "= true" in options else "null"
                if base in enums and not vector and "= null" not in options:
                    # An enum with a default: its first case, which is not written.
                    guard = fallback = f"D.{base}.{enums[base][0]}"
                    guard = f"x !== {guard}"
                write.append(f"  {{ const x = table.{field}; if ({guard}) value.set('{key}', {forward}) }}")
                read.append(f"  {{ const x = {j}; if (x != null) table.{field} = {expr} ?? {fallback} }}")
            lines += [f"export function file{name}(table: D.{name}T) {{", "  const value = obj()", *write, "  return value", "}",
                      f"export function wire{name}(value: J): D.{name}T {{", f"  const table = new D.{name}T()", *read, "  return table", "}"]
    return "\n".join(lines) + "\n"
