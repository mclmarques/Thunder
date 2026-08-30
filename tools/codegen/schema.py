"""
schema.py — typed representations of what hdr_parser.py hands back.

hdr_parser.py (pinned copy from your OpenCV 4.4.0 tree) emits raw Python
lists, not objects. Per its own docstring:

    decl = [funcname, return_value_type, modifiers, args,
            original_return_type, docstring]
    arg  = [argtype, argname, default_value, arg_modifiers]

funcname is dotted: "cv.GaussianBlur" (free function),
"cv.SimpleBlobDetector.create" (static factory / method), or
"class cv.Feature2D" (a class declaration itself, not a callable).

We convert that into ParsedFunction/ParsedArg immediately after parsing,
so nothing downstream ever touches a raw hdr_parser tuple again.
"""

from __future__ import annotations

import dataclasses
import json
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Optional


# ---------------------------------------------------------------------------
# Arg-level modifiers (confirmed against hdr_parser.py 4.4.0, parse_arg()):
#   /O    -> CV_OUT              output argument
#   /IO   -> CV_IN_OUT           input+output argument
#   /C    -> "const" in the type text
#   /Ref  -> "&" in the type text (passed/returned by reference)
#   /A n  -> CV_CARRAY(n)        C array with a separate length arg "n"
#   /CA n -> CV_CUSTOM_CARRAY(n) same, custom-counted
#
# Decl-level modifiers (parse_stmt(), various):
#   /S    static method
#   /C    const method
#   /V    virtual
#   /PV   pure virtual
#   /RW   CV_PROP_RW property (read/write); plain CV_PROP omits this
# ---------------------------------------------------------------------------

ARG_MOD_OUTPUT = "/O"
ARG_MOD_INOUT = "/IO"
ARG_MOD_CONST = "/C"
ARG_MOD_REF = "/Ref"

DECL_MOD_STATIC = "/S"
DECL_MOD_CONST_METHOD = "/C"


@dataclass(frozen=True)
class ParsedArg:
    cpp_type: str
    name: str
    default: Optional[str] = None
    modifiers: tuple[str, ...] = ()

    @property
    def is_output(self) -> bool:
        return ARG_MOD_OUTPUT in self.modifiers

    @property
    def is_input_output(self) -> bool:
        return ARG_MOD_INOUT in self.modifiers

    @property
    def is_const(self) -> bool:
        return ARG_MOD_CONST in self.modifiers

    @property
    def is_reference(self) -> bool:
        return ARG_MOD_REF in self.modifiers

    @property
    def has_default(self) -> bool:
        return bool(self.default)

    @classmethod
    def from_raw(cls, raw: list[Any]) -> "ParsedArg":
        cpp_type, name, default, mods = raw
        return cls(
            cpp_type=cpp_type,
            name=name,
            default=(default or None),
            modifiers=tuple(mods or ()),
        )


@dataclass(frozen=True)
class ParsedFunction:
    dotted_name: str  # raw funcname straight from hdr_parser, e.g. "cv.Feature2D.detect"
    return_type: str
    args: tuple[ParsedArg, ...]
    modifiers: tuple[str, ...] = ()
    original_return_type: Optional[str] = None
    module: str = ""  # filled in by the caller (core/imgproc/features2d/...), not by hdr_parser
    header: str = ""  # NEW — the exact header this decl came from
    docstring: Optional[str] = None

    # --- derived, convenience only -----------------------------------
    @property
    def namespace_parts(self) -> tuple[str, ...]:
        return tuple(self.dotted_name.split("."))

    @property
    def short_name(self) -> str:
        """Last path component — the callable's own name (CV_WRAP_AS already applied)."""
        return self.namespace_parts[-1]

    @property
    def class_name(self) -> Optional[str]:
        """Owning class, e.g. 'Feature2D' for 'cv.Feature2D.detect'. None for free functions."""
        parts = self.namespace_parts
        return parts[-2] if len(parts) > 2 else None

    @property
    def is_class_declaration(self) -> bool:
        """True for 'class cv.Foo' / 'struct cv.Foo' entries — not a callable."""
        return self.dotted_name.startswith(("class ", "struct "))

    @property
    def is_static(self) -> bool:
        return DECL_MOD_STATIC in self.modifiers

    @property
    def is_const_method(self) -> bool:
        return self.class_name is not None and DECL_MOD_CONST_METHOD in self.modifiers

    @property
    def is_free_function(self) -> bool:
        return self.class_name is None and not self.is_class_declaration

    @classmethod
    def from_raw(cls, raw: list[Any], module: str, header: str = "") -> "ParsedFunction":
        dotted_name, return_type, modifiers, args, original_return_type, docstring = (
                list(raw) + [None] * (6 - len(raw))
        )[:6]
        return cls(
            dotted_name=dotted_name,
            return_type=return_type or "",
            args=tuple(ParsedArg.from_raw(a) for a in (args or ())),
            modifiers=tuple(modifiers or ()),
            original_return_type=original_return_type,
            module=module,
            header=header,
            docstring=docstring,
        )


@dataclass
class ModuleDecls:
    """Everything parsed from one module's header set, ready to persist to JSON."""

    module: str  # "core" | "imgproc" | "features2d" | "objdetect" | "photo" | "img_hash"
    opencv_tag: str  # exact git tag/commit the headers + hdr_parser.py came from, e.g. "4.4.0"
    hdr_parser_sha256: str  # hash of the copied hdr_parser.py itself
    headers: tuple[str, ...]  # exact file list handed to the parser, for reproducibility
    functions: list[ParsedFunction] = field(default_factory=list)
    guard_macro: Optional[str] = None  # e.g. "THUNDER_HAS_IMG_HASH" for optional components

    def known_class_dotted_names(self) -> frozenset[str]:
        """Dotted paths of actual `class`/`struct` decls in this module.

        hdr_parser's dotted names don't distinguish a C++ namespace from a
        class — "cv.cuda.GaussianBlur" and "cv.Feature2D.detect" have the
        same shape even though "cuda" is a namespace and "Feature2D" is a
        class. filters.py needs this set to tell them apart instead of
        guessing from dot-count alone.
        """
        return frozenset(
            f.dotted_name.split(" ", 1)[1]
            for f in self.functions
            if f.is_class_declaration
        )

    def to_json_dict(self) -> dict:
        return {
            "module": self.module,
            "opencv_tag": self.opencv_tag,
            "hdr_parser_sha256": self.hdr_parser_sha256,
            "headers": list(self.headers),
            "guard_macro": self.guard_macro,
            "functions": [dataclasses.asdict(f) for f in self.functions],
        }

    def save(self, out_dir: Path) -> Path:
        out_dir.mkdir(parents=True, exist_ok=True)
        path = out_dir / f"{self.module}.json"
        path.write_text(json.dumps(self.to_json_dict(), indent=2, sort_keys=True))
        return path

    @classmethod
    def load(cls, path: Path) -> "ModuleDecls":
        raw = json.loads(path.read_text())
        functions = [
            ParsedFunction(
                dotted_name=f["dotted_name"],
                return_type=f["return_type"],
                args=tuple(ParsedArg(**a) for a in f["args"]),
                modifiers=tuple(f["modifiers"]),
                original_return_type=f.get("original_return_type"),
                module=f["module"],
                docstring=f.get("docstring"),
            )
            for f in raw["functions"]
        ]
        return cls(
            module=raw["module"],
            opencv_tag=raw["opencv_tag"],
            hdr_parser_sha256=raw["hdr_parser_sha256"],
            headers=tuple(raw["headers"]),
            functions=functions,
            guard_macro=raw.get("guard_macro"),
        )
