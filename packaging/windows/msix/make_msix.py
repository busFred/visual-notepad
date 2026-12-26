#!/usr/bin/env python3
"""Packs the deployed application folder as an MSIX package for the Microsoft Store.

  make_msix.py --source dist/visnotepad --version 0.0.24 --out dist/store [--sdk-bin DIR]

--source is the folder scripts/deploy_windows.py makes, also the content of
the portable zip. --sdk-bin holds makeappx.exe and makepri.exe: by default the
newest installed Windows SDK's, else the bin\\<version>\\x64 folder of
Microsoft's NuGet package Microsoft.Windows.SDK.BuildTools, unpacked.

The package is not signed: the Store signs it, and Windows installs no
unsigned package. To try one, sign it with a certificate the machine trusts
whose subject is the publisher in identity.json.

identity.json has what Partner Center shows under Product management >
Product identity, and a name reserved for the app there ("Visual Notepad" was
taken); the upload is refused if they differ.

The icons are resources/app/visnotepad.svg at the sizes Windows asks for.
"""

import argparse
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from xml.sax.saxutils import escape

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(here))
sys.dont_write_bytecode = True
from make_associations import TYPES  # noqa: E402

# Windows lets no package register for these: makeappx refuses the manifest.
REFUSED = {"bat", "cmd"}


def package_version(version):
    """The app's version as the Store takes it: the first number may not be 0
    and the fourth must be, so 0.0.24 is 1.0.24.0 (and 1.2.3 is 2.2.3.0: always
    one more, or 1.0.0 would come before 0.0.24)."""
    if not re.fullmatch(r"\d+\.\d+\.\d+", version):
        sys.exit("not a version like 0.0.24: " + version)
    major, minor, patch = (int(n) for n in version.split("."))
    numbers = (major + 1, minor, patch)
    if max(numbers) > 65535:
        sys.exit("a number over 65535 in version " + version)
    return "%d.%d.%d.0" % numbers


def file_types():
    """The installer's file types as manifest extensions: one association for
    each kind of file, named after its first type. A package cannot leave the
    choice of types to the user; Windows only offers the app for them."""
    kinds = {}
    for _, _, _, types in TYPES:
        for ext, name in types:
            if ext in REFUSED:
                continue
            kinds.setdefault(name, []).append(ext)
    lines = []
    for name, exts in kinds.items():
        lines += [
            '        <uap:Extension Category="windows.fileTypeAssociation">',
            '          <uap:FileTypeAssociation Name="%s">' % exts[0],
            "            <uap:DisplayName>%s</uap:DisplayName>" % escape(name),
            "            <uap:SupportedFileTypes>",
            *("              <uap:FileType>.%s</uap:FileType>" % ext for ext in exts),
            "            </uap:SupportedFileTypes>",
            "          </uap:FileTypeAssociation>",
            "        </uap:Extension>",
        ]
    return "\n".join(lines)


def manifest(identity, version):
    with open(os.path.join(here, "AppxManifest.xml.in"), encoding="utf-8") as f:
        text = f.read()
    values = {
        "VERSION": package_version(version),
        "FILE_TYPES": file_types(),
        **{key.upper(): escape(identity[key], {'"': "&quot;"})
           for key in ("name", "publisher", "publisher_display_name", "display_name")},
    }
    return re.sub(r"@([A-Z_]+)@", lambda m: values[m.group(1)], text)


def has_tools(folder):
    return all(os.path.isfile(os.path.join(folder, tool)) for tool in ("makepri.exe", "makeappx.exe"))


def installed_sdk():
    kits = os.path.join(os.environ.get("ProgramFiles(x86)", ""), "Windows Kits", "10", "bin")
    found = [d for d in glob.glob(os.path.join(kits, "10.*", "x64")) if has_tools(d)]
    if not found:
        sys.exit("no Windows SDK found in %s: give --sdk-bin" % kits)
    return max(found, key=lambda d: [int(n) for n in os.path.basename(os.path.dirname(d)).split(".")])


def add_icons(assets):
    """The icons, the ones by pixel size also as "unplated" for dark and light:
    without those Windows puts a coloured plate behind them on the taskbar."""
    os.makedirs(assets)
    for path in glob.glob(os.path.join(here, "icons", "*.png")):
        name = os.path.basename(path)
        shutil.copyfile(path, os.path.join(assets, name))
        if ".targetsize-" in name:
            for form in ("unplated", "lightunplated"):
                shutil.copyfile(path, os.path.join(assets, name[:-4] + "_altform-" + form + ".png"))


# Every icon in the one resources.pri: makepri's own default is a file for
# each scale, for packages split by scale.
PRI_CONFIG = """<?xml version="1.0" encoding="utf-8"?>
<resources targetOsVersion="10.0.0" majorVersion="1">
  <index root="\\" startIndexAt="\\">
    <default>
      <qualifier name="Language" value="en-US"/>
      <qualifier name="Contrast" value="standard"/>
      <qualifier name="Scale" value="100"/>
      <qualifier name="HomeRegion" value="001"/>
      <qualifier name="TargetSize" value="256"/>
      <qualifier name="LayoutDirection" value="LTR"/>
      <qualifier name="Theme" value="dark"/>
      <qualifier name="AlternateForm" value=""/>
      <qualifier name="DXFeatureLevel" value="DX9"/>
      <qualifier name="Configuration" value=""/>
      <qualifier name="DeviceFamily" value="Universal"/>
      <qualifier name="Custom" value=""/>
    </default>
    <indexer-config type="folder" foldernameAsQualifier="true" filenameAsQualifier="true" qualifierDelimiter="."/>
  </index>
</resources>
"""


def run(*command):
    done = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if done.returncode:
        # (makepri writes UTF-16.)
        encoding = "utf-16-le" if b"\0" in done.stdout else "utf-8"
        sys.exit("%s failed:\n%s" % (command[0], done.stdout.decode(encoding, "replace")))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", required=True)
    ap.add_argument("--version", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--sdk-bin")
    a = ap.parse_args()

    sdk = os.path.abspath(a.sdk_bin or installed_sdk())
    if not has_tools(sdk):
        sys.exit("no makepri.exe and makeappx.exe in " + sdk)
    if not os.path.isfile(os.path.join(a.source, "visnotepad.exe")):
        sys.exit("no visnotepad.exe in " + a.source)
    with open(os.path.join(here, "identity.json"), encoding="utf-8") as f:
        text = manifest(json.load(f), a.version)

    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    package = os.path.join(out, "visnotepad-%s-windows-x64-store.msix" % a.version)
    with tempfile.TemporaryDirectory() as tmp:
        # Indexed apart from the app, whose files are no resources of Windows' kind.
        indexed = os.path.join(tmp, "indexed")
        add_icons(os.path.join(indexed, "Assets"))
        manifest_path = os.path.join(tmp, "AppxManifest.xml")
        with open(manifest_path, "w", encoding="utf-8", newline="\r\n") as f:
            f.write(text)
        config = os.path.join(tmp, "priconfig.xml")
        with open(config, "w", encoding="utf-8") as f:
            f.write(PRI_CONFIG)
        pri = os.path.join(tmp, "resources.pri")
        run(os.path.join(sdk, "makepri.exe"), "new", "/pr", indexed, "/cf", config, "/mn", manifest_path, "/of", pri, "/o")

        content = os.path.join(tmp, "content")
        shutil.copytree(a.source, content)
        shutil.copytree(indexed, content, dirs_exist_ok=True)
        shutil.copy(manifest_path, content)
        shutil.copy(pri, content)
        run(os.path.join(sdk, "makeappx.exe"), "pack", "/d", content, "/p", package, "/h", "SHA256", "/o")
    print("wrote", package, "version", package_version(a.version))


if __name__ == "__main__":
    main()
