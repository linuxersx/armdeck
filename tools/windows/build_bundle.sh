#!/usr/bin/env bash
#
# 打包 Windows 便携版（解压即用：自带 Python + mtkclient，无需安装、无需 WSL）
#   dist/MTK刷机工具-Windows.zip
#
# 打包机需要：bash、curl、Python 3.12（PYTHON=/path/to/python3.12）
# mtkclient 默认取自 ${XDG_CACHE_HOME:-$HOME/.cache}/mtk-unlock/mtkclient，
# 也可以用 MTKCLIENT_DIR 指定。
#
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
MTK="${MTKCLIENT_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/mtk-unlock/mtkclient}"
PY="${PYTHON:-python3.12}"
PYVER="${PYVER:-3.12.10}"
PYTAG="python3${PYVER#*.}"; PYTAG="${PYTAG%%.*}"   # 3.12.10 -> python312

OUT="$HERE/dist"
BUNDLE="$OUT/MTK刷机工具-Windows"
ZIP="$OUT/MTK刷机工具-Windows.zip"

[ -f "$MTK/mtk.py" ] || {
	echo "找不到 mtkclient: $MTK" >&2
	echo "请先运行解锁工具或设置 MTKCLIENT_DIR" >&2
	exit 1
}
command -v curl >/dev/null || { echo "需要 curl" >&2; exit 1; }

mkdir -p "$OUT"
rm -rf "$BUNDLE"
mkdir -p "$BUNDLE/runtime"

echo "==> 下载 Python $PYVER 嵌入式运行时"
curl -L --fail -o "$OUT/python-embed.zip" \
	"https://www.python.org/ftp/python/$PYVER/python-$PYVER-embed-amd64.zip"
"$PY" - "$OUT/python-embed.zip" "$BUNDLE/runtime" <<'PY'
import sys
import zipfile

zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])
PY

echo "==> 启用 site-packages（$PYTAG._pth）"
"$PY" - "$BUNDLE/runtime" "$PYTAG" <<'PY'
import pathlib
import sys

runtime = pathlib.Path(sys.argv[1])
tag = sys.argv[2]
pth = runtime / (tag + "._pth")
if not pth.exists():
    raise SystemExit("pth not found: %s" % pth)
lines = pth.read_text().splitlines()
out = []
for line in lines:
    if line.strip() == "#import site":
        out.append("import site")
    else:
        out.append(line)
if "Lib\\site-packages" not in out:
    out.append("Lib\\site-packages")
pth.write_text("\n".join(out) + "\n")
(runtime / "Lib" / "site-packages").mkdir(parents=True, exist_ok=True)
print(pth.read_text())
PY

echo "==> 下载 Windows wheels（win_amd64 / cp312）"
WHEELS="$OUT/wheels"
rm -rf "$WHEELS"
mkdir -p "$WHEELS"
"$PY" -m pip download -q --only-binary=:all: \
	--platform win_amd64 --python-version 3.12 --implementation cp --abi cp312 \
	-d "$WHEELS" \
	pyusb pyserial colorama pycryptodome pycryptodomex capstone keystone-engine

echo "==> 解包 wheels"
"$PY" - "$WHEELS" "$BUNDLE/runtime/Lib/site-packages" <<'PY'
import pathlib
import sys
import zipfile

wheels = pathlib.Path(sys.argv[1])
site = pathlib.Path(sys.argv[2])
for whl in sorted(wheels.glob("*.whl")):
    with zipfile.ZipFile(whl) as z:
        z.extractall(site)
    print("   ", whl.name)
PY

echo "==> 复制 mtkclient"
mkdir -p "$BUNDLE/mtkclient"
rsync -a \
	--exclude='.git' --exclude='__pycache__' --exclude='*.pyc' \
	--exclude='.DS_Store' --exclude='venv' \
	"$MTK/" "$BUNDLE/mtkclient/"

echo "==> 复制脚本与说明"
cp "$HERE/解锁.bat" "$HERE/解锁.ps1" "$HERE/刷LK.bat" "$HERE/刷LK.ps1" \
	"$HERE/使用说明.md" "$BUNDLE/"

# Windows PowerShell 5.1 需要 BOM 才能正确识别 UTF-8 中文
"$PY" - "$BUNDLE" <<'PY'
import pathlib
import sys

root = pathlib.Path(sys.argv[1])
for p in root.glob("*.ps1"):
    data = p.read_bytes()
    if not data.startswith(b"\xef\xbb\xbf"):
        p.write_bytes(b"\xef\xbb\xbf" + data)
PY

echo "==> 生成 zip（UTF-8 文件名）"
rm -f "$ZIP"
"$PY" - "$OUT" "$(basename "$BUNDLE")" <<'PY'
import os
import sys
import zipfile

out, name = sys.argv[1], sys.argv[2]
root = os.path.join(out, name)
with zipfile.ZipFile(os.path.join(out, name + ".zip"), "w",
                     zipfile.ZIP_DEFLATED) as z:
    for base, dirs, files in os.walk(root):
        dirs.sort()
        files.sort()
        for f in files:
            full = os.path.join(base, f)
            z.write(full, os.path.relpath(full, out))
PY

echo
echo "完成: $ZIP"
du -sh "$BUNDLE" "$ZIP"

# 只保留可复现的 zip
rm -rf "$WHEELS" "$OUT/python-embed.zip"
