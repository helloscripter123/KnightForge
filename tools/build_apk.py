#!/usr/bin/env python3
"""Builds the KnightForge Remote companion APK without Gradle.

Requires Android SDK build-tools 34.0.0 + platform android-34 (E:\\verity sdk)
and a JDK (keytool/javac). Output: run/assets/KnightForgeRemote.apk.
"""
import glob
import os
import shutil
import subprocess
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROJ = os.path.join(ROOT, "android", "KnightForgeRemote")
BUILD = os.path.join(ROOT, "temp", "apk-build")
OUT_APK = os.path.join(ROOT, "run", "assets", "KnightForgeRemote.apk")
KEYSTORE = os.path.join(ROOT, "android", "knightforge.keystore")
KEY_ALIAS = "knightforge"
KEY_PASS = "knightforge"

SDK = r"E:\verity sdk"
BT = os.path.join(SDK, "build-tools", "34.0.0")
ANDROID_JAR = os.path.join(SDK, "platforms", "android-34", "android.jar")
# javac from JDK 21 produces class files that build-tools 34.0.0's d8 crashes on;
# JDK 17 compiles classes that d8 handles cleanly, so prefer it.
JDK_CANDIDATES = [
    r"C:\Users\user\AppData\Local\Programs\openjdk\jdk-17.0.12",
    r"C:\Users\user\AppData\Local\Programs\openjdk\jdk-21.0.8",
    r"E:\games\jdk-21.0.2",
]


def find_jdk():
    for c in JDK_CANDIDATES:
        if os.path.isfile(os.path.join(c, "bin", "keytool.exe")):
            return c
    raise RuntimeError("JDK with keytool not found")


def run(cmd, env=None, cwd=None):
    print(">>", " ".join(str(c) for c in cmd))
    r = subprocess.run(cmd, env=env, cwd=cwd)
    if r.returncode != 0:
        raise SystemExit("command failed with code %d" % r.returncode)


def main():
    jdk = find_jdk()
    env = os.environ.copy()
    env["JAVA_HOME"] = jdk
    env["PATH"] = os.path.join(jdk, "bin") + os.pathsep + BT + os.pathsep + env.get("PATH", "")
    java = os.path.join(jdk, "bin", "java.exe")
    javac = os.path.join(jdk, "bin", "javac.exe")
    keytool = os.path.join(jdk, "bin", "keytool.exe")
    aapt2 = os.path.join(BT, "aapt2.exe")
    zipalign = os.path.join(BT, "zipalign.exe")
    d8 = os.path.join(BT, "d8.bat")
    apksigner = os.path.join(BT, "apksigner.bat")
    for p in (ANDROID_JAR, aapt2, zipalign, d8, apksigner, javac, java, keytool):
        if not os.path.exists(p):
            raise SystemExit("missing: " + p)

    # launcher icon
    run([sys.executable, os.path.join(ROOT, "tools", "make_apk_icon.py")])

    if os.path.isdir(BUILD):
        shutil.rmtree(BUILD)
    os.makedirs(BUILD)
    compiled = os.path.join(BUILD, "compiled.zip")
    gen = os.path.join(BUILD, "gen")
    os.makedirs(gen)

    # 1) resources
    run([aapt2, "compile", "--dir", os.path.join(PROJ, "res"), "-o", compiled], env=env)
    base_apk = os.path.join(BUILD, "base.apk")
    run([aapt2, "link", "-o", base_apk, "-I", ANDROID_JAR,
         "--manifest", os.path.join(PROJ, "AndroidManifest.xml"),
         "--java", gen, "--auto-add-overlay", compiled], env=env)

    # 2) compile Java
    sources = sorted(glob.glob(os.path.join(PROJ, "src", "**", "*.java"), recursive=True))
    sources += sorted(glob.glob(os.path.join(gen, "**", "*.java"), recursive=True))
    classes_dir = os.path.join(BUILD, "classes")
    os.makedirs(classes_dir)
    run([javac, "--release", "8", "-encoding", "UTF-8", "-nowarn",
         "-cp", ANDROID_JAR, "-d", classes_dir] + sources, env=env)

    # 3) dex
    class_files = sorted(glob.glob(os.path.join(classes_dir, "**", "*.class"), recursive=True))
    dex_dir = os.path.join(BUILD, "dex")
    os.makedirs(dex_dir)
    d8_jar = os.path.join(BT, "lib", "d8.jar")
    run([java, "-cp", d8_jar, "com.android.tools.r8.D8", "--release", "--lib", ANDROID_JAR,
         "--min-api", "21", "--output", dex_dir] + class_files, env=env)
    classes_dex = os.path.join(dex_dir, "classes.dex")
    if not os.path.isfile(classes_dex):
        raise SystemExit("d8 produced no classes.dex")

    # 4) put classes.dex into the APK
    with_dex = os.path.join(BUILD, "with-dex.apk")
    shutil.copyfile(base_apk, with_dex)
    with zipfile.ZipFile(with_dex, "a", zipfile.ZIP_DEFLATED) as z:
        z.write(classes_dex, "classes.dex", compress_type=zipfile.ZIP_DEFLATED)

    # 5) align
    aligned = os.path.join(BUILD, "aligned.apk")
    run([zipalign, "-f", "-p", "4", with_dex, aligned], env=env)

    # 6) keystore + sign
    if not os.path.isfile(KEYSTORE):
        run([keytool, "-genkeypair", "-keystore", KEYSTORE, "-storepass", KEY_PASS,
             "-keypass", KEY_PASS, "-alias", KEY_ALIAS, "-keyalg", "RSA", "-keysize", "2048",
             "-validity", "10000", "-dname", "CN=KnightForge,O=KnightForge,C=RU",
             "-storetype", "PKCS12"], env=env)
    signed = os.path.join(BUILD, "KnightForgeRemote.apk")
    apksigner_jar = os.path.join(BT, "lib", "apksigner.jar")
    run([java, "-cp", apksigner_jar, "com.android.apksigner.ApkSignerTool", "sign",
         "--ks", KEYSTORE, "--ks-key-alias", KEY_ALIAS,
         "--ks-pass", "pass:" + KEY_PASS, "--key-pass", "pass:" + KEY_PASS,
         "--out", signed, aligned], env=env)
    run([java, "-cp", apksigner_jar, "com.android.apksigner.ApkSignerTool", "verify",
         "--verbose", signed], env=env)

    os.makedirs(os.path.dirname(OUT_APK), exist_ok=True)
    shutil.copyfile(signed, OUT_APK)
    print("APK OK:", OUT_APK, os.path.getsize(OUT_APK), "bytes")


if __name__ == "__main__":
    main()
