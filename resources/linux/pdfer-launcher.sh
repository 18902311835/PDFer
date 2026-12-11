#!/bin/sh
# PDFer 便携版启动器：直接运行解压目录里的 ./pdfer。
HERE=$(dirname "$(readlink -f "$0")")
exec "$HERE/bin/pdfer" "$@"
