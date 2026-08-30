"""
ir.py — the intermediate representation between "filtered + type-mapped
declaration" and "rendered C++ text".

Keeping this as its own stage (rather than having filters.py hand straight
to emit.py) means emit.py never touches a ParsedFunction or a TypeRule —
it only ever renders a WrapperSpec, which is already fully resolved. That
keeps the Jinja/string templates in emit.py dumb, and keeps all the "what
does this C++ type actually mean for Thunder" logic in one place.

Per the architecture doc, a Tier 0 wrapper is a single-item operation:
Image(s) + scalar params in, one Image or one data value out, exceptions
left to propagate (Tier 1's job, deferred). The engine's own dispatch/
batch machinery is what turns many of these into a ScriptResult with
per-item succeeded/failed — the wrapper itself doesn't need to know about
partial-result assembly.
"""

from __future__ import annotations

import re
from dataclasses import dataclass, field
from typing import Optional

from schema import ParsedArg, ParsedFunction
from type_map import TypeRule, resolve_type_rule

_NON_ALNUM = re.compile(r"[^A-Za-z0-9]+")


def build_op_id(fn: ParsedFunction, overrides: dict[str, str] | None = None) -> str:
    """Stable UPPER_SNAKE name for the Operation registry enum.

    CV_WRAP_AS is already baked into `fn.short_name` by hdr_parser, so the
    common case is mechanical. `overrides` exists for the rare collision
    (two overloads of the same OpenCV name that need distinct engine ops)
    or for a friendlier public name than the raw OpenCV one — keep it as an
    explicit, reviewable dict rather than inferring a scheme.
    """
    if overrides and fn.dotted_name in overrides:
        return overrides[fn.dotted_name]
    # camelCase / PascalCase -> UPPER_SNAKE
    s = _NON_ALNUM.sub("_", fn.short_name)
    s = re.sub(r"(?<=[a-z0-9])(?=[A-Z])", "_", s)
    return s.upper()


@dataclass
class WrapperParam:
    name: str
    rule: TypeRule
    cpp_local_decl: str  # e.g. "cv::Mat img0 = thunder::toMat(images[0], reg);"
    call_expr: str  # e.g. "img0" — what goes inside the cv::Fn(...) call


@dataclass
class WrapperSpec:
    op_id: str
    source: ParsedFunction
    module: str
    image_params: list[WrapperParam] = field(default_factory=list)
    scalar_params: list[WrapperParam] = field(default_factory=list)
    return_rule: Optional[TypeRule] = None  # None => void
    cpp_call: str = ""  # fully rendered "cv::Fn(a, b, c)" expression
    includes: set[str] = field(default_factory=set)
    guard_macro: Optional[str] = None  # propagated from ModuleDecls, e.g. THUNDER_HAS_IMG_HASH

    @property
    def output_is_image(self) -> bool:
        return self.return_rule is not None and self.return_rule.cpp_type == "Mat"

    @property
    def output_is_data(self) -> bool:
        return self.return_rule is not None and self.return_rule.cpp_type != "Mat"


class UnsupportedDeclaration(Exception):
    """Raised for a decl that passed filters.py but still can't build an IR node.

    Should be rare — filters.py is meant to catch these first — but this stays
    a hard error rather than a silent skip, since it means the two stages
    disagree about what's wrappable.
    """

def build_wrapper_spec(
        fn: ParsedFunction,
        *,
        op_overrides: dict[str, str] | None = None,
        guard_macro: str | None = None,
) -> WrapperSpec:
    if fn.return_type not in ("void", "") and resolve_type_rule(fn.return_type) is None:
        raise UnsupportedDeclaration(f"{fn.dotted_name}: unmapped return {fn.return_type!r}")

    image_params: list[WrapperParam] = []
    scalar_params: list[WrapperParam] = []
    call_args: list[str] = []

    image_idx = 0
    for arg in fn.args:
        rule = resolve_type_rule(arg.cpp_type)
        if rule is None:
            raise UnsupportedDeclaration(
                f"{fn.dotted_name}: unmapped arg {arg.name}:{arg.cpp_type!r}"
            )

        local_name = f"{arg.name}_"
        if rule.requires_registry:
            src = f"images[{image_idx}]"
            image_idx += 1
        else:
            src = arg.name

        decl = f"auto {local_name} = {rule.to_cpp_expr.format(src=src)};"
        param = WrapperParam(name=arg.name, rule=rule, cpp_local_decl=decl, call_expr=local_name)
        call_args.append(local_name)
        (image_params if rule.requires_registry else scalar_params).append(param)

    return_rule = resolve_type_rule(fn.return_type) if fn.return_type not in ("void", "") else None

    return WrapperSpec(
        op_id=build_op_id(fn, op_overrides),
        source=fn,
        module=fn.module,
        image_params=image_params,
        scalar_params=scalar_params,
        return_rule=return_rule,
        cpp_call=f"{'::'.join(fn.namespace_parts)}({', '.join(call_args)})",
        includes={fn.header} if fn.header else {f"opencv2/{fn.module}.hpp"},
        guard_macro=guard_macro,
    )
