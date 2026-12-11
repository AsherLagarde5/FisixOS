#!/bin/sh
# Build PlayEmuHello.apk — the Android 13 test app for PlayEmu.
# targetSdk 33 (Android 13), minSdk 24, no native code, no
# permissions — but it declares uses-library com.google.android.gms,
# so it is NEEDS_PLAY_SERVICES without PlayEmu and PLAYEMU_COVERED
# with it. Uses the Android SDK already on this VM (build-tools
# 34.0.0, platform android-34 for compilation) and ~/jdk-21.
# Output: out/PlayEmuHello.apk
set -e
cd "$(dirname "$0")"

SDK="$HOME/Android/sdk"
BT="$SDK/build-tools/34.0.0"
ANDROID_JAR="$SDK/platforms/android-34/android.jar"
JAVA_HOME="$HOME/jdk-21"
export JAVA_HOME PATH="$JAVA_HOME/bin:$PATH"

rm -rf out/classes out/unsigned.apk
mkdir -p out/classes

# 1. Compile the Java source against android.jar (API 34 jar;
#    the manifest still declares targetSdkVersion 33).
javac -source 8 -target 8 -bootclasspath "$ANDROID_JAR" \
    -d out/classes java/com/asher/playemuhello/MainActivity.java

# 2. Convert to DEX (Android 13 bytecode). --lib lets d8 resolve
#    the framework classes (Activity etc.) for desugaring.
"$BT/d8" --lib "$ANDROID_JAR" --output out/classes out/classes/com/asher/playemuhello/MainActivity.class

# 3. Link the manifest into a base APK.
"$BT/aapt2" link -o out/unsigned.apk --manifest AndroidManifest.xml \
    -I "$ANDROID_JAR"

# 4. Add classes.dex, align, sign with a throwaway debug key
#    (generated once, kept in out/ — it is a test key, not a secret).
cd out
cp classes/com/asher/playemuhello/classes.dex . 2>/dev/null || \
    cp classes/classes.dex .
zip -q unsigned.apk classes.dex
if [ ! -f debug.keystore ]; then
    keytool -genkeypair -keystore debug.keystore -storepass android \
        -keypass android -alias androiddebugkey -keyalg RSA -keysize 2048 \
        -validity 365 -dname "CN=Rebound Test, O=Rebound, C=US" -noprompt
fi
"$BT/zipalign" -f 4 unsigned.apk PlayEmuHello-unaligned.apk
"$BT/apksigner" sign --ks debug.keystore --ks-pass pass:android \
    --key-pass pass:android --out PlayEmuHello.apk PlayEmuHello-unaligned.apk
"$BT/apksigner" verify PlayEmuHello.apk
echo "Built: out/PlayEmuHello.apk"
"$BT/aapt2" dump badging PlayEmuHello.apk | head -8
