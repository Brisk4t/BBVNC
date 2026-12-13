#!/usr/bin/env bash
# Builds BBDisplay.cod with RIM's rapc compiler from a BlackBerry Java SDK.
#
#   JDE_HOME=/path/to/jde JAVA_HOME=/path/to/jdk8 ./build.sh
#
# JDE_HOME must contain bin/rapc.jar and lib/net_rim_api.jar (BlackBerry Java
# SDK 6.0, from the JDE or the Eclipse plug-in's components/ folder).
# JAVA_HOME must be a JDK whose javac still accepts "-source 1.3 -target 1.3",
# which rapc passes: JDK 6, 7 or 8 (JDK 9+ dropped them). It defaults to the
# java/javac on PATH.
#
# rapc normally also runs a "preverify" executable; RIM only ships a Windows
# one. Without PREVERIFY_DIR the build passes -nopreverified, which skips that
# step. Set PREVERIFY_DIR to a folder holding a preverify binary to use it.
#
# Output goes to deliverables/: Java/BBDisplay.cod (+ .jad, .jar, .csl, .cso)
# and BBDisplay.alx for Desktop Manager. No signing step: the build fails if
# rapc reports that the module needs a RIM signature (see the .csl check).
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
: "${JDE_HOME:?set JDE_HOME to the BlackBerry JDE/SDK 6.0 folder}"
rapc="$JDE_HOME/bin/rapc.jar"
api="$JDE_HOME/lib/net_rim_api.jar"
for f in "$rapc" "$api"; do
    [ -f "$f" ] || { echo "missing $f" >&2; exit 1; }
done

# Stage sources and the icon so rapc sees short relative paths (MIDlet-1 names "icon.png")
stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
cp -r "$here/src" "$stage/src"
cp "$here/res/icon.png" "$here/BBDisplay.rapc" "$stage/"

out="$here/deliverables"
mkdir -p "$out/Java"

# rapc runs javac from PATH (or in-process via tools.jar): put JAVA_HOME's first
if [ -n "${JAVA_HOME:-}" ]; then
    export PATH="$JAVA_HOME/bin:$PATH"
fi
javac -source 1.3 -target 1.3 -version >/dev/null 2>&1 \
    || { echo "javac on PATH rejects -source 1.3: set JAVA_HOME to a JDK 6-8" >&2; exit 1; }

preverify=(-nopreverified)
if [ -n "${PREVERIFY_DIR:-}" ]; then
    preverify=("exepath=$PREVERIFY_DIR")
fi

# Compile (and optionally preverify), then convert to a COD, in one rapc run
cd "$stage"
java -jar "$rapc" -quiet "${preverify[@]}" \
     import="$api" \
     codename=BBDisplay \
     BBDisplay.rapc icon.png $(find src -name '*.java')

# rapc lists the RIM signatures a module needs in a .csl file. Unsigned modules
# that need one fail to link on the device, and RIM's signing service no
# longer exists, so treat any .csl as a build error.
if [ -s BBDisplay.csl ]; then
    echo "error: this build needs RIM code signing and would not run on the phone:" >&2
    sed 's/^/  /' BBDisplay.csl >&2
    echo "Typical causes: Display.getWidth(), BrowserField, PersistentStore, Backlight (README, 'Signing')." >&2
    exit 1
fi

rm -f "$out/Java/BBDisplay.csl"
mv BBDisplay.cod "$out/Java/"
for ext in jad jar cso debug; do
    [ -f "BBDisplay.$ext" ] && mv "BBDisplay.$ext" "$out/Java/"
done
cp "$here/BBDisplay.alx" "$out/"
echo "Built $out/Java/BBDisplay.cod"
