#!/usr/bin/env python3
"""
pipeline.py — orchestrates hdr_parser -> normalize -> persist -> filter ->
type-map -> emit for one or more Thunder modules.

Layout this assumes (adjust the constants below to your actual checkout —
they're deliberately not hidden inside functions so a `diff` on this file
shows layout changes):

    vendor/hdr_parser.py                    <- pinned copy at repository root
    vendor/opencv/...                       <- either an OpenCV source checkout
                                                (has modules/<mod>/include/opencv2/...)
                                                or an installed distribution
                                                (has a flat opencv2/... folder) —
                                                auto-detected in enumerate_headers()
    tools/codegen/parsed/<module>.json      <- persisted stage-3 output
    tools/codegen/manifest.json             <- stage-6 summary, all modules
    src/generated/<module>_generated.{hpp,cpp}

Usage (run from tools/codegen/):
    python pipeline.py --opencv-tag 4.4.0 --header-root ../../vendor/opencv \\
        core imgproc
    python pipeline.py --opencv-tag 4.4.0 --header-root ../../vendor/opencv \\
        --guard THUNDER_HAS_IMG_HASH img_hash

Copy hdr_parser.py from your exact OpenCV tag into vendor/ first — see
the context notes: "not a fresh checkout, not a different version".
"""

from __future__ import annotations

import argparse
import hashlib
import sys
from pathlib import Path
from typing import Optional

from emit import write_manifest, write_module
from filters import filter_module
from ir import UnsupportedDeclaration, build_wrapper_spec
from schema import ModuleDecls, ParsedFunction

THIS_DIR = Path(__file__).resolve().parent
VENDOR_DIR = THIS_DIR.parent.parent / "vendor"  # repository-level vendor/
PARSED_DIR = THIS_DIR / "parsed"
MANIFEST_PATH = THIS_DIR / "manifest.json"
GENERATED_DIR = THIS_DIR.parent.parent / "src" / "generated"

DEFAULT_MODULES = ("core", "imgproc", "features2d", "objdetect", "photo")


def _sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _load_hdr_parser():
    """Imports the pinned hdr_parser.py from vendor/, not from PATH/site-packages.

    Deliberately explicit about *which* file gets imported — this is the file
    the context notes are warning about: "its regex-based parsing is written
    against the macro conventions of that exact release."
    """
    hdr_parser_path = VENDOR_DIR / "hdr_parser.py"
    if not hdr_parser_path.exists():
        sys.exit(
            f"Missing {hdr_parser_path}. Copy hdr_parser.py from "
            f"modules/python/src2/hdr_parser.py in your pinned OpenCV checkout."
        )
    sys.path.insert(0, str(VENDOR_DIR))
    import hdr_parser  # type: ignore  # noqa: E402

    return hdr_parser, _sha256(hdr_parser_path)


def _find_installed_include_dir(header_root: Path, max_depth: int = 4) -> Optional[Path]:
    """Searches header_root for a directory literally named 'opencv2', up to
    max_depth levels deep, and returns its parent — the include dir that
    hdr_parser-style paths (opencv2/<module>.hpp) are relative to.

    Install layouts vary by distro/version — plain `include/opencv2/...`,
    or the Linux multi-version layout `include/opencv4/opencv2/...` (which
    is what a `cmake --install` with OPENCV_INCLUDE_INSTALL_PATH=include/opencv4
    produces) — so this searches rather than assuming one fixed depth.
    """
    root_depth = len(header_root.parts)
    for path in sorted(header_root.rglob("opencv2")):
        if path.is_dir() and len(path.parts) - root_depth <= max_depth:
            return path.parent
    return None


def enumerate_headers(header_root: Path, module: str) -> list[Path]:
    """Every header for one module. hdr_parser does not follow #include
    chains, so this list has to be complete on its own — umbrella header
    plus every header nested under the module's own opencv2/<module>/ dir.

    Two OpenCV layouts are auto-detected, since both are plausible depending
    on whether vendor/opencv is a source checkout or an install:

      * source tree   (has a modules/ dir):
          modules/<module>/include/opencv2/<module>.hpp
          modules/<module>/include/opencv2/<module>/*.hpp
        This is what hdr_parser.py's own opencv_hdr_list debug constant
        assumes (paths like "../../core/include/opencv2/core.hpp").

      * installed / merged (has an opencv2/ dir somewhere under header_root,
        e.g. include/opencv2/ or include/opencv4/opencv2/):
          opencv2/<module>.hpp
          opencv2/<module>/*.hpp
    """
    if (header_root / "modules").is_dir():
        include_dir = header_root / "modules" / module / "include"
    else:
        include_dir = _find_installed_include_dir(header_root)
        if include_dir is None:
            sys.exit(
                f"Couldn't find an opencv2/ folder under {header_root} (searched "
                f"{4} levels deep), and there's no modules/ folder either. "
                f"Point --header-root at your OpenCV source checkout or install prefix."
            )

    module_dir = include_dir / "opencv2" / module
    headers = sorted(module_dir.rglob("*.hpp")) if module_dir.is_dir() else []
    umbrella = include_dir / "opencv2" / f"{module}.hpp"
    if umbrella.exists():
        headers.append(umbrella)
    if not headers:
        sys.exit(f"No headers found for module {module!r} under {header_root}")
    return headers


def _relative_include_path(header: Path) -> str:
    """'#include <...>' form, relative to the opencv2/ dir it lives under."""
    parts = header.parts
    if "opencv2" in parts:
        idx = parts.index("opencv2")
        return "/".join(parts[idx:])
    return header.name

def parse_module(hdr_parser_module, headers: list[Path], module: str) -> list[ParsedFunction]:
    parser = hdr_parser_module.CppHeaderParser()
    functions: list[ParsedFunction] = []
    for header in headers:
        rel_include = _relative_include_path(header)
        for raw_decl in parser.parse(str(header)):
            if raw_decl[0].startswith("enum "):
                continue
            functions.append(ParsedFunction.from_raw(raw_decl, module=module, header=rel_include))
    return functions

def _dedupe_op_ids(specs: list) -> list[tuple]:
    """Two distinct OpenCV overloads can render to an identical generated
    signature — image params are erased into the shared `images` vector,
    so only scalar params show up in the emitted C++ signature/name. When
    that happens, auto-suffix so both still compile; logged for review,
    since '_2' isn't a great permanent name — a real op_overrides entry
    is better once you've looked at what collided."""
    seen: dict[str, int] = {}
    renamed = []
    for spec in specs:
        count = seen.get(spec.op_id, 0) + 1
        seen[spec.op_id] = count
        if count > 1:
            original = spec.op_id
            spec.op_id = f"{original}_{count}"
            renamed.append((spec, f"{spec.source.dotted_name}: {original} -> {spec.op_id} "
                                  f"(scalar-signature collided with an earlier overload)"))
    return renamed

def run_module(
        module: str,
        *,
        hdr_parser_module,
        hdr_parser_sha256: str,
        header_root: Path,
        opencv_tag: str,
        guard_macro: str | None,
        op_overrides: dict[str, str],
) -> None:
    print(f"== {module} ==")

    headers = enumerate_headers(header_root, module)
    raw_functions = parse_module(hdr_parser_module, headers, module)
    print(f"  parsed:   {len(raw_functions)} declarations from {len(headers)} headers")

    decls = ModuleDecls(
        module=module,
        opencv_tag=opencv_tag,
        hdr_parser_sha256=hdr_parser_sha256,
        headers=tuple(str(h) for h in headers),
        functions=raw_functions,
        guard_macro=guard_macro,
    )
    parsed_path = decls.save(PARSED_DIR)
    print(f"  persisted: {parsed_path}")

    filtered = filter_module(decls.functions, decls.known_class_dotted_names())
    print(f"  filtered: {len(filtered.accepted)} kept, {len(filtered.rejected)} rejected")
    
    specs = []
    build_errors = []
    for fn in filtered.accepted:
        try:
            specs.append(
                build_wrapper_spec(
                    fn,
                    op_overrides=op_overrides,
                    guard_macro=guard_macro,
                )
            )
        except UnsupportedDeclaration as exc:
            build_errors.append(str(exc))

    if build_errors:
        print(f"  !! {len(build_errors)} accepted decls failed IR build (filters.py is out of "
              f"sync with type_map.py — treat as a bug, not expected output):")
        for msg in build_errors[:10]:
            print(f"       {msg}")

    collisions = _dedupe_op_ids(specs)
    if collisions:
        print(f"  !! {len(collisions)} op_id collision(s) auto-renamed (see {module}.collisions.txt)")
        (PARSED_DIR / f"{module}.collisions.txt").write_text(
            "\n".join(note for _, note in collisions)
        )

    hpp, cpp = write_module(specs, module, opencv_tag, GENERATED_DIR)
    print(f"  emitted:  {hpp.name}, {cpp.name}  ({len(specs)} ops)")

    if filtered.rejected:
        report_path = PARSED_DIR / f"{module}.rejected.txt"
        report_path.write_text(
            "\n".join(f"{fn.dotted_name}: {reason}" for fn, reason in filtered.rejected)
        )
        print(f"  rejects log: {report_path}  (review before assuming coverage is complete)")

    return specs


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("modules", nargs="*", default=list(DEFAULT_MODULES))
    ap.add_argument("--opencv-tag", required=True, help='e.g. "4.4.0"')
    ap.add_argument("--header-root", required=True, type=Path,
                    help="directory containing opencv2/ (e.g. vendor/opencv/include)")
    ap.add_argument("--guard", default=None,
                    help="wrap this run's output in #ifdef <macro> (for optional components)")
    args = ap.parse_args()

    hdr_parser_module, hdr_parser_sha256 = _load_hdr_parser()

    all_specs: dict[str, list] = {}
    for module in args.modules:
        all_specs[module] = run_module(
            module,
            hdr_parser_module=hdr_parser_module,
            hdr_parser_sha256=hdr_parser_sha256,
            header_root=args.header_root,
            opencv_tag=args.opencv_tag,
            guard_macro=args.guard,
            op_overrides={},  # fill in as you hit real overload collisions
        )

    manifest_path = write_manifest(all_specs, MANIFEST_PATH)
    print(f"\nmanifest: {manifest_path}")


if __name__ == "__main__":
    main()
