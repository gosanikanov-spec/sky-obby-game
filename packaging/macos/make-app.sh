#!/bin/bash
# Builds "Sky Obby.app" from this checkout: downloads and builds raylib 6.2 the first
# time, compiles the game, and wraps it in an app bundle with the icon.
# Run it again after `git pull` to update the app.
#
#   ./packaging/macos/make-app.sh            builds "Sky Obby.app" in the repository folder
#   ./packaging/macos/make-app.sh --install  also copies it into /Applications
#   ./packaging/macos/make-app.sh --no-build wraps an obby binary already built (the release build does this)
set -e
cd "$(dirname "$0")/../.."
ROOT="$PWD"
RAYLIB="$ROOT/packaging/macos/raylib"

if [ "$1" != "--no-build" ]; then
if ! xcode-select -p >/dev/null 2>&1; then
    echo "Apple's command line tools are missing: run  xcode-select --install  and try again."
    exit 1
fi

if [ ! -f "$RAYLIB/src/libraylib.a" ]; then
    echo "Building raylib 6.2 (first time only)..."
    [ -d "$RAYLIB" ] || git clone --depth 1 --branch 6.2 https://github.com/raysan5/raylib.git "$RAYLIB"
    make -C "$RAYLIB/src" PLATFORM=PLATFORM_DESKTOP -j"$(sysctl -n hw.ncpu)"
fi

echo "Building the game..."
clang++ -std=c++17 -O2 main.cpp -o obby -I. -I"$RAYLIB/src" "$RAYLIB/src/libraylib.a" \
    -framework Cocoa -framework IOKit -framework CoreVideo -framework OpenGL \
    -framework CoreAudio -framework AudioToolbox -framework CoreFoundation -framework QuartzCore
fi

VERSION=$(grep '^pkgver=' packaging/arch/PKGBUILD | cut -d= -f2)
APP="$ROOT/Sky Obby.app"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp obby "$APP/Contents/MacOS/obby"
cp icon/AppIcon.icns "$APP/Contents/Resources/AppIcon.icns"
cat > "$APP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key><string>Sky Obby</string>
    <key>CFBundleDisplayName</key><string>Sky Obby</string>
    <key>CFBundleExecutable</key><string>obby</string>
    <key>CFBundleIdentifier</key><string>local.skyobby.game</string>
    <key>CFBundleIconFile</key><string>AppIcon</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleShortVersionString</key><string>${VERSION}</string>
    <key>CFBundleVersion</key><string>${VERSION}</string>
    <key>LSMinimumSystemVersion</key><string>11.0</string>
    <key>NSHighResolutionCapable</key><true/>
    <key>LSApplicationCategoryType</key><string>public.app-category.games</string>
</dict>
</plist>
PLIST
codesign --force --deep -s - "$APP" >/dev/null 2>&1 || true   # an ad-hoc signature so Apple silicon runs it

if [ "$1" = "--install" ]; then
    rm -rf "/Applications/Sky Obby.app"
    cp -R "$APP" "/Applications/"
    echo "Installed: /Applications/Sky Obby.app (version $VERSION)"
else
    echo "Built: $APP (version $VERSION)"
fi
