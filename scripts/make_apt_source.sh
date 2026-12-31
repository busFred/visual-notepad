#!/usr/bin/env bash
# Makes a signed package source for apt out of finished .deb files, as a folder
# of plain files for any web server (GitHub Pages: .github/workflows/apt.yml).
#
#   scripts/make_apt_source.sh <folder with .deb files> <new folder> <https address>
#
# Signs with the one secret key in gpg's keyring (GNUPGHOME). Needs
# apt-ftparchive (package apt-utils) and gpg.
set -euo pipefail
umask 022
debs="$(cd "$1" && pwd)"
out="$2"
url="${3%/}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

mapfile -t keys < <(gpg --batch --list-secret-keys --with-colons | awk -F: '$1=="sec"{p=1} $1=="fpr"&&p{print $10; p=0}')
[ "${#keys[@]}" = 1 ] || { echo "expected one secret key, found ${#keys[@]}" >&2; exit 1; }
key="${keys[0]}"

mkdir "$out"   # fails if it is there: no leftovers of an earlier run
cd "$out"
mkdir -p pool/main dists/stable
cp "$debs"/*.deb pool/main/
for arch in amd64 arm64; do
    ls pool/main/*_"$arch".deb >/dev/null   # a release without one of them is broken
    dir="dists/stable/main/binary-$arch"
    mkdir -p "$dir"
    apt-ftparchive --arch "$arch" packages pool/main >"$dir/Packages"
    gzip -9nk "$dir/Packages"
    # Under their hash too: a cache on the way that still holds the list of the
    # last release then cannot be mixed up with the new Release file.
    mkdir -p "$dir/by-hash/SHA256" "$dir/by-hash/SHA512"
    for file in "$dir/Packages" "$dir/Packages.gz"; do
        cp "$file" "$dir/by-hash/SHA256/$(sha256sum "$file" | cut -d' ' -f1)"
        cp "$file" "$dir/by-hash/SHA512/$(sha512sum "$file" | cut -d' ' -f1)"
    done
done
release="$(mktemp)"
apt-ftparchive \
    -o APT::FTPArchive::Release::Origin="Visual Notepad" \
    -o APT::FTPArchive::Release::Label="Visual Notepad" \
    -o APT::FTPArchive::Release::Suite=stable \
    -o APT::FTPArchive::Release::Codename=stable \
    -o APT::FTPArchive::Release::Architectures="amd64 arm64" \
    -o APT::FTPArchive::Release::Components=main \
    -o APT::FTPArchive::Release::Acquire-By-Hash=yes \
    release dists/stable >"$release"
install -m 644 "$release" dists/stable/Release
rm "$release"
gpg --batch --yes --local-user "$key" --digest-algo SHA512 --clearsign -o dists/stable/InRelease dists/stable/Release
gpg --batch --yes --local-user "$key" --digest-algo SHA512 --armor --detach-sign -o dists/stable/Release.gpg dists/stable/Release

gpg --batch --armor --export "$key" >visnotepad.asc
# The one file users add. The key is inside, so it holds for this source only.
{
    cat <<END
Types: deb
URIs: $url/
Suites: stable
Components: main
Signed-By:
END
    sed 's/^$/./; s/^/ /' visnotepad.asc
} >visnotepad.sources
sed "s#@URL@#$url#g" "$here/packaging/linux/apt-index.html" >index.html
