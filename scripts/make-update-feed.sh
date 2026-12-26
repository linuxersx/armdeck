#!/usr/bin/env python3
# Generate an armdeck-update online feed JSON from update bundles.
# 从更新包 tar 生成 armdeck-update 在线更新源（armdeck-update.json）。
import argparse
import hashlib
import json
import os
import sys
import tarfile


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def read_manifest(path):
    with tarfile.open(path, "r:*") as tf:
        for name in ("armdeck-update/manifest.json", "manifest.json"):
            try:
                member = tf.getmember(name)
            except KeyError:
                continue
            f = tf.extractfile(member)
            if f is None:
                continue
            return json.loads(f.read().decode("utf-8"))
    raise RuntimeError("manifest.json not found in %s" % path)


def main():
    ap = argparse.ArgumentParser(description="Build ArmDeck online update feed JSON")
    ap.add_argument("--out", required=True, help="output feed JSON path")
    ap.add_argument("--url-prefix", required=True, help="URL prefix where bundle files are hosted")
    ap.add_argument("--version", default="", help="feed version (default: highest manifest version)")
    ap.add_argument("--notes", default="", help="feed notes")
    ap.add_argument("bundles", nargs="+", help="armdeck-offline-*.tar bundles")
    args = ap.parse_args()

    prefix = args.url_prefix.rstrip("/") + "/"
    assets = []
    versions = []
    for path in args.bundles:
        if not os.path.isfile(path):
            sys.exit("missing bundle: %s" % path)
        manifest = read_manifest(path)
        mode = manifest.get("mode", "")
        version = manifest.get("version", "")
        if not mode or not version:
            sys.exit("manifest missing mode/version: %s" % path)
        name = os.path.basename(path)
        assets.append({
            "mode": mode,
            "version": version,
            "url": prefix + name,
            "sha256": sha256_file(path),
            "size": os.path.getsize(path),
            "layout": int(manifest.get("layout", 2) or 2),
            "notes": manifest.get("notes", ""),
        })
        versions.append(version)

    feed = {
        "schema": 1,
        "version": args.version or max(versions),
        "notes": args.notes,
        "assets": assets,
    }
    out_dir = os.path.dirname(os.path.abspath(args.out))
    os.makedirs(out_dir, exist_ok=True)
    tmp = args.out + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(feed, f, ensure_ascii=False, indent=2)
        f.write("\n")
    os.replace(tmp, args.out)
    print(">> %s (%d assets, version %s)" % (args.out, len(assets), feed["version"]))


if __name__ == "__main__":
    main()
