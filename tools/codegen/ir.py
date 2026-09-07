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
from typing import Literal, Optional

from schema import ParsedArg, ParsedFunction
from type_map import TypeRule, resolve_type_rule

Direction = Literal["in", "out", "inout"]


@dataclass
class WrapperParam:
    name: str
    rule: TypeRule
    direction: Direction = "in"
    cpp_local_decl: str = ""
    call_expr: str = ""


_NON_ALNUM = re.compile(r"[^A-Za-z0-9]+")

# The stable identity of *one overload*: positional (cpp_type, modifiers)
# pairs. Deliberately NOT arg names (hdr_parser doesn't guarantee those are
# meaningful or distinct across overloads) and NOT the emitted C++ wrapper
# signature either (that's erased of Mat/vector_Mat shape by the time
# WrapperSpec exists — see emit.py's "image params are erased into the
# shared `images` vector" note). Has to be computed straight from the raw
# ParsedFunction, before any of that erasure happens.
FunctionSignature = tuple[tuple[str, tuple[str, ...]], ...]

# A plain dotted_name ("cv.foo") key renames *every* overload of foo
# identically — only meaningful when foo has exactly one overload. A
# (dotted_name, signature) tuple key targets exactly one overload — required
# whenever two overloads of the same name need two different op ids, which
# is every real case _dedupe_op_ids finds. Both forms may appear in the same
# overrides dict; the signature-keyed form is checked first.
OpOverrideKey = str | tuple[str, FunctionSignature]


def function_signature(fn: ParsedFunction) -> FunctionSignature:
    """Positional (cpp_type, modifiers) tuple identifying one overload.

    Two overloads of the same OpenCV function always differ in this tuple —
    it's the only thing hdr_parser itself uses to tell them apart. Order
    matters (positional, matching call-site order); modifiers are included
    so two overloads with the same type list but different in/out direction
    on some arg still get distinct keys instead of colliding again.
    """
    return tuple((a.cpp_type, tuple(a.modifiers)) for a in fn.args)


def build_op_id(fn: ParsedFunction, overrides: dict[OpOverrideKey, str] | None = None) -> str:
    """Stable UPPER_SNAKE name for the Operation registry enum.

    CV_WRAP_AS is already baked into `fn.short_name` by hdr_parser, so the
    common case is mechanical. `overrides` exists for the rare collision
    (two overloads of the same OpenCV name that need distinct engine ops)
    or for a friendlier public name than the raw OpenCV one — keep it as an
    explicit, reviewable dict rather than inferring a scheme.

    Overload-safe lookup: a (dotted_name, signature) key is checked before a
    plain dotted_name key. dotted_name alone can't distinguish two overloads
    of the same function — see function_signature() — so keying only by
    dotted_name for an overloaded name just renames the collision instead of
    resolving it (both overloads would still map to the same new name).
    """
    if overrides:
        sig_key = (fn.dotted_name, function_signature(fn))
        if sig_key in overrides:
            return overrides[sig_key]
        if fn.dotted_name in overrides:
            return overrides[fn.dotted_name]
    # camelCase / PascalCase -> UPPER_SNAKE
    s = _NON_ALNUM.sub("_", fn.short_name)
    s = re.sub(r"(?<=[a-z0-9])(?=[A-Z])", "_", s)
    return s.upper()


def _pass_by_reference(arg: ParsedArg, rule: TypeRule) -> bool:
    """Decides call-site syntax for an out/inout param:
    True  -> pass the local by name:  foo_        (binds to a C++ reference,
             or to Mat's OutputArray/InputOutputArray proxy)
    False -> pass the local's address: &foo_       (a genuine C pointer param)
    """
    return rule.requires_registry or arg.is_reference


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

    @property
    def output_params(self) -> list[WrapperParam]:
        return [p for p in (self.image_params + self.scalar_params)
                if p.direction in ("out", "inout")]

    @property
    def has_output_params(self) -> bool:
        return bool(self.output_params)

    @property
    def image_output_param(self) -> Optional[WrapperParam]:
        matches = [p for p in self.output_params if p.rule.requires_registry]
        return matches[0] if matches else None

    @property
    def scalar_output_params(self) -> list[WrapperParam]:
        return [p for p in self.output_params if not p.rule.requires_registry]

    @property
    def primary_image_source(self) -> Optional[str]:
        """'return' | 'param' | None — where this op's single Image (if any) comes from."""
        if self.output_is_image:
            return "return"
        if self.image_output_param is not None:
            return "param"
        return None

    @property
    def image_output_is_vector(self) -> bool:
        p = self.image_output_param
        return p is not None and p.rule.is_image_vector

    @property
    def output_is_image_vector(self) -> bool:
        """Direct `vector<Mat>` return (no out param) — distinct from
        output_is_image, the single-Mat-return case."""
        return self.return_rule is not None and self.return_rule.is_image_vector


class UnsupportedDeclaration(Exception):
    """Raised for a decl that passed filters.py but still can't build an IR node.

    Should be rare — filters.py is meant to catch these first — but this stays
    a hard error rather than a silent skip, since it means the two stages
    disagree about what's wrappable.
    """


def _direction_of(arg: ParsedArg) -> Direction:
    if arg.is_input_output:
        return "inout"
    if arg.is_output:
        return "out"
    return "in"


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
    image_producers = 0  # guards against the multi-image case — see below

    image_idx = 0
    for arg in fn.args:
        rule = resolve_type_rule(arg.cpp_type)
        if rule is None:
            raise UnsupportedDeclaration(
                f"{fn.dotted_name}: unmapped arg {arg.name}:{arg.cpp_type!r}"
            )

        direction = _direction_of(arg)
        local_name = f"{arg.name}_"

        if direction == "in":
            if rule.requires_registry:
                if rule.is_image_vector:
                    # Whole flat `images` array *is* the vector — valid only when
                    # it's the sole image-bearing input (checked below).
                    src = "images"
                else:
                    src = f"images[{image_idx}]"
                    image_idx += 1
            else:
                src = arg.name
            decl = f"auto {local_name} = {rule.to_cpp_expr.format(src=src)};"
            call_expr = local_name

        elif direction == "inout":
            # Caller supplies a starting value — same source as `in` — but
            # the final value also gets reported back (see WrapperSpec
            # .output_params). Mutated in place, so it needs a named,
            # writable local rather than `auto` bound to a temporary.
            if rule.requires_registry:
                if rule.is_image_vector:
                    # No defined Thunder semantics yet for "mutate images[]
                    # in place as a vector<Mat> and report it back" — every
                    # real vector_Mat case in core/imgproc is one-directional
                    # (in for merge, out for split). Reject explicitly.
                    raise UnsupportedDeclaration(
                        f"{fn.dotted_name}: inout vector_Mat has no defined "
                        f"Thunder semantics yet — not supported"
                    )
                src = f"images[{image_idx}]"
                image_idx += 1
                decl = f"cv::Mat {local_name} = {rule.to_cpp_expr.format(src=src)};"
            else:
                decl = f"{rule.cpp_local_type} {local_name} = {rule.to_cpp_expr.format(src=arg.name)};"
            call_expr = local_name if _pass_by_reference(arg, rule) else f"&{local_name}"

        else:
            # "out" — nothing to convert; the function fills this in
            local_type = rule.cpp_local_type or rule.cpp_param_type
            decl = f"{local_type} {local_name}{{}};"
            call_expr = local_name if _pass_by_reference(arg, rule) else f"&{local_name}"

        param = WrapperParam(
            name=arg.name, rule=rule, direction=direction,
            cpp_local_decl=decl, call_expr=call_expr,
        )
        call_args.append(call_expr)
        (image_params if rule.requires_registry else scalar_params).append(param)

        # Per-arg producer count — an out/inout Mat OR vector_Mat arg both
        # count as "this function hands back image data via a param".
        if rule.requires_registry and direction in ("out", "inout"):
            image_producers += 1

    # vector_Mat support: "whole images[] array = the vector" is only
    # unambiguous when the vector is the sole image-bearing *input* — see
    # vector_Mat design notes.
    vector_inputs = [p for p in image_params
                     if p.direction in ("in", "inout") and p.rule.is_image_vector]
    scalar_inputs = [p for p in image_params
                     if p.direction in ("in", "inout") and not p.rule.is_image_vector]

    if vector_inputs and scalar_inputs:
        raise UnsupportedDeclaration(
            f"{fn.dotted_name}: mixes a vector_Mat input with a scalar Mat "
            f"input — ambiguous split point between the flat `images` array "
            f"and the vector; not yet supported"
        )
    if len(vector_inputs) > 1:
        raise UnsupportedDeclaration(
            f"{fn.dotted_name}: more than one vector_Mat input — no defined "
            f"way to split `images` between them"
        )

    # return_rule only exists from this point on — this check has to live
    # here, after the loop, not inside it.
    return_rule = resolve_type_rule(fn.return_type) if fn.return_type not in ("void", "") else None
    if return_rule is not None and return_rule.requires_registry:
        image_producers += 1

    if image_producers > 1:
        raise UnsupportedDeclaration(
            f"{fn.dotted_name}: produces more than one Image (Mat return + Mat "
            f"out/inout param, or 2+ Mat out/inout params) — needs the multi-image "
            f"result path, not yet supported (see vector_Mat design work)"
        )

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