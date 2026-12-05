#!/usr/bin/env python3
"""Print the LICENSES.txt notice block for AccessKit and the Rust code it links.

The block covers every crate the AccessKit C static library links on each
shipped target, and the parts of the Rust standard library that go in with it,
taken from the pinned Rust toolchain's rust-src. Notice files are reproduced as
the crates ship them, with identical texts printed once.

Usage, with the toolchain in RUST_TOOLCHAIN installed with rust-src and a
configured build tree:

  tools/accesskit-notices.py --source build/_deps/accesskit-c/src \\
      --toolchain "$(rustup run 1.87.0 rustc --print sysroot)" \\
      --cargo-home /some/scratch/cargo-home > notices.txt

Then replace the AccessKit block in LICENSES.txt with the output. The scratch
CARGO_HOME needs network access once, for the crates of every target; the
standard library workspace is read through RUSTC_BOOTSTRAP=1, since its
manifest uses unstable cargo features. Nothing is built.
"""

import argparse
import html
import json
import os
import re
import subprocess
import sys
import urllib.request
from pathlib import Path

TARGETS = [
    ("x86_64-unknown-linux-gnu", "Linux x86_64"),
    ("aarch64-unknown-linux-gnu", "Linux arm64"),
    ("aarch64-apple-darwin", "macOS arm64"),
    ("x86_64-pc-windows-msvc", "Windows x64"),
]
NOTICE_FILE = re.compile(r"^(licen[cs]e|copying|copyright|notice|unlicense)", re.IGNORECASE)
RULE = "-" * 80
# The LGPL text in accesskit-c covers its Meson build helpers (meson/*.py),
# which this build never runs; the library itself is MIT OR Apache-2.0.
SKIPPED = {("accesskit-c", "COPYING.LIB")}


def metadata(cargo, manifest, target, cargo_home, extra=(), bootstrap=False):
    env = dict(os.environ, CARGO_HOME=str(cargo_home))
    if bootstrap:
        env["RUSTC_BOOTSTRAP"] = "1"
    out = subprocess.run(
        [cargo, "metadata", "--format-version", "1", "--locked",
         "--manifest-path", str(manifest), "--filter-platform", target, *extra],
        env=env, check=True, capture_output=True, text=True).stdout
    return json.loads(out)


def runtime_closure(meta, roots):
    """Packages reachable from roots over normal (not build or dev) edges."""
    nodes = {n["id"]: n for n in meta["resolve"]["nodes"]}
    packages = {p["id"]: p for p in meta["packages"]}
    by_name = {}
    for p in meta["packages"]:
        by_name.setdefault(p["name"], []).append(p["id"])
    todo = [i for r in roots for i in by_name.get(r, []) if i in nodes]
    seen = set()
    while todo:
        pid = todo.pop()
        if pid in seen:
            continue
        seen.add(pid)
        for dep in nodes[pid]["deps"]:
            if any(k["kind"] is None for k in dep["dep_kinds"]) \
                    and not is_proc_macro(packages[dep["pkg"]]):
                todo.append(dep["pkg"])
    return [packages[i] for i in seen]


def is_proc_macro(package):
    """A proc-macro runs inside the compiler and links into nothing shipped."""
    return any("proc-macro" in t["kind"] for t in package["targets"])


def normalise(text):
    lines = [l.rstrip() for l in text.replace("\r\n", "\n").replace("\r", "\n").split("\n")]
    while lines and not lines[0]:
        lines.pop(0)
    while lines and not lines[-1]:
        lines.pop()
    out = []
    for line in lines:
        if line or (out and out[-1]):
            out.append(line.expandtabs(8))
    return "\n".join(out)


def group(groups, text, owner):
    key = re.sub(r"\s+", " ", text.replace("https://", "http://")).strip()
    groups.setdefault(key, (text, []))[1].append(owner)


def notice_files(package):
    root = Path(package["manifest_path"]).parent
    found = {}
    for entry in sorted(root.iterdir()):
        if entry.is_file() and NOTICE_FILE.match(entry.name) \
                and (package["name"], entry.name) not in SKIPPED:
            found[entry.name] = entry
    if package.get("license_file"):
        extra = root / package["license_file"]
        if extra.is_file():
            found.setdefault(package["license_file"], extra)
    return found


def github_json(url):
    headers = {"Accept": "application/vnd.github+json", "User-Agent": "accesskit-notices"}
    if os.environ.get("GITHUB_TOKEN"):
        headers["Authorization"] = "Bearer " + os.environ["GITHUB_TOKEN"]
    with urllib.request.urlopen(urllib.request.Request(url, headers=headers)) as reply:
        return json.load(reply)


def upstream_notice_files(package):
    """Notice files from the commit a crate was published from, for a crate
    whose package left them out: the crate's own folder in the repository
    first, then each folder above it."""
    vcs = Path(package["manifest_path"]).parent / ".cargo_vcs_info.json"
    repo = re.match(r"https://github\.com/([^/]+/[^/.]+)", package.get("repository") or "")
    if not vcs.is_file() or not repo:
        return {}
    info = json.loads(vcs.read_text(encoding="utf-8"))
    sha = info["git"]["sha1"]
    parts = [p for p in info.get("path_in_vcs", "").split("/") if p]
    for depth in range(len(parts), -1, -1):
        folder = "/".join(parts[:depth])
        listing = github_json(f"https://api.github.com/repos/{repo.group(1)}/contents/"
                              f"{folder}?ref={sha}")
        found = {}
        for entry in listing:
            if entry["type"] == "file" and NOTICE_FILE.match(entry["name"]):
                with urllib.request.urlopen(entry["download_url"]) as reply:
                    text = reply.read().decode("utf-8", errors="replace")
                where = f"{repo.group(1)}@{sha[:12]}:{entry['path']}"
                found[where] = text
        if found:
            return found
    return {}


def in_tree_notice(toolchain):
    page = (toolchain / "share/doc/rust/COPYRIGHT-library.html").read_text(encoding="utf-8")
    start = page.index("In-tree files", page.index("In-tree files") + 1)
    end = page.index("Out-of-tree dependencies", start)
    text = html.unescape(re.sub(r"<[^>]+>", "", page[start:end]))
    lines = [l.strip() for l in text.splitlines() if l.strip()]
    out = []
    for line in lines[1:]:
        if line.startswith("File/Directory:") and out:
            out.append("")
        out.append(line)
    return "\n".join(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--source", type=Path, required=True,
                        help="accesskit-c source tree (holds Cargo.toml and Cargo.lock)")
    parser.add_argument("--toolchain", type=Path, required=True,
                        help="sysroot of the pinned Rust toolchain, with rust-src")
    parser.add_argument("--cargo-home", type=Path, required=True,
                        help="scratch CARGO_HOME for the crate downloads")
    args = parser.parse_args()

    cargo = str(args.toolchain / "bin" / ("cargo.exe" if os.name == "nt" else "cargo"))
    library = args.toolchain / "lib/rustlib/src/rust/library"
    version = subprocess.run([cargo, "--version"], check=True, capture_output=True,
                             text=True).stdout.split()[1]

    crates = {}      # (name, version) -> package
    on = {}          # (name, version) -> set of target labels
    std_side = set()
    for target, label in TARGETS:
        ak = metadata(cargo, args.source / "Cargo.toml", target, args.cargo_home)
        std = metadata(cargo, library / "Cargo.toml", target, args.cargo_home,
                       ("--features", "sysroot/backtrace"), bootstrap=True)
        for meta, roots, from_std in ((ak, ["accesskit-c"], False),
                                      (std, ["std", "panic_abort", "panic_unwind"], True)):
            for p in runtime_closure(meta, roots):
                if p["source"] is None and from_std:
                    continue  # in-tree standard library code, covered below
                key = (p["name"], p["version"])
                crates[key] = p
                on.setdefault(key, set()).add(label)
                if from_std:
                    std_side.add(key)

    # Texts that differ only in line breaks, spacing or http/https are one
    # license; the first one met is printed for all of them.
    groups = {}  # layout-free text -> (printed text, list of "name version: file")
    from_upstream = {}
    for key in sorted(crates):
        files = notice_files(crates[key])
        for fname, path in files.items():
            text = normalise(path.read_text(encoding="utf-8", errors="replace"))
            group(groups, text, f"{key[0]} {key[1]}: {fname}")
        if not files:
            fetched = upstream_notice_files(crates[key])
            if not fetched:
                sys.exit(f"{key[0]} {key[1]} ships no notice file and none was found upstream")
            from_upstream[key] = sorted(fetched)
            for where, text in fetched.items():
                group(groups, normalise(text), f"{key[0]} {key[1]}: {where}")

    labels = [label for _, label in TARGETS]
    out = []
    out.append("AccessKit crate inventory, generated by tools/accesskit-notices.py from")
    out.append(f"accesskit-c's Cargo.lock and the library/Cargo.lock of Rust {version}.")
    out.append("Columns: the targets a crate is linked on,")
    out.append("  " + ", ".join(f"{i + 1} = {l}" for i, l in enumerate(labels)) + ".")
    out.append("Crates marked std come from the Rust standard library's dependencies.")
    out.append("")
    width = max(len(f"{n} {v}") for n, v in crates)
    for key in sorted(crates):
        cols = "".join(str(i + 1) if l in on[key] else "." for i, l in enumerate(labels))
        lic = crates[key].get("license") or "see notice files"
        tag = "std" if key in std_side else ""
        out.append(f"  {key[0] + ' ' + key[1]:<{width}}  {cols} {tag:3}  {lic}")
    if from_upstream:
        out.append("")
        out.append("These crates were published without their notice files. The notices")
        out.append("below for them are taken from the repository commit each crate's")
        out.append(".cargo_vcs_info.json names (owner/repo@commit:path):")
        for (n, v), wheres in sorted(from_upstream.items()):
            out.append(f"  {n} {v}:")
            out.extend(f"    {where}" for where in wheres)

    blocks = [(sorted(owners), text) for text, owners in groups.values()]
    blocks.sort(key=lambda b: (b[0][0].lower(), b[1]))
    for owners, text in blocks:
        out.append("")
        out.append(RULE)
        out.append("Rust crate notice, as shipped by:")
        for owner in owners:
            out.append(f"  {owner}")
        out.append(RULE)
        out.append("")
        out.append(text)

    out.append("")
    out.append(RULE)
    out.append(f"Rust standard library {version} - in-tree notices")
    out.append("share/doc/rust/COPYRIGHT-library.html of the toolchain, \"In-tree files\"")
    out.append("section, as text. The MIT and Unicode-3.0 texts it names follow; the")
    out.append("Apache-2.0 text is reproduced earlier in this file.")
    out.append(RULE)
    out.append("")
    out.append(in_tree_notice(args.toolchain))
    for name in ("MIT.txt", "Unicode-3.0.txt", "BSD-2-Clause.txt"):
        out.append("")
        out.append(RULE)
        out.append(f"Rust standard library {version} - {name[:-4]}")
        out.append(f"share/doc/rust/licenses/{name} of the toolchain")
        out.append(RULE)
        out.append("")
        out.append(normalise((args.toolchain / "share/doc/rust/licenses" / name)
                             .read_text(encoding="utf-8")))
    sys.stdout.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
