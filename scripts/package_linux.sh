#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

VERSION="${VERSION:-0.1.0-beta}"
PKG_NAME="sonic-unleashed-wii-recompiled"
ARCH="x86_64"
DIST_DIR="$ROOT_DIR/dist"
mkdir -p "$DIST_DIR"

echo "[Package] Building portable Linux binary (x86_64-v2)..."
make -j"$(nproc)" ARCH_FLAGS="-march=x86-64-v2"

STAGE="$ROOT_DIR/build/pkg_stage"
rm -rf "$STAGE"
mkdir -p "$STAGE/opt/$PKG_NAME/tools" "$STAGE/usr/bin" "$STAGE/usr/share/applications"

cp build/swa_recomp "$STAGE/opt/$PKG_NAME/swa_recomp"
strip --strip-unneeded "$STAGE/opt/$PKG_NAME/swa_recomp" 2>/dev/null || true
chmod +x "$STAGE/opt/$PKG_NAME/swa_recomp"
if [[ -f tools/nodtool ]]; then
    cp tools/nodtool "$STAGE/opt/$PKG_NAME/tools/nodtool"
    chmod +x "$STAGE/opt/$PKG_NAME/tools/nodtool"
fi
if [[ -d assets/installer ]]; then
    mkdir -p "$STAGE/opt/$PKG_NAME/assets"
    cp -r assets/installer "$STAGE/opt/$PKG_NAME/assets/installer"
fi
if [[ "${INCLUDE_TEXTURES:-0}" == "1" && -d textures ]]; then
    cp -r textures "$STAGE/opt/$PKG_NAME/textures"
fi

cat > "$STAGE/usr/bin/$PKG_NAME" <<'EOF'
#!/usr/bin/env bash
USER_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/sonic-unleashed-wii-recompiled"
mkdir -p "$USER_DIR"
ln -sfn /opt/sonic-unleashed-wii-recompiled/tools "$USER_DIR/tools"
if [[ -d /opt/sonic-unleashed-wii-recompiled/assets ]]; then
    ln -sfn /opt/sonic-unleashed-wii-recompiled/assets "$USER_DIR/assets"
fi
if [[ -d /opt/sonic-unleashed-wii-recompiled/textures && ! -e "$USER_DIR/textures" ]]; then
    ln -sfn /opt/sonic-unleashed-wii-recompiled/textures "$USER_DIR/textures"
fi
cd "$USER_DIR"
exec /opt/sonic-unleashed-wii-recompiled/swa_recomp "$@"
EOF
chmod +x "$STAGE/usr/bin/$PKG_NAME"

cat > "$STAGE/usr/share/applications/$PKG_NAME.desktop" <<EOF
[Desktop Entry]
Name=Sonic Unleashed Wii Recompiled (Beta)
Comment=Static recompilation of Sonic Unleashed Wii (PAL RSVP8P)
Exec=/usr/bin/$PKG_NAME
Terminal=false
Type=Application
Categories=Game;ActionGame;
EOF

# 1. Portable tar.gz
TAR_OUT="$DIST_DIR/${PKG_NAME}-${VERSION}-linux-${ARCH}.tar.gz"
tar -C "$STAGE/opt" -czf "$TAR_OUT" "$PKG_NAME"
echo "[Package] Created $TAR_OUT"

# 2. RPM (Fedora / Nobara / openSUSE / RHEL)
if command -v rpmbuild >/dev/null 2>&1; then
    RPM_TOP="/tmp/swa_rpmbuild"
    rm -rf "$RPM_TOP"
    mkdir -p "$RPM_TOP"/{BUILD,RPMS,SOURCES,SPECS,SRPMS,TMP}
    RPM_VER="${VERSION//-/.}"
    cat > "$RPM_TOP/SPECS/$PKG_NAME.spec" <<EOF
Name:           $PKG_NAME
Version:        $RPM_VER
Release:        1%{?dist}
Summary:        Sonic Unleashed Wii Recompiled (Beta)
License:        Proprietary-Fan-Recomp
BuildArch:      x86_64
Requires:       SDL2, freetype, libpng

%description
Static recompilation of Sonic Unleashed Wii (PAL RSVP8P) with built-in ISO/RVZ installer.

%install
mkdir -p %{buildroot}/opt/$PKG_NAME %{buildroot}/usr/bin %{buildroot}/usr/share/applications
cp -a "$STAGE/opt/$PKG_NAME/"* %{buildroot}/opt/$PKG_NAME/
cp -a "$STAGE/usr/bin/$PKG_NAME" %{buildroot}/usr/bin/$PKG_NAME
cp -a "$STAGE/usr/share/applications/$PKG_NAME.desktop" %{buildroot}/usr/share/applications/$PKG_NAME.desktop

%files
/opt/$PKG_NAME
/usr/bin/$PKG_NAME
/usr/share/applications/$PKG_NAME.desktop
EOF
    rpmbuild --define "_topdir $RPM_TOP" --define "_tmppath $RPM_TOP/TMP" -bb "$RPM_TOP/SPECS/$PKG_NAME.spec"
    find "$RPM_TOP/RPMS" -name '*.rpm' -exec cp {} "$DIST_DIR/" \;
    echo "[Package] Created RPM in $DIST_DIR"
else
    echo "[Package] rpmbuild not found, skipping .rpm"
fi

# 3. DEB (Ubuntu / Debian / Mint / Pop!_OS)
if command -v dpkg-deb >/dev/null 2>&1; then
    DEB_DIR="$ROOT_DIR/build/deb_stage"
    rm -rf "$DEB_DIR"
    mkdir -p "$DEB_DIR/DEBIAN"
    cp -a "$STAGE/opt" "$DEB_DIR/"
    cp -a "$STAGE/usr" "$DEB_DIR/"
    cat > "$DEB_DIR/DEBIAN/control" <<EOF
Package: $PKG_NAME
Version: ${VERSION}
Section: games
Priority: optional
Architecture: amd64
Depends: libsdl2-2.0-0, libfreetype6, libpng16-16
Maintainer: Sonic Unleashed Wii Recompiled Contributors
Description: Sonic Unleashed Wii Recompiled (Beta) with built-in ISO/RVZ installer
EOF
    DEB_OUT="$DIST_DIR/${PKG_NAME}_${VERSION}_amd64.deb"
    dpkg-deb --build "$DEB_DIR" "$DEB_OUT"
    echo "[Package] Created $DEB_OUT"
else
    echo "[Package] dpkg-deb not found, skipping .deb"
fi

# 4. AppImage (Universal Linux)
if command -v appimagetool >/dev/null 2>&1; then
    APPDIR="$ROOT_DIR/build/AppDir"
    rm -rf "$APPDIR"
    mkdir -p "$APPDIR/usr/bin/tools"
    cp "$STAGE/opt/$PKG_NAME/swa_recomp" "$APPDIR/usr/bin/swa_recomp"
    if [[ -f "$STAGE/opt/$PKG_NAME/tools/nodtool" ]]; then
        cp "$STAGE/opt/$PKG_NAME/tools/nodtool" "$APPDIR/usr/bin/tools/nodtool"
    fi
    if [[ -d "$STAGE/opt/$PKG_NAME/assets/installer" ]]; then
        mkdir -p "$APPDIR/usr/bin/assets"
        cp -r "$STAGE/opt/$PKG_NAME/assets/installer" "$APPDIR/usr/bin/assets/installer"
    fi
    cp "$STAGE/usr/share/applications/$PKG_NAME.desktop" "$APPDIR/$PKG_NAME.desktop"
    cat > "$APPDIR/AppRun" <<'EOF'
#!/usr/bin/env bash
HERE="$(dirname "$(readlink -f "$0")")"
USER_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/sonic-unleashed-wii-recompiled"
mkdir -p "$USER_DIR"
ln -sfn "$HERE/usr/bin/tools" "$USER_DIR/tools"
if [[ -d "$HERE/usr/bin/assets" ]]; then
    ln -sfn "$HERE/usr/bin/assets" "$USER_DIR/assets"
fi
cd "$USER_DIR"
exec "$HERE/usr/bin/swa_recomp" "$@"
EOF
    chmod +x "$APPDIR/AppRun"
    # Minimal 1x1 PNG icon placeholder if none exists
    printf '\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR\x00\x00\x00\x01\x00\x00\x00\x01\x08\x06\x00\x00\x00\x1f\x15c4\x00\x00\x00\nIDATx\x9cc\x00\x01\x00\x00\x05\x00\x01\r\n-\xb4\x00\x00\x00\x00IEND\xaeB`\x82' > "$APPDIR/$PKG_NAME.png"
    sed -i "s|^Exec=.*|Exec=swa_recomp|" "$APPDIR/$PKG_NAME.desktop"
    echo "Icon=$PKG_NAME" >> "$APPDIR/$PKG_NAME.desktop"
    ARCH=x86_64 appimagetool "$APPDIR" "$DIST_DIR/${PKG_NAME}-${VERSION}-${ARCH}.AppImage"
    echo "[Package] Created AppImage in $DIST_DIR"
else
    echo "[Package] appimagetool not found, skipping .AppImage"
fi

echo "[Package] Done. Outputs in $DIST_DIR:"
ls -lh "$DIST_DIR"
