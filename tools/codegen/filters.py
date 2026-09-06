"""
filters.py — decides which ParsedFunctions are Tier 0 wrapper candidates.

CV_WRAP/CV_WRAP_AS/CV_EXPORTS_W filtering is already done for you by
hdr_parser.py — it only surfaces the Python/Java-bindings API surface to
begin with. This file layers Thunder-specific policy on top of that:

  * drop UMat/GPU-typed overloads (WITH_CUDA=OFF; see type_map.py)
  * drop bare class declarations (not callable)
  * drop instance methods, for now (open question — see below)
  * drop anything whose args/return type we don't have a TypeRule for yet,
    but keep a record of *why*, so gaps are visible instead of silent

Open design question this file punts on rather than guesses at:
Several modules you're targeting (features2d, objdetect) are built around
stateful class-based APIs — SimpleBlobDetector, CascadeClassifier, and
friends — where you construct an object once and call methods on it many
times. That doesn't fit the stateless Image-in/Image-out shape your
Operation registry sketch implies (BLUR, INCREASE_CONTRAST, HISTOGRAM,
HASHCOMPUTE). Two ways to resolve it, and this file currently takes the
first:

  (a) Tier 0 wraps free functions and static factory/utility calls only;
      class-based algorithm objects get their own handle mechanism
      (parallel to ImageHandle) as a later, deliberate addition.
  (b) Extend WrapperSpec now to carry an implicit "self" handle and accept
      the extra registry/lifecycle work up front.

WRAPPABLE_CLASS_METHODS toggles between them — flip it once you've decided.
"""

from __future__ import annotations

from dataclasses import dataclass, field

from schema import ParsedFunction
from type_map import resolve_type_rule

# See module docstring. False = policy (a): free functions + static only.
WRAPPABLE_CLASS_METHODS = False

# Functions CV_WRAP exposes that Thunder still shouldn't generate a wrapper
# for — lifecycle/IO/debug functions that don't fit the Image-op model even
# though they're plain free functions. Extend as you find more.
NAME_DENYLIST: frozenset[str] = frozenset({
    "cv.setBreakOnError",
    "cv.setUseOptimized",
    "cv.useOptimized",
    "cv.setNumThreads",
    "cv.getNumThreads",
})

# Test/introspection helpers OpenCV exposes purely to exercise its own
# Python-bindings generator (stringify a single arg's type info) — not
# real image operations. ~10 of these share this prefix.
NAME_DENYLIST_PREFIXES: tuple[str, ...] = (
    "cv.utils.dump",
)

@dataclass
class FilterResult:
    accepted: list[ParsedFunction] = field(default_factory=list)
    # (function, reason) — kept for a review report, not silently dropped
    rejected: list[tuple[ParsedFunction, str]] = field(default_factory=list)


def _is_real_instance_method(fn: ParsedFunction, known_classes: frozenset[str]) -> bool:
    """True only if fn's parent path is a *known class*, not just any dotted
    prefix — see ModuleDecls.known_class_dotted_names(). Without this check,
    "cv.cuda.GaussianBlur" (a namespaced free function) would be misread as
    an instance method of a class called "cuda"."""
    if fn.class_name is None or fn.is_static:
        return False
    parent_path = ".".join(fn.namespace_parts[:-1])
    return parent_path in known_classes


def _reject_reason(fn: ParsedFunction, known_classes: frozenset[str]) -> str | None:
    """Returns a reason string if `fn` should be rejected, else None."""
    if fn.is_class_declaration:
        return "class declaration, not callable"

    if fn.dotted_name in NAME_DENYLIST:
        return "explicitly denylisted"

    if any(fn.dotted_name.startswith(p) for p in NAME_DENYLIST_PREFIXES):
        return "binding-generator test/debug helper, not a real op"

    if _is_real_instance_method(fn, known_classes) and not WRAPPABLE_CLASS_METHODS:
        return "instance method — needs an object-handle mechanism (see module docstring)"

    if resolve_type_rule(fn.return_type) is None and fn.return_type not in ("void", ""):
        return f"unmapped or excluded return type: {fn.return_type!r}"

    for arg in fn.args:
        if resolve_type_rule(arg.cpp_type) is None:
            return f"unmapped or excluded arg type: {arg.name}: {arg.cpp_type!r}"

    return None


def filter_module(
    functions: list[ParsedFunction], known_classes: frozenset[str] = frozenset()
) -> FilterResult:
    result = FilterResult()
    for fn in functions:
        reason = _reject_reason(fn, known_classes)
        if reason is None:
            result.accepted.append(fn)
        else:
            result.rejected.append((fn, reason))
    return result
