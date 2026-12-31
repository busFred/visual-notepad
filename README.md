# Visual Notepad

A native, lightweight Notepad replacement with Markdown editing and preview,
for Windows, Linux and macOS. Built with Qt 6 and a small Rust core. See
[docs/design.md](docs/design.md).

![A document in two columns, with a figure, formulas, a table and a flowchart](docs/screenshots/two-columns.png)

## What it does

- **Markdown, three ways:** plain source, source and page side by side, or
  editing directly in the rendered page.
- **Reading view:** a long document as one text or in two or more columns.
- **Technical notes:** common LaTeX formulas, Mermaid and Graphviz diagrams,
  algorithms in pseudocode, tables and pictures, drawn in the document.
- **Code files:** syntax highlighting, tabs, split view, several cursors, find
  and replace. It is an editor, not a development environment: it does not
  run, build or debug code.
- **Printing** and saving as PDF.
- **One file to send:** a document with its pictures as a TextPack, which other
  Markdown apps open too.
- **Private:** no account, ads, usage tracking or analytics. Pictures from the
  web are loaded only after you choose "Load images".

Formulas, source on the left and the finished page on the right:

![LaTeX formulas in a document](docs/screenshots/formulas.png)

A figure and a flowchart:

![A figure and a flowchart](docs/screenshots/diagram.png)

Source code:

![A Python file with syntax highlighting](docs/screenshots/code.png)

## Install on Debian and Ubuntu

For Debian 13, Ubuntu 24.04 and newer. Add the package source once, then
install. New versions arrive with the normal system updates.

```sh
sudo wget -O /etc/apt/sources.list.d/visnotepad.sources https://busfred.github.io/visual-notepad/visnotepad.sources
sudo apt update
sudo apt install visnotepad
```

## Building on Linux

The toolchain lives in the ignored `.toolchain/` directory, so nothing is
installed system-wide.

1. Create the conda environment (any conda; base is not touched):

   ```sh
   conda create -p .toolchain/env --override-channels -c conda-forge \
       "qt6-main>=6.10" rust cmake ninja cxx-compiler c-compiler \
       libgl-devel libegl-devel pkg-config git perl
   ```

2. Build KDE's Extra CMake Modules and KSyntaxHighlighting into
   `.toolchain/kf6`:

   ```sh
   source scripts/dev-env.sh
   mkdir -p .toolchain/src && cd .toolchain/src
   git clone --depth 1 -b v6.31.0 https://invent.kde.org/frameworks/extra-cmake-modules.git
   git clone --depth 1 -b v6.31.0 https://invent.kde.org/frameworks/syntax-highlighting.git
   cmake -S extra-cmake-modules -B build-ecm -G Ninja -DCMAKE_INSTALL_PREFIX="$PWD/../kf6" -DBUILD_TESTING=OFF
   cmake --build build-ecm && cmake --install build-ecm
   cmake -S syntax-highlighting -B build-ksh -G Ninja -DCMAKE_BUILD_TYPE=Release \
       -DCMAKE_INSTALL_PREFIX="$PWD/../kf6" -DBUILD_TESTING=OFF
   cmake --build build-ksh && cmake --install build-ksh
   cd ../..
   ```

3. Build, test and run:

   ```sh
   source scripts/dev-env.sh
   cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
   cmake --build build
   ctest --test-dir build --output-on-failure
   build/visnotepad README.md
   ```

Set `VN_SCREENSHOT=/path/shot.png` when running the tests to save a
rendering of the main window.

## macOS

Releases have a disk image for Apple Silicon (`macos-arm64`) and one for
Intel Macs (`macos-x86_64`), for macOS 11 or later. The app is signed ad hoc,
not notarized: the first time, open it, then allow it under System Settings >
Privacy & Security > Open Anyway.

To build one, use the conda environment in `ci/environment-macos.yml`, build
ECM and KSyntaxHighlighting as above, then:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0
cmake --build build
python3 scripts/package_macos.py --build-dir build --env "$CONDA_PREFIX" --kf6 <kf6 prefix>
```

## Microsoft Store

`packaging/windows/msix/make_msix.py` packs the Windows application folder
(also the content of the portable zip) as an MSIX package for the Microsoft
Store. CI builds it as the artifact `windows-x64-store`. It is unsigned, as the
Store signs it, so it is not among the releases' downloads. Its version
there is the app's with a fourth number: 1.0.0 is 1.0.0.0.

## License

MIT; see [LICENSE](LICENSE). Third-party components and their licenses are
listed in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).
