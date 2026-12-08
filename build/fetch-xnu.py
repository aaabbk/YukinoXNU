#!/usr/bin/env python3
"""Fetch the pinned, unmodified XNU source on macOS or Linux. Never build it here."""
import json
import shutil
from pathlib import Path
import subprocess


def manifest_path(root):
    """The kernel build chooses the generation; a hand run keeps the default pin."""
    import os
    generation = os.environ.get("YUKINO_XNU_SOURCE", "8796")
    return root / ("xnu/source.json" if generation == "8796" else f"xnu/source-{generation}.json")


def main():
    root = Path(__file__).resolve().parent.parent
    source = json.loads(manifest_path(root).read_text())
    destination = root / source["directory"]

    def git(*args):
        return subprocess.check_output(["git", "-C", str(destination), *args], text=True).strip()

    def checkout():
        if destination.exists():
            shutil.rmtree(destination)
        destination.mkdir(parents=True)
        git("init", "--quiet")
        git("remote", "add", "origin", source["repository"])
        git("fetch", "--quiet", "--depth=1", "origin", "refs/tags/" + source["tag"])
        if git("rev-parse", "FETCH_HEAD^{commit}") != source["commit"]:
            raise ValueError("upstream tag no longer matches pin; refusing checkout")
        git("-c", "advice.detachedHead=false", "checkout", "--quiet", "--detach", source["commit"])

    if destination.exists() and not (destination / ".git").is_dir():
        checkout()
    elif destination.exists() and (git("rev-parse", "HEAD") != source["commit"]
                                   or git("status", "--porcelain")):
        # This directory is a build cache. A checkout of another generation, or a
        # dirty one, carries no work of its own, so replace it instead of failing.
        print(f"Replacing {destination}: checkout is not the pinned revision", flush=True)
        checkout()
    elif not destination.exists():
        checkout()

    report = root / "out/xnu/source.json"
    report.parent.mkdir(parents=True, exist_ok=True)
    report.write_text(json.dumps({**source, "path": str(destination), "clean": True,
                                  "compiled": False}, indent=2) + "\n")
    print(f"Unmodified XNU {source['tag']}: {destination}")
    print("Source fetch only; kernel build dependencies and the MT6985 port are separate.")


if __name__ == "__main__":
    main()
