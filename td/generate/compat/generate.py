#!/usr/bin/env python3
"""Generate read-only cloud TL conversions from pinned declarations and the current schema."""
import argparse
import collections
import json
from pathlib import Path
import re
from typing import NamedTuple

HERE = Path(__file__).resolve().parent
CURRENT = HERE.parent / "scheme" / "telegram_api.tl"


class Field(NamedTuple):
    name: str
    kind: str
    flags: str
    bit: int


class Constructor(NamedTuple):
    name: str
    result: str
    fields: list


def declarations(path):
    objects = {}
    in_types = True
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.split("//", 1)[0].strip()
        if line in ("---functions---", "---types---"):
            in_types = line == "---types---"
            continue
        if not line or not in_types or "#" not in line or line.startswith("vector#"):
            continue
        match = re.fullmatch(r"([\w.]+)#([a-fA-F0-9]{1,8}) (.*)= ([\w.]+);", line)
        if not match:
            raise ValueError(f"Unsupported declaration in {path}: {line}")
        name, number, params, result = match.groups()
        number = number.lower().zfill(8)
        if number in objects:
            raise ValueError(f"Duplicate constructor {number} in {path}")
        fields = []
        for param in params.split():
            field, kind = param.split(":")
            flag, _, kind = kind.rpartition("?")
            flags, _, bit = flag.partition(".")
            fields.append(Field(field, kind, flags, int(bit or 0)))
        objects[number] = Constructor(name, result, fields)
    return objects


def cpp(name):
    return name.replace(".", "_")


def read_type(kind, results):
    simple = {"#": "Int", "int": "Int", "long": "Long", "double": "Double", "Bool": "Bool",
              "string": "String<string>", "bytes": "Bytes<bytes>"}
    if kind in simple:
        return "TlFetch" + simple[kind]
    if kind.startswith("Vector<") and kind.endswith(">"):
        inner = read_type(kind[7:-1], results)
        return f"TlFetchBoxed<TlFetchVector<{inner}>, 481674261>"
    classes = results[kind]
    if len(classes) == 1:
        return f"Boxed<{cpp(classes[0])}>"
    if not classes:
        raise ValueError(f"Unknown TL field type {kind}")
    return f"TlFetchObject<{cpp(kind)}>"


def bit_test(field):
    return f"old.{field.flags}_ & (1 << {field.bit})"


def read_fields(fields, results):
    # Derive C++ value types from the same primitives used by the stock writer.
    if not fields:
        return []
    members = []
    reads = []
    for f in fields:
        dest = f"old.{f.name}_"
        if f.kind == "true":
            members.append(f"bool {f.name}_{{}};")
            reads.append(f"{dest} = ({bit_test(f)}) != 0;")
            continue
        expr = read_type(f.kind, results) + "::parse(p)"
        members.append(f"decltype({expr}) {f.name}_{{}};")
        read = f"{dest} = {expr};"
        reads.append(f"if ({bit_test(f)}) {{ {read} }}" if f.flags else read)
        if f.kind == "#":
            reads.append(f'if ({dest} < 0) {{ p.set_error("Variable of type # can\'t be negative"); return nullptr; }}')
    return ["struct {", *("  " + m for m in members), "} old;", *reads, "if (p.get_error()) return nullptr;"]


def convert(source, rule, current, results):
    target = current[rule["target"]]
    action = current[rule["action"]] if "action" in rule else None
    # The historical row ID also exists in the current reply keyboard. Within
    # inline markup only, its vector elements must become inline buttons.
    inline = {"KeyboardButton": "KeyboardInlineButton", "KeyboardButtonRow": "KeyboardInlineButtonRow"}
    if target.result not in (source.result, inline.get(source.result)):
        raise ValueError(f"Wrong result type for {source.name}: {target.result}")
    options = {"target", "action", "convert"}
    if rule.get("action") == "inlineButtonTypeDisabled" and "convert" not in rule:
        options.add("discard")
    if set(rule) - options:
        raise ValueError(f"Unknown conversion options: {rule}")
    fields = source.fields
    if target.name in ("replyInlineMarkup", "keyboardInlineButtonRow"):
        fields = [f._replace(kind=f.kind.replace("Vector<KeyboardButton", "Vector<KeyboardInlineButton"))
                  for f in fields]
    if fields == target.fields and not action and "convert" not in rule:
        return [f"return {cpp(target.name)}::fetch(p);"]
    lines = read_fields(fields, results)
    targets = [("res", target)]
    if action:
        targets.append(("action", action))
    available = {f.name: f for f in fields if f.kind != "#"}
    for var, obj in targets:
        args = ""
        if var == "action" and obj.fields and not any(f.kind == "#" for f in obj.fields):
            # A flagless request action has a full constructor only.
            args = ", ".join(f"decltype({cpp(obj.name)}::{f.name}_){{}}" for f in obj.fields)
        lines.append(f"auto {var} = make_object<{cpp(obj.name)}>({args});")
        for f in obj.fields:
            if f.kind == "#" or (action and var == "res" and f.name == "type"):
                continue
            old = available.get(f.name)
            if old is None or old.kind != f.kind:
                if not f.flags and "convert" not in rule:
                    raise ValueError(f"{source.name} lacks required field {obj.name}.{f.name}")
                continue
            del available[f.name]
            # Rebuild presence bits, including mandatory -> optional changes.
            # Never transfer an unknown flag to a newly-added field.
            assign = f"{var}->{f.name}_ = std::move(old.{old.name}_);"
            if f.flags:
                assign = f"{var}->{f.flags}_ |= (1 << {f.bit}); " + assign
            lines.append(f"if ({bit_test(old)}) {{ {assign} }}" if old.flags else assign)
    if "convert" in rule:
        lines.extend((HERE / rule["convert"]).read_text(encoding="utf-8").splitlines())
    else:
        for name in rule.get("discard", []):
            if name not in available:
                raise ValueError(f"Invalid discarded field in {source.name}: {name}")
            del available[name]
        if available:
            raise ValueError(f"Unmapped fields in {source.name}: {list(available)}")
    if action:
        lines.append("res->type_ = std::move(action);")
    lines.append("return res;" if len(results[target.result]) == 1 else "return std::move(res);")
    return lines


def unique(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise ValueError(f"Duplicate key {key}")
        obj[key] = value
    return obj


def write(path, lines):
    data = ("\n".join(lines) + "\n").encode("utf-8")
    if not path.exists() or data != path.read_bytes():
        path.write_bytes(data)


def generate(out):
    current_by_id = declarations(CURRENT)
    current = {v.name: v for v in current_by_id.values()}
    history = declarations(HERE / "history.tl")
    results = collections.defaultdict(list)
    for obj in current.values():
        results[obj.result].append(obj.name)

    def main_class(result):
        names = results[result]
        if not names:
            raise ValueError(f"No current result for {result}")
        return cpp(names[0] if len(names) == 1 else result)

    # Keep the declarations stable as new conversions are added, so only
    # telegram_api_legacy.cpp needs recompilation.
    cases = {main_class(obj.result): {} for obj in history.values()}
    cases[main_class("KeyboardInlineButtonRow")] = {}
    for file in sorted(HERE.glob("*.json")):
        for key, value in json.loads(file.read_text(encoding="utf-8"), object_pairs_hook=unique).items():
            source = history[key]
            for rule in value if isinstance(value, list) else [value]:
                if isinstance(rule, str):
                    rule = {"target": rule}
                target = current[rule["target"]]
                expected = main_class(target.result)
                if key in cases[expected] or (key in current_by_id and current_by_id[key].result == target.result):
                    raise ValueError(f"Duplicate constructor {key} for {expected}")
                cases[expected][key] = convert(source, rule, current, results)

    note = "// Generated from td/generate/compat and scheme/telegram_api.tl. Do not edit."
    header = [note]
    code = [note, '#include "td/generate/compat/reader.h"', '#include "td/tl/tl_object_parse.h"',
            "#include <map>", "", "namespace td {", "namespace telegram_api {", "namespace legacy {"]
    for expected, choices in sorted(cases.items()):
        signature = f"template <> object_ptr<{expected}> fetch<{expected}>(TlBufferParser &p, int32 id)"
        header.append(signature + ";")
        code += ["", signature + " {"]
        if choices:
            code.append("  switch (static_cast<unsigned>(id)) {")
            for key, lines in sorted(choices.items()):
                code.append(f"    case 0x{key}u: {{  // {history[key].name}")
                code.extend("      " + line for line in lines)
                code.append("    }")
            code.append("  }")
        code += [f"  return unknown<{expected}>(p, id);", "}"]
    # Only the historical KeyboardButton union could put these actions in reply
    # rows. A KeyboardInlineButton (including the Android transition) is invalid.
    inline_only = cases["keyboardInlineButton"].keys() - cases["keyboardButton"].keys()
    code += ["", "bool is_legacy_inline_action(int32 id) {", "  switch (static_cast<unsigned>(id)) {"]
    for key in sorted(inline_only):
        if history[key].result == "KeyboardButton":
            code.append(f"    case 0x{key}u:  // {history[key].name}")
    code += ["      return true;", "    default:", "      return false;", "  }", "}"]
    code += ["", "}  // namespace legacy", "}  // namespace telegram_api", "}  // namespace td"]
    out.mkdir(parents=True, exist_ok=True)
    write(out / "telegram_api_legacy.inc", header)
    write(out / "telegram_api_legacy.cpp", code)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=HERE.parent / "auto/td/telegram")
    generate(parser.parse_args().out)
