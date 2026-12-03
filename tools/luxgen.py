#!/usr/bin/env python3
"""luxgen — Compile declarative .lux UI layouts into zero-alloc C lux_region_t[] headers."""

import argparse
import ast
import json
import os
import re
import sys

FLAG_NAMES = {
    "sensitive": "LUX_REG_SENSITIVE",
    "opaque": "LUX_REG_OPAQUE",
    "dirty": "LUX_REG_DIRTY",
}

CONTAINER_KINDS = {"row", "col", "stack", "grid", "abs"}


def safe_eval_int(expr: str, env: dict[str, int]) -> int:
    node = ast.parse(expr.strip(), mode="eval")

    def _eval(n):
        if isinstance(n, ast.Expression):
            return _eval(n.body)
        if isinstance(n, ast.Constant) and isinstance(n.value, int):
            return int(n.value)
        if isinstance(n, ast.Name):
            if n.id not in env:
                raise ValueError(f"unknown variable '{n.id}' in '{expr}'")
            return env[n.id]
        if isinstance(n, ast.UnaryOp) and isinstance(n.op, (ast.UAdd, ast.USub)):
            v = _eval(n.operand)
            return v if isinstance(n.op, ast.UAdd) else -v
        if isinstance(n, ast.BinOp):
            l, r = _eval(n.left), _eval(n.right)
            if isinstance(n.op, ast.Add):
                return l + r
            if isinstance(n.op, ast.Sub):
                return l - r
            if isinstance(n.op, ast.Mult):
                return l * r
            if isinstance(n.op, ast.FloorDiv) or isinstance(n.op, ast.Div):
                return l // r
            if isinstance(n.op, ast.Mod):
                return l % r
        raise ValueError(f"unsupported expression '{expr}'")

    return int(_eval(node))


def tokenize(src: str) -> list[tuple[str, str]]:
    tokens: list[tuple[str, str]] = []
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        if c.isspace():
            i += 1
        elif src[i : i + 2] == "//":
            nl = src.find("\n", i)
            i = n if nl < 0 else nl + 1
        elif src[i : i + 2] == "/*":
            end = src.find("*/", i + 2)
            if end < 0:
                raise ValueError("unterminated block comment")
            i = end + 2
        elif c in "(){}[]:,":
            tokens.append((c, c))
            i += 1
        elif c == '"' or c == "'":
            q = c
            i += 1
            start = i
            while i < n and src[i] != q:
                i += 1
            if i >= n:
                raise ValueError("unterminated string")
            tokens.append(("STR", src[start:i]))
            i += 1
        else:
            start = i
            while i < n and not src[i].isspace() and src[i] not in "()[]:,":
                if src[i] == "{":
                    if i == start:
                        break
                    end = src.find("}", i)
                    if end < 0:
                        raise ValueError("unterminated '{' in identifier")
                    i = end + 1
                elif src[i] == "}":
                    break
                else:
                    i += 1
            if i == start:
                tokens.append((c, c))
                i += 1
            else:
                tokens.append(("WORD", src[start:i]))
    return tokens


class Parser:
    def __init__(self, tokens: list[tuple[str, str]]):
        self.toks = tokens
        self.pos = 0

    def peek(self, offset: int = 0) -> tuple[str, str] | None:
        idx = self.pos + offset
        return self.toks[idx] if idx < len(self.toks) else None

    def next(self) -> tuple[str, str]:
        t = self.toks[self.pos]
        self.pos += 1
        return t

    def expect(self, kind: str) -> str:
        t = self.peek()
        if not t or t[0] != kind:
            raise ValueError(f"expected '{kind}', got {t}")
        self.pos += 1
        return t[1]

    def parse_file(self) -> tuple[int, int, list[dict]]:
        w, h = 640, 360
        nodes = []
        while self.peek() is not None:
            t = self.peek()
            if t == ("WORD", "canvas"):
                self.next()
                dim = self.expect("WORD")
                m = re.fullmatch(r"(\d+)x(\d+)", dim)
                if not m:
                    raise ValueError(f"invalid canvas size '{dim}'")
                w, h = int(m.group(1)), int(m.group(2))
            else:
                nodes.append(self.parse_stmt())
        return w, h, nodes

    def parse_stmt(self) -> dict:
        t = self.peek()
        if t == ("WORD", "repeat"):
            self.next()
            count_tok = self.expect("WORD")
            if self.expect("WORD") != "as":
                raise ValueError("expected 'as' after repeat count")
            var = self.expect("WORD")
            self.expect("{")
            body = []
            while self.peek() != ("}", "}"):
                body.append(self.parse_stmt())
            self.expect("}")
            return {"_repeat": True, "count": int(count_tok, 0), "var": var, "body": body}

        kind = self.expect("WORD")
        node_id = None
        if self.peek() and self.peek()[0] == "WORD":
            node_id = self.next()[1]

        props: dict = {"flags": []}
        if self.peek() == ("(", "("):
            self.next()
            while self.peek() != (")", ")"):
                key_t = self.next()
                if key_t[0] != "WORD":
                    raise ValueError(f"expected property name, got {key_t}")
                key = key_t[1]
                if self.peek() == (":", ":"):
                    self.next()
                    props[key] = self.parse_value()
                else:
                    m = re.fullmatch(r"(\d+)x(\d+)", key)
                    if m:
                        props["w"] = m.group(1)
                        props["h"] = m.group(2)
                    elif key in FLAG_NAMES:
                        props["flags"].append(key)
                    else:
                        raise ValueError(f"unknown flag/shorthand '{key}'")
                if self.peek() == (",", ","):
                    self.next()
            self.expect(")")

        children = []
        if self.peek() == ("{", "{"):
            self.next()
            while self.peek() != ("}", "}"):
                children.append(self.parse_stmt())
            self.expect("}")

        return {"_repeat": False, "kind": kind, "id": node_id, "props": props, "children": children}

    def parse_value(self):
        if self.peek() == ("[", "["):
            self.next()
            items = []
            while self.peek() != ("]", "]"):
                items.append(self.parse_scalar())
                if self.peek() == (",", ","):
                    self.next()
            self.expect("]")
            return items
        return self.parse_scalar()

    def parse_scalar(self) -> str:
        if self.peek() == ("{", "{"):
            self.next()
            parts = []
            while self.peek() != ("}", "}"):
                parts.append(self.next()[1])
            self.expect("}")
            return "{" + " ".join(parts) + "}"
        t = self.next()
        if t[0] not in ("WORD", "STR"):
            raise ValueError(f"unexpected value token {t}")
        return t[1]


def subst_str(val: str, env: dict[str, int]) -> str:
    if not isinstance(val, str):
        return val
    return re.sub(r"\{([^}]+)\}", lambda m: str(safe_eval_int(m.group(1), env)), val)


def expand_nodes(nodes: list[dict], env: dict[str, int]) -> list[dict]:
    out = []
    for n in nodes:
        if n["_repeat"]:
            for idx in range(n["count"]):
                sub_env = dict(env)
                sub_env[n["var"]] = idx
                sub_env[n["var"] + "1"] = idx + 1
                sub_env["_idx"] = idx
                out.extend(expand_nodes(n["body"], sub_env))
        else:
            props = {}
            for k, v in n["props"].items():
                if k == "flags":
                    props[k] = list(v)
                elif isinstance(v, list):
                    if k in ("tag_a", "tag_b", "value", "msg", "text", "fg", "bg", "scale", "bits") and "_idx" in env:
                        props[k] = subst_str(v[env["_idx"]], env)
                    else:
                        props[k] = [subst_str(x, env) for x in v]
                else:
                    props[k] = subst_str(v, env)
            out.append({
                "kind": n["kind"],
                "id": subst_str(n["id"], env) if n["id"] else None,
                "props": props,
                "children": expand_nodes(n["children"], env),
            })
    return out


def parse_dim(val, parent_span: int) -> int | None:
    if val is None:
        return None
    s = str(val)
    if s.endswith("%"):
        return (parent_span * int(s[:-1], 0)) // 100
    return int(s, 0)


def parse_pad(val) -> tuple[int, int, int, int]:
    if val is None:
        return (0, 0, 0, 0)
    if isinstance(val, list):
        nums = [int(str(x), 0) for x in val]
        if len(nums) == 2:
            return (nums[0], nums[1], nums[0], nums[1])
        if len(nums) == 4:
            return (nums[0], nums[1], nums[2], nums[3])
        raise ValueError("pad list must have 2 or 4 values")
    p = int(str(val), 0)
    return (p, p, p, p)


def parse_gap(val) -> tuple[int, int]:
    if val is None:
        return (0, 0)
    if isinstance(val, list):
        return (int(str(val[0]), 0), int(str(val[1]), 0))
    g = int(str(val), 0)
    return (g, g)


def c_kind(kind: str) -> str:
    if kind.startswith("KIND_") or kind.startswith("TK_") or kind.isupper():
        return kind
    return "KIND_" + kind.upper()


def layout_node(node: dict, x: int, y: int, w: int, h: int, parent_sym: str, emitted: list[dict]):
    props = node["props"]
    kind = node["kind"]
    layout = props.get("layout")
    if not layout:
        layout = kind if kind in CONTAINER_KINDS else "col"

    if node["id"] is not None:
        emitted.append({
            "id": node["id"],
            "parent": props.get("parent", parent_sym),
            "x": x,
            "y": y,
            "w": w,
            "h": h,
            "flags": props["flags"],
            "kind": c_kind(kind),
            "tag_a": props.get("tag_a", "0"),
            "tag_b": props.get("tag_b", "0"),
            "value": props.get("value", "0"),
            "msg": props.get("msg"),
            "text": props.get("text"),
            "fg": props.get("fg"),
            "bg": props.get("bg"),
            "bits": props.get("bits"),
        })
        next_parent = node["id"]
    else:
        next_parent = parent_sym

    children = node["children"]
    if not children:
        return

    pt, pr, pb, pl = parse_pad(props.get("pad"))
    ix, iy = x + pl, y + pt
    iw, ih = max(0, w - pl - pr), max(0, h - pt - pb)
    gx, gy = parse_gap(props.get("gap"))
    align = props.get("align", "stretch")

    if layout in ("stack", "abs"):
        for ch in children:
            cp = ch["props"]
            cx = ix + (parse_dim(cp.get("x"), iw) or 0)
            cy = iy + (parse_dim(cp.get("y"), ih) or 0)
            cw = parse_dim(cp.get("w"), iw)
            ch_h = parse_dim(cp.get("h"), ih)
            layout_node(ch, cx, cy, cw if cw is not None else iw, ch_h if ch_h is not None else ih, next_parent, emitted)
        return

    if layout == "grid":
        cols = max(1, int(str(props.get("cols", 1)), 0))
        rows = props.get("rows")
        num_rows = int(str(rows), 0) if rows is not None else ((len(children) + cols - 1) // cols)
        cell_w = max(0, iw - gx * (cols - 1)) // cols
        cell_h = max(0, ih - gy * (num_rows - 1)) // max(1, num_rows)
        for idx, ch in enumerate(children):
            cp = ch["props"]
            col, row = idx % cols, idx // cols
            cw = parse_dim(cp.get("w"), cell_w)
            ch_h = parse_dim(cp.get("h"), cell_h)
            cx = ix + col * (cell_w + gx)
            cy = iy + row * (cell_h + gy)
            layout_node(ch, cx, cy, cw if cw is not None else cell_w, ch_h if ch_h is not None else cell_h, next_parent, emitted)
        return

    is_row = (layout == "row")
    main_span = iw if is_row else ih
    cross_span = ih if is_row else iw
    gap = gx if is_row else gy
    main_key = "w" if is_row else "h"
    cross_key = "h" if is_row else "w"

    fixed_sum = 0
    flex_sum = 0
    sizes = []
    for ch in children:
        cp = ch["props"]
        if "x" in cp or "y" in cp:
            sizes.append(("abs", 0))
            continue
        f = int(str(cp.get("flex", 0)), 0)
        d = parse_dim(cp.get(main_key), main_span)
        if f == 0 and d is None:
            f = 1
        if f > 0:
            flex_sum += f
            sizes.append(("flex", f))
        else:
            fixed_sum += d
            sizes.append(("fixed", d))

    flow_count = sum(1 for k, _ in sizes if k != "abs")
    rem = max(0, main_span - fixed_sum - gap * max(0, flow_count - 1))
    cursor = ix if is_row else iy

    for ch, (mode, val) in zip(children, sizes):
        cp = ch["props"]
        if mode == "abs":
            cx = ix + (parse_dim(cp.get("x"), iw) or 0)
            cy = iy + (parse_dim(cp.get("y"), ih) or 0)
            cw = parse_dim(cp.get("w"), iw) or iw
            ch_h = parse_dim(cp.get("h"), ih) or ih
            layout_node(ch, cx, cy, cw, ch_h, next_parent, emitted)
            continue

        msz = (rem * val) // flex_sum if mode == "flex" else val
        csz = parse_dim(cp.get(cross_key), cross_span)
        if csz is None:
            csz = cross_span
        coff = 0
        if align == "center":
            coff = (cross_span - csz) // 2
        elif align == "end":
            coff = cross_span - csz

        if is_row:
            layout_node(ch, cursor, iy + coff, msz, csz, next_parent, emitted)
        else:
            layout_node(ch, ix + coff, cursor, csz, msz, next_parent, emitted)
        cursor += msz + gap


def validate_emitted(emitted: list[dict], canvas_w: int, canvas_h: int, strict: bool):
    seen_ids: set[str] = set()
    warnings: list[str] = []
    for r in emitted:
        rid = r["id"]
        if rid in seen_ids:
            raise ValueError(f"duplicate region id '{rid}'")
        seen_ids.add(rid)
        if "sensitive" in r["flags"] and (r["w"] <= 0 or r["h"] <= 0):
            raise ValueError(f"sensitive region '{rid}' has non-positive size ({r['w']}x{r['h']})")
        if r["x"] < 0 or r["y"] < 0 or r["x"] + r["w"] > canvas_w or r["y"] + r["h"] > canvas_h:
            warnings.append(
                f"warning: region '{rid}' ({r['x']},{r['y']} {r['w']}x{r['h']}) "
                f"exceeds canvas {canvas_w}x{canvas_h}"
            )
    if warnings:
        for msg in warnings:
            print(msg, file=sys.stderr)
        if strict:
            raise ValueError(f"{len(warnings)} layout validation warning(s) under --strict")


def generate_c_header(emitted: list[dict], source_name: str) -> str:
    guard = re.sub(r"[^A-Z0-9_]", "_", os.path.basename(source_name).upper()) + "_UI_H"
    lines = [
        f"/* Generated by tools/luxgen.py from {source_name} — do not edit by hand */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        '#include "lux/lux.h"',
        "",
        "enum {",
    ]
    for idx, r in enumerate(emitted):
        sep = "," if idx + 1 < len(emitted) else ""
        eq = " = 1" if idx == 0 else ""
        lines.append(f"    {r['id']}{eq}{sep}")
    lines += ["};", "", "enum {"]
    for idx, r in enumerate(emitted):
        sep = "," if idx + 1 < len(emitted) else ""
        eq = " = 0" if idx == 0 else ""
        lines.append(f"    {r['id']}_IDX{eq}{sep}")
    lines += ["};"]

    msgs: list[str] = []
    for r in emitted:
        if r.get("msg") and r["msg"] not in msgs:
            msgs.append(r["msg"])
    if msgs:
        lines += ["", "enum {", "    MSG_NONE = 0,"]
        for idx, m in enumerate(msgs):
            sep = "," if idx + 1 < len(msgs) else ""
            lines.append(f"    {m}{sep}")
        lines += ["};"]

    lines += ["", "static lux_region_t regions[] = {"]
    for idx, r in enumerate(emitted):
        flags = " | ".join(FLAG_NAMES[f] for f in r["flags"]) if r["flags"] else "0"
        sep = "," if idx + 1 < len(emitted) else ""
        lines.append(
            f"    {{ {r['id']}, {r['parent']}, {r['x']}, {r['y']}, {r['w']}, {r['h']}, "
            f"{flags}, {r['kind']}, {r['tag_a']}, {r['tag_b']}, {r['value']} }}{sep}"
        )
    lines += [
        "};",
        "",
        "#define REGION_COUNT (sizeof(regions) / sizeof(regions[0]))",
    ]
    if msgs:
        lines += ["", "static const uint16_t REGION_MSGS[REGION_COUNT] = {"]
        for idx, r in enumerate(emitted):
            sep = "," if idx + 1 < len(emitted) else ""
            lines.append(f"    {r.get('msg') or 'MSG_NONE'}{sep}")
        lines += ["};"]
    if any(r.get("text") is not None for r in emitted):
        lines += ["", "static const char *REGION_TEXTS[REGION_COUNT] = {"]
        for idx, r in enumerate(emitted):
            sep = "," if idx + 1 < len(emitted) else ""
            txt = r.get("text")
            c_txt = "NULL" if txt is None else json.dumps(txt)
            lines.append(f"    {c_txt}{sep}")
        lines += ["};"]
    if any(r.get("fg") is not None or r.get("bg") is not None for r in emitted):
        lines += ["", "static const uint8_t REGION_FG[REGION_COUNT] = {"]
        for idx, r in enumerate(emitted):
            sep = "," if idx + 1 < len(emitted) else ""
            lines.append(f"    {r.get('fg') if r.get('fg') is not None else '10'}{sep}")
        lines += ["};", "", "static const uint8_t REGION_BG[REGION_COUNT] = {"]
        for idx, r in enumerate(emitted):
            sep = "," if idx + 1 < len(emitted) else ""
            lines.append(f"    {r.get('bg') if r.get('bg') is not None else '0'}{sep}")
        lines += ["};"]
    if any(r.get("bits") is not None for r in emitted):
        lines += ["", "static const char *REGION_BITS[REGION_COUNT] = {"]
        for idx, r in enumerate(emitted):
            sep = "," if idx + 1 < len(emitted) else ""
            b = r.get("bits")
            lines.append(f"    {'NULL' if b is None else json.dumps(b)}{sep}")
        lines += ["};"]
    lines += [
        "",
        f"#endif /* {guard} */",
        "",
    ]
    return "\n".join(lines)


def main() -> int:
    ap = argparse.ArgumentParser(description="Compile .lux UI layout into C lux_region_t[] header.")
    ap.add_argument("input", help="Input .lux file")
    ap.add_argument("-o", "--output", help="Output .h file (default: stdout)")
    ap.add_argument("--json", action="store_true", help="Emit resolved regions as JSON")
    ap.add_argument("--strict", action="store_true", help="Treat bounds warnings as errors")
    ap.add_argument("--scale", default="1x1", help="Scale coordinates by N or XxY (e.g. 8x15 for 80x24 -> 640x360)")
    args = ap.parse_args()

    m_scale = re.fullmatch(r"(\d+)(?:x(\d+))?", args.scale)
    if not m_scale:
        raise ValueError(f"invalid --scale '{args.scale}' (expected N or XxY)")
    sx = int(m_scale.group(1))
    sy = int(m_scale.group(2) or sx)

    with open(args.input, "r", encoding="utf-8") as f:
        src = f.read()

    w, h, raw_nodes = Parser(tokenize(src)).parse_file()
    expanded = expand_nodes(raw_nodes, {})
    emitted: list[dict] = []
    for node in expanded:
        np = node["props"]
        nx = parse_dim(np.get("x"), w) or 0
        ny = parse_dim(np.get("y"), h) or 0
        nw = parse_dim(np.get("w"), w)
        nh = parse_dim(np.get("h"), h)
        layout_node(node, nx, ny, nw if nw is not None else w, nh if nh is not None else h, "0", emitted)

    if sx != 1 or sy != 1:
        for r in emitted:
            r["x"] *= sx
            r["y"] *= sy
            r["w"] *= sx
            r["h"] *= sy
        w *= sx
        h *= sy

    validate_emitted(emitted, w, h, args.strict)

    out_text = json.dumps(emitted, indent=2) + "\n" if args.json else generate_c_header(emitted, args.input)
    if args.output:
        with open(args.output, "w", encoding="utf-8") as f:
            f.write(out_text)
    else:
        sys.stdout.write(out_text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
