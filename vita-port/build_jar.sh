#!/bin/bash
# Build test MIDlets (HelloMIDlet, CanvasTest, InputTest) into Hello.jar
# Layout and preverify steps follow midp-vita/build_jar.sh.

set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
. "$SCRIPT_DIR/../build_env.sh"
SRC_DIR="$SCRIPT_DIR/midlets"
BUILD_DIR="$SCRIPT_DIR/build/midlet"

# J2ME class library
CLDC_ZIP="$J2ME_ROOT/phoneme-cldc/build/vita_arm/dist/lib/cldc_classes.zip"
MIDP_ZIP="$J2ME_ROOT/phoneme-midp/build/vita_arm/classes.zip"
BOOTCP="$CLDC_ZIP:$MIDP_ZIP"

mkdir -p "$BUILD_DIR/classes" "$BUILD_DIR/preverified" "$BUILD_DIR/jar"

# CLDC preverify tool (32-bit x86 host binary bundled with phoneME)
PREVERIFY="$J2ME_ROOT/phoneme_source/phoneME/cldc/build/share/bin/linux_i386/preverify"

echo "Compiling test MIDlets..."
javac -source 1.3 -target 1.3 \
    -bootclasspath "$BOOTCP" \
    -d "$BUILD_DIR/classes" \
    "$SRC_DIR/HelloMIDlet.java" \
    "$SRC_DIR/CanvasTest.java" \
    "$SRC_DIR/InputTest.java" \
    "$SRC_DIR/ToneTest.java" \
    "$SRC_DIR/M3GTest.java" \
    "$SRC_DIR/NativeCallTest.java"

echo "Preverifying classes..."
rm -rf "$BUILD_DIR/preverified"/*
"$PREVERIFY" \
    -classpath "$BOOTCP" \
    -d "$BUILD_DIR/preverified" \
    "$BUILD_DIR/classes"

echo "Creating JAR..."
cd "$BUILD_DIR/preverified"
jar cfm "$BUILD_DIR/jar/Hello.jar" "$SRC_DIR/MANIFEST.MF" *.class

# Normalize the zip layout: the JDK 'jar' tool writes STREAMED entries
# (local header crc/sizes = 0 + data descriptors). phoneME's
# JarFileParser re-derives offsets from the central directory and its
# handling of streamed local headers is fragile - v01.15's jar (9460B)
# parsed, v01.16's (9452B, 8 bytes different deflate output) threw
# ClassNotFoundException for every class. Rewriting the zip with
# deterministic NON-streamed local headers removes that variable.
python3 - "$BUILD_DIR/jar/Hello.jar" <<'NORMALIZE'
import sys, zipfile, shutil, os
path = sys.argv[1]
tmp = path + '.norm'
with zipfile.ZipFile(path) as zin, \
     zipfile.ZipFile(tmp, 'w', zipfile.ZIP_DEFLATED) as zout:
    for info in zin.infolist():
        if info.filename.endswith('/'):
            continue  # drop directory stubs
        zi = zipfile.ZipInfo(info.filename, date_time=(2000, 1, 1, 0, 0, 0))
        zi.compress_type = zipfile.ZIP_DEFLATED
        zi.external_attr = info.external_attr
        zout.writestr(zi, zin.read(info.filename))
shutil.move(tmp, path)
print('normalized (non-streamed, no dir stubs):', path, os.path.getsize(path), 'bytes')
NORMALIZE

echo "JAR created at: $BUILD_DIR/jar/Hello.jar"
ls -la "$BUILD_DIR/jar/Hello.jar"

# ---------------------------------------------------------------------------
# Standalone NativeCallTest.jar (v04.61)
#
# Hello.jar bundles five MIDlets, so running the native-call benchmark through
# it means picking the right entry from the launcher menu and reading a log
# that also contains whatever else ran. The JIT-vs-interpreter comparison needs
# two runs of exactly ONE MIDlet with nothing else in between, so it gets its
# own jar. Point launch.cfg at it:
#
#   ux0:/data/J2ME00001/NativeCallTest.jar
#   NativeCallTest
#   portrait
#   jit=0        # first run: interpreter baseline
#   (then change to jit=2 and run again)
#
# The single jar keeps the two runs comparable: same class, same bytecode, only
# the UseCompiler flag differs.
# ---------------------------------------------------------------------------
echo "Building standalone NativeCallTest.jar..."
STANDALONE_DIR="$BUILD_DIR/standalone"
rm -rf "$STANDALONE_DIR"
mkdir -p "$STANDALONE_DIR/classes" "$STANDALONE_DIR/preverified"

javac -source 1.3 -target 1.3 \
    -bootclasspath "$BOOTCP" \
    -d "$STANDALONE_DIR/classes" \
    "$SRC_DIR/NativeCallTest.java" || {
    echo "ERROR: NativeCallTest.java did not compile"
    exit 1
}

"$PREVERIFY" \
    -classpath "$BOOTCP" \
    -d "$STANDALONE_DIR/preverified" \
    "$STANDALONE_DIR/classes" || {
    echo "ERROR: preverify failed for NativeCallTest"
    exit 1
}

( cd "$STANDALONE_DIR/preverified" && \
  jar cfm "$BUILD_DIR/jar/NativeCallTest.jar" \
      "$SRC_DIR/NativeCallTest.MF" *.class )

# Same non-streamed normalisation as Hello.jar above: phoneME's JarFileParser
# re-derives offsets from the central directory and mishandles streamed local
# headers (v01.15/01.16: identical code, 8 bytes of different deflate output,
# ClassNotFoundException for every class). Keep the two jars identical in this
# respect so a failure cannot be blamed on the packaging.
python3 - "$BUILD_DIR/jar/NativeCallTest.jar" <<'NORMALIZE'
import sys, zipfile, shutil, os
path = sys.argv[1]
tmp = path + '.norm'
with zipfile.ZipFile(path) as zin, \
     zipfile.ZipFile(tmp, 'w', zipfile.ZIP_DEFLATED) as zout:
    for info in zin.infolist():
        if info.filename.endswith('/'):
            continue
        zi = zipfile.ZipInfo(info.filename, date_time=(2000, 1, 1, 0, 0, 0))
        zi.compress_type = zipfile.ZIP_DEFLATED
        zi.external_attr = info.external_attr
        zout.writestr(zi, zin.read(info.filename))
shutil.move(tmp, path)
print('normalized (non-streamed, no dir stubs):', path, os.path.getsize(path), 'bytes')
NORMALIZE

ls -la "$BUILD_DIR/jar/NativeCallTest.jar"
