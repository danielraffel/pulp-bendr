#!/usr/bin/env bash
# Sign, assemble, notarize, and staple the Bendr installer.
#
#   ./scripts/package.sh              # sign + build pkg + notarize + staple
#   SKIP_NOTARIZE=1 ./scripts/package.sh
#
# Signing order matters. `codesign --deep` re-signs the nested
# libwgpu_native.dylib with the bundle's own flags, which Apple's notary
# service then rejects as an invalid nested signature. So each inner dylib is
# signed on its own first, then the enclosing bundle is signed WITHOUT --deep.
#
# Credentials come from ~/.config/pulp/secrets (never the repo):
#   keychain.env  PULP_SIGN_KEYCHAIN / _PW / _IDENTITY_HASH / _INSTALLER_HASH
#   notary.env    PULP_NOTARY_KEY_PATH / _KEY_ID / _ISSUER_ID   (a file-based
#                 App Store Connect .p8, so nothing can prompt for a keychain)
# Identities are selected by SHA-1 hash: the certificate common name is
# ambiguous when several Developer ID certs share it, and codesign then picks
# whichever it finds first.
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$HERE/build"
STAGE="$HERE/pkg-build/stage"
OUT="$HERE/pkg-build/out"
SECRETS="${PULP_SECRETS_DIR:-$HOME/.config/pulp/secrets}"
VERSION="${VERSION:-0.1.0}"

for f in keychain.env notary.env; do
    [ -f "$SECRETS/$f" ] || { echo "missing $SECRETS/$f"; exit 1; }
    set -a; . "$SECRETS/$f"; set +a
done

APP_ID="${PULP_SIGN_IDENTITY_HASH:?PULP_SIGN_IDENTITY_HASH unset}"
PKG_ID="${PULP_SIGN_INSTALLER_HASH:?PULP_SIGN_INSTALLER_HASH unset}"
ENTL="$HERE/scripts/standalone.entitlements"

# bundle | component id | install dir | staged pkg | entitlements (optional)
COMPONENTS=(
    "AU/Bendr.component|com.pulp.bendr.au|/Library/Audio/Plug-Ins/Components|component_au.pkg|"
    "VST3/Bendr.vst3|com.pulp.bendr.vst3|/Library/Audio/Plug-Ins/VST3|component_vst3.pkg|"
    "CLAP/Bendr.clap|com.pulp.bendr.clap|/Library/Audio/Plug-Ins/CLAP|component_clap.pkg|"
    "Bendr.app|com.pulp.bendr.app|/Applications|component_app.pkg|$ENTL"
)

rm -rf "$STAGE" "$OUT"
mkdir -p "$STAGE" "$OUT"

# Unlock the dedicated signing keychain so codesign never pops a dialog.
if [ -n "${PULP_SIGN_KEYCHAIN:-}" ] && [ -n "${PULP_SIGN_KEYCHAIN_PW:-}" ]; then
    security unlock-keychain -p "$PULP_SIGN_KEYCHAIN_PW" "$PULP_SIGN_KEYCHAIN"
    security list-keychains -d user -s "$PULP_SIGN_KEYCHAIN" $(security list-keychains -d user | tr -d '" ')
fi

echo "== signing bundles (inner dylibs first, no --deep) =="
for entry in "${COMPONENTS[@]}"; do
    IFS='|' read -r rel id dest pkgname entl <<<"$entry"
    bundle="$BUILD/$rel"
    [ -e "$bundle" ] || { echo "missing built bundle: $bundle (build first)"; exit 1; }

    while IFS= read -r dylib; do
        codesign --force --options runtime --timestamp --sign "$APP_ID" "$dylib"
    done < <(find "$bundle" -name '*.dylib' -o -name '*.framework' -maxdepth 6)

    if [ -n "$entl" ]; then
        codesign --force --options runtime --timestamp \
                 --entitlements "$entl" --sign "$APP_ID" "$bundle"
    else
        codesign --force --options runtime --timestamp --sign "$APP_ID" "$bundle"
    fi
    codesign --verify --strict --verbose=2 "$bundle"
done

echo "== building component pkgs =="
for entry in "${COMPONENTS[@]}"; do
    IFS='|' read -r rel id dest pkgname entl <<<"$entry"
    bundle="$BUILD/$rel"
    root="$(mktemp -d)"
    mkdir -p "$root$dest"
    ditto "$bundle" "$root$dest/$(basename "$bundle")"
    pkgbuild --root "$root" --identifier "$id" --version "$VERSION" \
             --install-location / "$STAGE/$pkgname" >/dev/null
    rm -rf "$root"
done

# customize="allow" gives the Customize pane, so a user can install only the
# formats their host actually scans instead of all four.
echo "== writing distribution.xml =="
cat > "$STAGE/distribution.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="2">
  <title>Bendr</title>
  <options customize="allow" require-scripts="false" hostArchitectures="arm64,x86_64"/>
  <choices-outline>
    <line choice="au"/><line choice="vst3"/><line choice="clap"/><line choice="app"/>
  </choices-outline>
  <choice id="au"   title="Audio Unit (AU)"  visible="true" start_selected="true"><pkg-ref id="com.pulp.bendr.au"/></choice>
  <choice id="vst3" title="VST3"             visible="true" start_selected="true"><pkg-ref id="com.pulp.bendr.vst3"/></choice>
  <choice id="clap" title="CLAP"             visible="true" start_selected="true"><pkg-ref id="com.pulp.bendr.clap"/></choice>
  <choice id="app"  title="Standalone App"   visible="true" start_selected="true"><pkg-ref id="com.pulp.bendr.app"/></choice>
  <pkg-ref id="com.pulp.bendr.au"   version="$VERSION" onConclusion="none">component_au.pkg</pkg-ref>
  <pkg-ref id="com.pulp.bendr.vst3" version="$VERSION" onConclusion="none">component_vst3.pkg</pkg-ref>
  <pkg-ref id="com.pulp.bendr.clap" version="$VERSION" onConclusion="none">component_clap.pkg</pkg-ref>
  <pkg-ref id="com.pulp.bendr.app"  version="$VERSION" onConclusion="none">component_app.pkg</pkg-ref>
</installer-gui-script>
EOF

PKG="$OUT/Bendr-$VERSION.pkg"
echo "== productbuild (signed) =="
productbuild --distribution "$STAGE/distribution.xml" --package-path "$STAGE" \
             --sign "$PKG_ID" --timestamp "$PKG"
pkgutil --check-signature "$PKG" | head -3

if [ -n "${SKIP_NOTARIZE:-}" ]; then
    echo "== SKIP_NOTARIZE set — $PKG is signed but NOT notarized =="
    exit 0
fi

echo "== notarizing (file-based .p8 key; no keychain profile) =="
xcrun notarytool submit "$PKG" \
    --key "${PULP_NOTARY_KEY_PATH:?}" \
    --key-id "${PULP_NOTARY_KEY_ID:?}" \
    --issuer "${PULP_NOTARY_ISSUER_ID:?}" --wait

echo "== stapling + verifying =="
xcrun stapler staple "$PKG"
xcrun stapler validate "$PKG"
spctl --assess --type install --verbose "$PKG"
echo "== done: $PKG (signed, notarized, stapled) =="
