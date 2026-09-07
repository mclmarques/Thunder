"""
op_overrides.py — the reviewable, checked-in source of truth for op ids that
build_op_id() can't derive mechanically from fn.short_name alone.

Every key here is one of:
  * a plain dotted_name string ("cv.foo")
      -> renames every overload of foo identically. Only correct when foo
         has exactly one overload reaching the wrapper generator; using this
         form on an overloaded name just moves the collision instead of
         resolving it (see ir.build_op_id's docstring).
  * a (dotted_name, signature) tuple, where signature is
    ir.function_signature(fn) — a positional tuple of (cpp_type, modifiers)
      -> targets exactly one overload. This is the form every real overload
         collision needs.

pipeline.py's _dedupe_op_ids() prints a ready-to-paste entry (in the second
form) for any collision it finds that isn't already covered here, straight
into <module>.collisions.txt — copy it in, rename REPLACE_ME to a name a
plugin author would actually understand, and re-run. As long as any
collision is still unresolved, run_module() fails the build rather than
silently emitting a numeric-suffixed name (pass --allow-unresolved-collisions
to override that for a quick local iteration, but never for a build whose
manifest/stubs will reach plugin authors).

Entries below were generated from the core/imgproc parse of OpenCV 4.4.0
(see core.collisions.txt / imgproc.collisions.txt) by reading each pair of
overloads out of parsed/<module>.json and naming them by what actually
differs between them.
"""

from __future__ import annotations

from ir import OpOverrideKey

OP_OVERRIDES: dict[OpOverrideKey, str] = {

    # --- core -----------------------------------------------------------

    # cv.divide has two shapes: Mat / Mat (elementwise), and
    # scalar / Mat (divide a constant by every element of a Mat).
    ("cv.divide", (
        ("Mat", ()), ("Mat", ()), ("Mat", ("/O",)), ("double", ()), ("int", ()),
    )): "DIVIDE_MATS",
    ("cv.divide", (
        ("double", ()), ("Mat", ()), ("Mat", ("/O",)), ("int", ()),
    )): "DIVIDE_SCALAR_BY_MAT",

    # cv.norm has a single-Mat form (norm of one array) and a two-Mat form
    # (norm of the difference between two arrays).
    ("cv.norm", (
        ("Mat", ()), ("int", ()), ("Mat", ()),
    )): "NORM",
    ("cv.norm", (
        ("Mat", ()), ("Mat", ()), ("int", ()), ("Mat", ()),
    )): "NORM_DIFF",

    # --- imgproc ----------------------------------------------------------

    # cv.Canny: the common image-based edge detector, vs. the variant that
    # takes precomputed x/y gradients instead of a source image.
    ("cv.Canny", (
        ("Mat", ()), ("Mat", ("/O",)), ("double", ()), ("double", ()),
        ("int", ()), ("bool", ()),
    )): "CANNY",
    ("cv.Canny", (
        ("Mat", ()), ("Mat", ()), ("Mat", ("/O",)), ("double", ()),
        ("double", ()), ("bool", ()),
    )): "CANNY_FROM_GRADIENTS",

    # cv.goodFeaturesToTrack: base corner-detector call, vs. the overload
    # that additionally exposes the Sobel aperture size used for the
    # underlying Harris/eigenvalue gradient computation.
    ("cv.goodFeaturesToTrack", (
        ("Mat", ()), ("Mat", ("/O",)), ("int", ()), ("double", ()),
        ("double", ()), ("Mat", ()), ("int", ()), ("bool", ()), ("double", ()),
    )): "GOOD_FEATURES_TO_TRACK",
    ("cv.goodFeaturesToTrack", (
        ("Mat", ()), ("Mat", ("/O",)), ("int", ()), ("double", ()),
        ("double", ()), ("Mat", ()), ("int", ()), ("int", ()), ("bool", ()),
        ("double", ()),
    )): "GOOD_FEATURES_TO_TRACK_WITH_GRADIENT_SIZE",

    # cv.connectedComponents: plain default-algorithm call, vs. the overload
    # that lets the caller pick the labeling algorithm (ccltype) — this is
    # the one hdr_parser tags with "=connectedComponentsWithAlgorithm".
    ("cv.connectedComponents", (
        ("Mat", ()), ("Mat", ("/O",)), ("int", ()), ("int", ()),
    )): "CONNECTED_COMPONENTS",
    ("cv.connectedComponents", (
        ("Mat", ()), ("Mat", ("/O",)), ("int", ()), ("int", ()), ("int", ()),
    )): "CONNECTED_COMPONENTS_WITH_ALGORITHM",

    # cv.applyColorMap: apply one of OpenCV's builtin named colormaps, vs.
    # apply a caller-supplied custom 256-entry color LUT.
    ("cv.applyColorMap", (
        ("Mat", ()), ("Mat", ("/O",)), ("int", ()),
    )): "APPLY_COLOR_MAP",
    ("cv.applyColorMap", (
        ("Mat", ()), ("Mat", ("/O",)), ("Mat", ()),
    )): "APPLY_COLOR_MAP_CUSTOM",

    # cv.rectangle: draw from two opposite corner points, vs. draw from a
    # single Rect.
    ("cv.rectangle", (
        ("Mat", ("/IO",)), ("Point", ()), ("Point", ()), ("Scalar", ("/C", "/Ref")),
        ("int", ()), ("int", ()), ("int", ()),
    )): "RECTANGLE_BY_POINTS",
    ("cv.rectangle", (
        ("Mat", ("/IO",)), ("Rect", ()), ("Scalar", ("/C", "/Ref")),
        ("int", ()), ("int", ()), ("int", ()),
    )): "RECTANGLE_BY_RECT",
}
