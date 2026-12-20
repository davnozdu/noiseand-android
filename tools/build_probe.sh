#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
: "${ANDROID_SDK_ROOT:?Set ANDROID_SDK_ROOT}"
: "${JAVA_HOME:?Set JAVA_HOME to JDK 17+}"
BT="$ANDROID_SDK_ROOT/build-tools/34.0.0"
JAR="$ANDROID_SDK_ROOT/platforms/android-34/android.jar"
OUT=build/probe
mkdir -p "$OUT/classes" "$OUT/dex" artifacts
"$JAVA_HOME/bin/javac" -source 8 -target 8 -classpath "$JAR" -d "$OUT/classes" probe/ProbeActivity.java
"$JAVA_HOME/bin/jar" cf "$OUT/classes.jar" -C "$OUT/classes" .
JAVA_HOME="$JAVA_HOME" "$BT/d8" --lib "$JAR" --min-api 29 --output "$OUT/dex" "$OUT/classes.jar"
"$BT/aapt" package -f -M probe/AndroidManifest.xml -I "$JAR" -F "$OUT/probe-unsigned.apk"
cp "$OUT/dex/classes.dex" "$OUT/classes.dex"
(cd "$OUT" && zip -q probe-unsigned.apk classes.dex)
if [ ! -f "$OUT/debug.keystore" ]; then
    "$JAVA_HOME/bin/keytool" -genkeypair -keystore "$OUT/debug.keystore" -storepass android -keypass android -alias androiddebugkey -dname 'CN=NoiseAnd Debug' -keyalg RSA -keysize 2048 -validity 3650 >/dev/null 2>&1
fi
JAVA_HOME="$JAVA_HOME" "$BT/apksigner" sign --ks "$OUT/debug.keystore" --ks-pass pass:android --out artifacts/NoiseAnd-Probe.apk "$OUT/probe-unsigned.apk"
