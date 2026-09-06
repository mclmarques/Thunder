"""
type_map.py — bridges hdr_parser's C++ type tokens to Thunder-facing types.

Two things are deliberately kept separate from schema.py:

1. This is the one file that needs hand-editing as new ops pull in new
   OpenCV types. Everything else in the pipeline should be mechanical.
2. UMat/GPU exclusion lives here as data (a substring denylist), not as
   scattered `if` checks in the generator — hdr_parser doesn't run a real
   preprocessor, so #ifdef-guarded UMat/cuda overloads show up in its
   output even though WITH_CUDA=OFF. We filter on the parsed type string.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Optional


# Type tokens that make a declaration unwrappable in this build, no matter
# which module it came from. Substring match against the raw cpp_type.
EXCLUDED_TYPE_SUBSTRINGS: tuple[str, ...] = (
    "UMat",
    "cuda::",
    "gpu::",
    "ogl::",
    "GpuMat",
)


@dataclass(frozen=True)
class TypeRule:
    cpp_type: str  # hdr_parser's normalized token, e.g. "Mat", "double", "vector_Point2f"
    thunder_lua_type: str  # what a Lua plugin author sees: "Image", "number", "string", "table"
    cpp_param_type: str  # how it appears in the generated wrapper's C++ signature
    to_cpp_expr: str  # {src} -> local C++ value; template, see build_wrapper_spec()
    from_cpp_expr: Optional[str] = None  # native C++ value -> wrapper output, for return types
    requires_registry: bool = False  # true for Mat/Image: needs `ImageRegistry& reg` in scope
    excluded: bool = False
    cpp_local_type: str = ""
    is_image_vector: bool = False


# The core registry. Deliberately small and explicit rather than "clever" —
# each entry is a decision someone can review in a diff.
TYPE_RULES: dict[str, TypeRule] = {
    "Mat": TypeRule(
        cpp_type="Mat",
        thunder_lua_type="Image",
        cpp_param_type="const thunder::Image&",
        to_cpp_expr="thunder::toMat({src}, reg)",
        from_cpp_expr="thunder::fromMat({src}, reg)",
        requires_registry=True,
        cpp_local_type="cv::Mat",
    ),
    "bool": TypeRule("bool", "boolean", "bool", "{src}", "{src}",
                     cpp_local_type="bool"),
    "int": TypeRule("int", "number", "int", "{src}", "static_cast<double>({src})",
                    cpp_local_type="int"),
    "float": TypeRule("float", "number", "float", "{src}", "static_cast<double>({src})",
                      cpp_local_type="float"),
    "double": TypeRule("double", "number", "double", "{src}", "{src}",
                       cpp_local_type="double"),
    "size_t": TypeRule("size_t", "number", "size_t", "{src}", "static_cast<double>({src})",
                       cpp_local_type="size_t"),
    "String": TypeRule("String", "string", "const std::string&", "{src}", "{src}",
                       cpp_local_type="std::string"),
    "Size": TypeRule(
        "Size", "table", "cv::Size",
        "cv::Size(static_cast<int>({src}.width), static_cast<int>({src}.height))",
        "std::vector<double>{{static_cast<double>({src}.width), static_cast<double>({src}.height)}}",
        cpp_local_type="cv::Size",
    ),
    "Scalar": TypeRule(
        "Scalar", "table", "cv::Scalar",
        "cv::Scalar({src}[0], {src}[1], {src}[2], {src}[3])",
        "std::vector<double>{{{src}[0], {src}[1], {src}[2], {src}[3]}}",
        cpp_local_type="cv::Scalar",
    ),
    "Point": TypeRule(
        "Point", "table", "cv::Point",
        "cv::Point(static_cast<int>({src}.x), static_cast<int>({src}.y))",
        "std::vector<double>{{static_cast<double>({src}.x), static_cast<double>({src}.y)}}",
        cpp_local_type="cv::Point",
    ),
    "Rect": TypeRule(
        "Rect", "table", "cv::Rect",
        "cv::Rect({src}.x, {src}.y, {src}.width, {src}.height)",
        "std::vector<double>{{static_cast<double>({src}.x), static_cast<double>({src}.y), static_cast<double>({src}.width), static_cast<double>({src}.height)}}",
        cpp_local_type="cv::Rect",
    ),
    "vector_int": TypeRule("vector_int", "table", "std::vector<int>", "{src}", "{src}",
                           cpp_local_type="std::vector<int>"),
    "vector_float": TypeRule("vector_float", "table", "std::vector<float>", "{src}", "{src}",
                             cpp_local_type="std::vector<float>"),
    "vector_double": TypeRule("vector_double", "table", "std::vector<double>", "{src}", "{src}",
                              cpp_local_type="std::vector<double>"),
    "vector_Mat": TypeRule(
        cpp_type="vector_Mat",
        thunder_lua_type="table",
        cpp_param_type="const std::vector<thunder::Image>&",
        to_cpp_expr="thunder::toMatVector({src}, reg)",
        from_cpp_expr="thunder::fromMatVector(std::move({src}), reg)",
        requires_registry=True,
        cpp_local_type="std::vector<cv::Mat>",
        is_image_vector=True,
    ),
}


def is_excluded_type(cpp_type: str) -> bool:
    return any(token in cpp_type for token in EXCLUDED_TYPE_SUBSTRINGS)


def resolve_type_rule(cpp_type: str) -> Optional[TypeRule]:
    """Returns the TypeRule for a parsed type token, or None if unmapped.

    None is a legitimate, expected result early on — it means "the generator
    doesn't know this type yet", which filters.py turns into a skip-and-report
    rather than a crash. Add the missing TypeRule here once you've decided
    how it should marshal, rather than special-casing it downstream.
    """
    if is_excluded_type(cpp_type):
        return None
    return TYPE_RULES.get(cpp_type)
