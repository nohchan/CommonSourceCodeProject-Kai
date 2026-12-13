#!/bin/bash
if [ -z "$1" ]; then
    echo "使い方: ~/build_mac.sh <機種名> [ディスクファイル または rebuild]"
    echo "例: ~/build_mac.sh x1turboz"
    echo "    ~/build_mac.sh x1turboz /パス/ゲーム.d88"
    echo "    ~/build_mac.sh x1turboz rebuild  (強制再ビルド)"
    exit 1
fi

MACHINE=$(echo "$1" | tr '[:upper:]' '[:lower:]')
ROM_DIR="$HOME/Downloads/emulator/${MACHINE}ROM"
BUILD_DIR="$HOME/CommonSourceCodeProject-Kai/mac/build"
BIN_PATH="$BUILD_DIR/${MACHINE}_mac"

mkdir -p "$ROM_DIR"

# まだ実行ファイルが無い、または "rebuild" 指定の時だけビルドする
if [ ! -f "$BIN_PATH" ] || [ "$2" = "rebuild" ]; then
    cd "$BUILD_DIR" || exit 1
    if [ "$2" = "rebuild" ]; then
        echo "🧹 ${MACHINE}_mac の中間ファイル(.o)を全削除中..."
        find "CMakeFiles/${MACHINE}_mac.dir" -name "*.o" -delete 2>/dev/null; rm -f "$BIN_PATH"
    fi
    echo "🔨 ${MACHINE}_mac をビルド中..."
    make -j4 "${MACHINE}_mac" || exit 1
fi

echo "🚀 ${MACHINE}_mac を起動します！"
if [ -n "$2" ] && [ "$2" != "rebuild" ]; then
    "$BIN_PATH" "$2"
else
    "$BIN_PATH"
fi
