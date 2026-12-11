#!/bin/bash
set -euo pipefail

installer=$1
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
export PREFIX="$work/User Install"

make_package() (
    root=$1
    edition=$2
    mkdir -p "$root"/{bin,share/pdfer,share/applications}
    printf '#!/bin/sh\nprintf "%%s\\n" %s\n' "$edition" > "$root/bin/pdfer"
    chmod +x "$root/bin/pdfer"
    printf '%s\n' "$edition" > "$root/share/pdfer/pdfer-version.txt"
    printf 'Exec=pdfer %%F\nTryExec=pdfer\n' > "$root/share/applications/pdfer.desktop"
    if [[ $edition == full ]]; then
        cp "$root/bin/pdfer" "$root/bin/pdfer_pdf2md"
        mkdir -p "$root/share/pdfer/tessdata" "$root/lib/pdfer"
        printf 'fake test model\n' > "$root/share/pdfer/tessdata/eng.traineddata"
        printf 'fake test library\n' > "$root/lib/pdfer/libmupdf.so.27.2"
        ln -s libmupdf.so.27.2 "$root/lib/pdfer/libmupdf.so"
    fi
    cp "$installer" "$root/install-user.sh"
    cd "$root"
    find . -type f ! -path './MANIFEST.sha256' -exec sha256sum '{}' + > MANIFEST.sha256
)

make_package "$work/full" full
make_package "$work/lean" lean
mkdir -p "$PREFIX/bin"
printf 'user file\n' > "$PREFIX/bin/other-tool"
"$work/full/install-user.sh"
[[ $("$PREFIX/bin/pdfer") == full ]]
[[ -L "$PREFIX/lib/pdfer/libmupdf.so" ]]

make_package "$work/unlisted" lean
printf 'not part of the package record\n' > "$work/unlisted/share/pdfer/unlisted.txt"
if "$work/unlisted/install-user.sh"; then
    echo 'Expected the incomplete checksum manifest to be rejected' >&2
    exit 1
fi
[[ $("$PREFIX/bin/pdfer") == full ]]
[[ ! -e "$PREFIX/share/pdfer/unlisted.txt" ]]
[[ ! -e "$PREFIX/.pdfer-install.lock" ]]

make_package "$PREFIX/share/pdfer/extracted" lean
if "$PREFIX/share/pdfer/extracted/install-user.sh"; then
    echo 'Expected overlapping source and destination trees to be rejected' >&2
    exit 1
fi
[[ -x "$PREFIX/share/pdfer/extracted/bin/pdfer" ]]
[[ $("$PREFIX/bin/pdfer") == full ]]
rm -rf -- "$PREFIX/share/pdfer/extracted"

export REAL_MV
REAL_MV=$(command -v mv)
mkdir -p "$work/fail"
cat > "$work/fail/mv" <<'EOF'
#!/bin/sh
case "$*" in
    *'/incoming/share/pdfer '*) exit 42 ;;
esac
exec "$REAL_MV" "$@"
EOF
chmod +x "$work/fail/mv"
if PATH="$work/fail:$PATH" "$work/lean/install-user.sh"; then
    echo 'Expected the simulated publication failure' >&2
    exit 1
fi
[[ $("$PREFIX/bin/pdfer") == full ]]
[[ $("$PREFIX/bin/pdfer_pdf2md") == full ]]
[[ -e "$PREFIX/share/pdfer/tessdata/eng.traineddata" ]]
[[ -L "$PREFIX/lib/pdfer/libmupdf.so" ]]

"$work/lean/install-user.sh"
[[ $("$PREFIX/bin/pdfer") == lean ]]
[[ ! -e "$PREFIX/bin/pdfer_pdf2md" && ! -e "$PREFIX/lib/pdfer" ]]
[[ ! -e "$PREFIX/share/pdfer/tessdata" ]]
[[ $(<"$PREFIX/bin/other-tool") == 'user file' ]]

make_package "$work/concurrent" newer
export REAL_CP COPY_READY="$work/copied" COPY_CONTINUE="$work/resume"
REAL_CP=$(command -v cp)
mkdir -p "$work/delay"
cat > "$work/delay/cp" <<'EOF'
#!/bin/bash
set -eu
"$REAL_CP" "$@"
touch "$COPY_READY"
for ((attempt = 0; attempt < 250; ++attempt)); do
    [[ ! -f $COPY_CONTINUE ]] || exit 0
    sleep 0.02
done
exit 43
EOF
chmod +x "$work/delay/cp"
PATH="$work/delay:$PATH" "$work/concurrent/install-user.sh" &
install_pid=$!
for ((attempt = 0; attempt < 150; ++attempt)); do
    [[ ! -f $COPY_READY ]] || break
    sleep 0.02
done
[[ -f $COPY_READY ]]
if "$work/lean/install-user.sh"; then
    echo 'Expected a concurrent installation to be rejected' >&2
    exit 1
fi
printf 'changed after staging\n' > "$work/concurrent/share/pdfer/pdfer-version.txt"
touch "$COPY_CONTINUE"
wait "$install_pid"
[[ $("$PREFIX/bin/pdfer") == newer ]]
[[ $(<"$PREFIX/share/pdfer/pdfer-version.txt") == newer ]]
[[ $(<"$PREFIX/bin/other-tool") == 'user file' ]]
[[ ! -e "$PREFIX/.pdfer-install.lock" ]]
