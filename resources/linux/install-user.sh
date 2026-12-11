#!/bin/bash
# Install the portable package to ~/.local, or to PREFIX if supplied.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd -P)
prefix=${PREFIX:-"$HOME/.local"}
if [ ! -x "$here/bin/pdfer" ] || [ ! -f "$here/MANIFEST.sha256" ]; then
    echo "先完整解压 PDFer 便携包。" >&2
    exit 1
fi

verify_package() (
    cd -- "$1" || exit 1
    [[ -x bin/pdfer && -f MANIFEST.sha256 && ! -L MANIFEST.sha256 ]] || exit 1
    expected=$(LC_ALL=C sort -- MANIFEST.sha256) || exit 1
    actual=$(find . -type f ! -path './MANIFEST.sha256' -print0 |
        xargs -0 -r sha256sum | LC_ALL=C sort) || exit 1
    [[ -n $expected && $actual == "$expected" ]] || exit 1
    special=$(find . ! -type f ! -type d ! -type l -print -quit) || exit 1
    [[ -z $special ]] || exit 1
    links=$(find . -type l -print) || exit 1
    if [[ -n $links ]]; then
        while IFS= read -r link; do
            case "$link" in
                ./lib/pdfer/libmupdf.so|./lib/pdfer/libmupdf.so.*) ;;
                *) exit 1 ;;
            esac
            target=$(readlink -- "$link") || exit 1
            [[ $target != */* ]] || exit 1
            case "$target" in libmupdf.so|libmupdf.so.*) ;; *) exit 1 ;; esac
            resolved=$(realpath -e -- "$link") || exit 1
            [[ $resolved == "$PWD/lib/pdfer/"* && -f $resolved ]] || exit 1
        done <<< "$links"
    fi
)

prefix=$(realpath -m -- "$prefix")
if [ "$prefix" = "$here" ]; then
    verify_package "$here" || { echo "PDFer 文件清单或资源校验失败。" >&2; exit 1; }
    echo "PDFer 已位于 $prefix"
    exit 0
fi
if [[ $prefix == "${here%/}/"* ]]; then
    echo "请将安装目录放在解压目录之外。" >&2
    exit 1
fi

mkdir -p "$prefix"
stage="$prefix/.pdfer-install.lock"
if ! mkdir -m 700 -- "$stage"; then
    printf '安装目录正被使用，或有待确认的恢复记录：%s\n' "$stage" >&2
    exit 1
fi
paths=(bin/pdfer bin/pdfer_pdf2md lib/pdfer share/pdfer
       share/doc/pdfer share/applications/pdfer.desktop)

incoming="$stage/incoming"
backup="$stage/backup"
added=()
committed=false
present() { [[ -e $1 || -L $1 ]]; }
finish() {
    status=$?
    if ! $committed; then
        restored=true
        for entry in "${added[@]}"; do
            rm -rf -- "$prefix/$entry" || restored=false
        done
        for entry in "${paths[@]}"; do
            if present "$backup/$entry"; then
                if ! rm -rf -- "$prefix/$entry" || ! mv -fT -- "$backup/$entry" "$prefix/$entry"; then
                    restored=false
                fi
            fi
        done
        if ! $restored; then
            printf '无法完全恢复旧安装。备份位于 %s\n' "$backup" >&2
            exit 1
        fi
    fi
    rm -rf -- "$stage"
    exit "$status"
}
trap finish EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

mkdir -- "$incoming"
cp -a -- "$here/." "$incoming/"
if ! verify_package "$incoming"; then
    echo "PDFer 文件清单或资源校验失败，安装未更改。" >&2
    exit 1
fi
for icon in "$incoming"/share/icons/hicolor/*/apps/pdfer.png; do
    [[ ! -f $icon ]] || paths+=("${icon#"$incoming/"}")
done

desktop=share/applications/pdfer.desktop
for entry in "${paths[@]}"; do
    parent=$(realpath -m -- "$prefix/${entry%/*}")
    target="$parent/${entry##*/}"
    if [[ $here == "$target" || $here == "$target/"* || $target == "$here/"* ]]; then
        echo "解压目录与安装文件位置重叠，安装未更改。" >&2
        exit 1
    fi
    if [[ -d $incoming/${entry%/*} ]]; then
        chmod u+w -- "$incoming/${entry%/*}"
    fi
    mkdir -p -- "$backup/${entry%/*}"
done
PDFER_DESKTOP_EXE="$prefix/bin/pdfer" awk '
    BEGIN { exe = ENVIRON["PDFER_DESKTOP_EXE"] }
    /^Exec=pdfer / {
        printf "Exec=\""
        for (i = 1; i <= length(exe); ++i) {
            c = substr(exe, i, 1)
            if (c == "%") printf "%%"
            if (c == "\\" || c == "\"" || c == "`" || c == "$") printf "\\\\"
            if (c == "\\") printf "\\\\"
            printf "%s", c
        }
        print "\" %F"
        next
    }
    /^TryExec=pdfer$/ {
        escaped = exe
        gsub(/\\/, "\\\\\\\\", escaped)
        print "TryExec=" escaped
        next
    }
    { print }
' "$incoming/$desktop" > "$stage/pdfer.desktop"
mv -fT -- "$stage/pdfer.desktop" "$incoming/$desktop"
chmod 0644 "$incoming/$desktop"

# Replace only PDFer's paths. Components absent from the new package must
# be removed as well, for example when switching to a build without OCR.
for entry in "${paths[@]}"; do
    mkdir -p -- "$prefix/${entry%/*}"
    if present "$prefix/$entry"; then
        mv -fT -- "$prefix/$entry" "$backup/$entry"
    elif present "$incoming/$entry"; then
        added+=("$entry")
    fi
    if present "$incoming/$entry"; then
        mv -fT -- "$incoming/$entry" "$prefix/$entry"
    fi
done
committed=true
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "$prefix/share/applications" >/dev/null 2>&1 || true
fi
printf 'PDFer 已安装到 %s\n' "$prefix"
