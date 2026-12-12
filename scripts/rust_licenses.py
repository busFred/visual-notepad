#!/usr/bin/env python3
"""Writes the license texts of every Rust crate built into the app.

The crates are those `cargo tree -e normal` lists for core/ on each platform
the app is packaged for (dev-dependencies and build-time-only crates are not
built into it; proc-macro crates, which are, at build time, are included).
For each one the license files it ships (LICENSE*, COPYING*, NOTICE*,
THIRD_PARTY_* and the like, at the top of the crate) are copied into
resources/licenses/rust/<crate>-<version>/; a text several crates share is
kept once, by the first of them. resources/licenses/rust/README.md lists
every crate in core/Cargo.lock: those built into the app with their license
and texts, and those that are not.

merman's and RaTeX's crates point to resources/licenses/merman and
resources/licenses/ratex, which hold their texts (checked here against the
crates' own); crates that ship no license file take one from EXTRA below.

Run it after any change to core/Cargo.lock (core/tests/notices.rs fails
until then); it needs the crates' sources (a `cargo fetch` for every
platform; run offline):

  scripts/rust_licenses.py            write the texts and the README
  scripts/rust_licenses.py --check    only check they are up to date
"""
import argparse
import filecmp
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
core = os.path.join(root, "core")
licenses = os.path.join(root, "resources", "licenses")

# The platforms the app is packaged for (.github/workflows/build.yml).
TARGETS = [
    "x86_64-unknown-linux-gnu",
    "aarch64-unknown-linux-gnu",
    "x86_64-pc-windows-msvc",
    "x86_64-apple-darwin",
    "aarch64-apple-darwin",
]

# License files at the top of a crate.
LICENSE_NAME = re.compile(r"licen[cs]e|copying|copyright|notice|unlicense|third.party", re.I)
NOT_LICENSE = re.compile(r"\.(rs|toml|lock|json|ya?ml|sh|py)$", re.I)

# Texts for crates that ship none: crate -> (file in scripts/rust_licenses,
# where it is from).
EXTRA = {
    "layout-rs": ("layout-rs-LICENSE",
                  "https://github.com/nadavrot/layout/blob/70183cc6890be839cdbf45d36ff23d2f12b7d571/LICENSE "
                  "(the commit the crate was published from)"),
}


def merman_family(name):
    return name.startswith(("merman", "dugong")) or name in ("manatee", "roughr-merman")


def run(args):
    return subprocess.run(args, cwd=core, check=True, capture_output=True, text=True).stdout


def tree(kinds, target):
    """(name, version) of the crates `cargo tree` lists."""
    out = run(["cargo", "tree", "--offline", "--locked", "-e", kinds, "--target", target,
               "--prefix", "none", "-f", "{p}"])
    return {(m.group(1), m.group(2)) for m in re.finditer(r"^(\S+) v(\S+)", out, re.M)}


def built_crates():
    """(name, version) of every crate built into the app, on any of its
    platforms."""
    return set().union(*(tree("normal", target) for target in TARGETS))


def why_not_built(built):
    """Why each other crate in Cargo.lock is not built into the app."""
    why = {}
    for kinds, reason in [
        ("normal", "only on platforms the app is not built for"),
        ("normal,build", "only runs while the app is built (build scripts)"),
        ("all", "only for tests"),
    ]:
        for crate in tree(kinds, "all") - built:
            why.setdefault(crate, reason)
    return why


def lock_packages():
    with open(os.path.join(core, "Cargo.lock"), encoding="utf-8") as f:
        lock = f.read()
    packages = []
    for block in lock.split("[[package]]")[1:]:
        name = re.search(r'^name = "([^"]+)"', block, re.M).group(1)
        version = re.search(r'^version = "([^"]+)"', block, re.M).group(1)
        packages.append((name, version))
    return sorted(set(packages))


def license_files(crate_dir, license_file):
    """Relative paths of the license files a crate ships."""
    found = set()
    for entry in os.listdir(crate_dir):
        path = os.path.join(crate_dir, entry)
        if not LICENSE_NAME.search(entry) or NOT_LICENSE.search(entry):
            continue
        if os.path.isfile(path):
            found.add(entry)
        elif os.path.isdir(path):
            for dirpath, _, files in os.walk(path):
                for fn in files:
                    found.add(os.path.relpath(os.path.join(dirpath, fn), crate_dir).replace(os.sep, "/"))
    if license_file and os.path.isfile(os.path.join(crate_dir, license_file)):
        found.add(os.path.normpath(license_file).replace(os.sep, "/"))
    return sorted(found)


def read(path):
    with open(path, "rb") as f:
        return f.read()


def contents_under(folder):
    """The contents of every file under `folder`."""
    seen = set()
    for dirpath, _, files in os.walk(folder):
        for fn in files:
            seen.add(read(os.path.join(dirpath, fn)))
    return seen


def generate(out):
    meta = json.loads(run(["cargo", "metadata", "--offline", "--locked", "--format-version", "1"]))
    by_key = {(p["name"], p["version"]): p for p in meta["packages"]}
    built = built_crates()
    why = why_not_built(built)
    merman_texts = contents_under(os.path.join(licenses, "merman"))
    with open(os.path.join(licenses, "merman", "README.md"), encoding="utf-8") as f:
        merman_readme = f.read()
    with open(os.path.join(licenses, "ratex", "README.md"), encoding="utf-8") as f:
        ratex_readme = f.read()

    errors = []
    owner = {}  # sha256 of a text -> where it is kept (relative to `out`)
    rows, not_built = [], []
    for name, version in lock_packages():
        package = by_key.get((name, version))
        if name == "vn-core":
            not_built.append((name, version, "the app's own code (`LICENSE`)"))
            continue
        if (name, version) not in built:
            not_built.append((name, version, why.get((name, version), "in a feature the app leaves off")))
            continue
        if package is None:
            errors.append(f"{name} {version}: not in cargo metadata")
            continue
        license = package.get("license") or "see its license file"
        crate_dir = os.path.dirname(package["manifest_path"])
        files = license_files(crate_dir, package.get("license_file"))
        if merman_family(name):
            # Its texts are merman's bundle: the same, byte for byte.
            for rel in files:
                if read(os.path.join(crate_dir, rel)) not in merman_texts and not rel.endswith(".md"):
                    errors.append(f"{name} {version}: {rel} is not in resources/licenses/merman")
            if f"| {name} | {version} |" not in merman_readme:
                errors.append(f"{name} {version} is not in resources/licenses/merman/README.md")
            rows.append((name, version, license, ["../merman/README.md"]))
            continue
        if name.startswith("ratex"):
            if f"| {name} | {version} |" not in ratex_readme:
                errors.append(f"{name} {version} is not in resources/licenses/ratex/README.md")
            rows.append((name, version, license, ["../ratex/README.md", "../ratex/LICENSE"]))
            continue
        sources = [(rel, os.path.join(crate_dir, rel)) for rel in files]
        if not sources and name in EXTRA:
            sources = [("LICENSE", os.path.join(root, "scripts", "rust_licenses", EXTRA[name][0]))]
        if not sources:
            errors.append(f"{name} {version} ships no license file: add one to EXTRA")
            continue
        texts = []
        for rel, src in sources:
            data = read(src)
            digest = hashlib.sha256(data).hexdigest()
            if digest not in owner:
                # (No hidden files: granit-parser keeps its texts in `.licenses`.)
                kept = f"{name}-{version}/" + "/".join(part.lstrip(".") for part in rel.split("/"))
                path = os.path.join(out, kept)
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, "wb") as f:
                    f.write(data)
                owner[digest] = kept
            texts.append(owner[digest])
        rows.append((name, version, license, texts))

    if errors:
        sys.exit("\n".join(errors))

    lines = [
        "# Rust crates built into the app",
        "",
        "Generated by `scripts/rust_licenses.py` from `core/Cargo.lock`; do not edit.",
        "",
        "The app's core (`core/`) is built with the Rust crates below, on any of",
        "the platforms it is packaged for, at these versions. Each crate is under",
        "the license given (its own choice; where it offers a choice, any of them",
        "may be taken), and the texts it ships with are kept here, each text",
        "once: several crates may name the same file. merman's and RaTeX's crates",
        "are described, with their texts, in `../merman` and `../ratex`.",
        "Crates used only to build the app (procedural macros) are listed too.",
        "",
        "| Crate | Version | License | Texts |",
        "|---|---|---|---|",
    ]
    for name, version, license, texts in rows:
        lines.append(f"| {name} | {version} | {license} | {', '.join(f'`{t}`' for t in texts)} |")
    extra = [(n, src) for n, (_, src) in sorted(EXTRA.items()) if any(r[0] == n for r in rows)]
    if extra:
        lines += ["", "These crates ship no license file; their text is from their repository:", ""]
        lines += [f"- {n}: {src}" for n, src in extra]
    lines += [
        "",
        "## In `core/Cargo.lock`, not built into the app",
        "",
        "| Crate | Version | Why |",
        "|---|---|---|",
    ]
    lines += [f"| {name} | {version} | {why} |" for name, version, why in not_built]
    with open(os.path.join(out, "README.md"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    return len(rows), len(not_built), len(owner)


def same_tree(a, b):
    cmp = filecmp.dircmp(a, b)
    if cmp.left_only or cmp.right_only or cmp.funny_files:
        return False
    _, mismatch, errors = filecmp.cmpfiles(a, b, cmp.common_files, shallow=False)
    return not mismatch and not errors and all(same_tree(os.path.join(a, d), os.path.join(b, d)) for d in cmp.common_dirs)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true", help="only check that resources/licenses/rust is up to date")
    a = ap.parse_args()
    dest = os.path.join(licenses, "rust")
    with tempfile.TemporaryDirectory() as tmp:
        out = os.path.join(tmp, "rust")
        os.makedirs(out)
        crates, others, texts = generate(out)
        if a.check:
            if not os.path.isdir(dest) or not same_tree(out, dest):
                sys.exit("resources/licenses/rust is out of date: run scripts/rust_licenses.py")
            print(f"up to date: {crates} crates, {texts} texts")
            return
        if os.path.isdir(dest):
            shutil.rmtree(dest)
        shutil.copytree(out, dest)
    print(f"{crates} crates built into the app ({texts} texts), {others} others -> {dest}")


if __name__ == "__main__":
    main()
