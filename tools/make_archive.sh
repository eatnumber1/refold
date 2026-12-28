#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Archives all that builds refold, and builds it from that without a network
# (README.md, "Releases"):
#
#   tools/make_archive.sh OUT
#
# OUT is a new directory, on a disk with 20 GB free. Only its parts of the archive,
# SHA256SUMS and CONTENTS.txt stay in it.
#
# This is no target of Bazel's, as it runs Bazel, and it uses programs of the
# machine: bash, coreutils, curl, dpkg, git, jq, tar, unshare and Java 21 or later
# (JAVA_HOME). What it archives is made without them.
set -euo pipefail

if [[ $# != 1 ]]; then
  echo "usage: tools/make_archive.sh OUT" >&2
  exit 2
fi
if [[ -n $(git status --porcelain) ]]; then
  echo "The checkout has changes, which would not be in the archive." >&2
  exit 1
fi
: "${JAVA_HOME:?has to be the directory of a Java 21 or later}"

mkdir "$1"
out=$(realpath "$1")
work=$out/work
archive=$work/refold-archive
mkdir -p "$archive/debian-sources"

download() {
  curl --fail --silent --show-error --location --retry 5 --output "$1" "$2"
}

# Bazel keeps some of what it unpacks as nobody may write it.
remove() {
  chmod -R u+w "$@"
  rm -rf "$@"
}

echo "== Build refold as usual, and keep what is downloaded for it"
usual=(bazel --output_base="$work/usual")
build=(build --config=local --noshow_progress --repo_contents_cache= //refold)
"${usual[@]}" "${build[@]}" --repository_cache="$archive/cache" --symlink_prefix=/
cp "$("${usual[@]}" info --config=local bazel-bin)/refold/refold" "$work/refold"
"${usual[@]}" shutdown
remove "$work/usual"

echo "== The history of refold, and Bazel"
git bundle create "$archive/refold.bundle" HEAD
# The usual one has a Java in it, whose source would have to go with it.
version=$(<.bazelversion)
bazel=bazel_nojdk-$version-linux-x86_64
url=https://github.com/bazelbuild/bazel/releases/download/$version/$bazel
download "$work/$bazel" "$url"
download "$work/$bazel.sha256" "$url.sha256"
(cd "$work" && sha256sum --check "$bazel.sha256")
install -m 755 "$work/$bazel" "$archive/bazel"

# Those under the GPL or the LGPL may be published only with their source.
echo "== The sources of Debian's packages"
grep -rl --max-count=1 '^!<arch>' "$archive/cache" > "$work/packages"
while IFS= read -r package; do
  dpkg-deb --field "$package" Package Source Version 2>/dev/null | awk '
    /^Package: / { name = $2 }
    /^Version: / { version = $2 }
    # NAME, or NAME (VERSION) if that is another than the version of the package.
    /^Source: / { source = $2; if (NF > 2) of_source = substr($3, 2, length($3) - 2) }
    END { if (name) print (source ? source : name), (of_source ? of_source : version) }'
done < "$work/packages" | sort -u > "$work/sources"
if [[ ! -s $work/sources ]]; then
  echo "No package of Debian's was found, but the toolchain has some." >&2
  exit 1
fi
while read -r source version; do
  echo "$source $version"
  escaped=$(jq --null-input --raw-output --arg version "$version" '$version | @uri')
  download "$work/files.json" \
    "https://snapshot.debian.org/mr/package/$source/$escaped/srcfiles?fileinfo=1"
  jq --raw-output '.fileinfo | to_entries[] | "\(.key) \(.value[0].name)"' \
    "$work/files.json" > "$work/files"
  grep -q '\.dsc$' "$work/files"
  while read -r hash name; do
    download "$archive/debian-sources/$name" "https://snapshot.debian.org/file/$hash"
    echo "$hash  $archive/debian-sources/$name" | sha1sum --check --quiet
  done < "$work/files"
done < "$work/sources"

echo "== Pack it"
# For each file its size, its path, whose name in the cache is its hash, and the
# first file in it.
(
  cd "$archive"
  find . -type f -printf '%P\n' | LC_ALL=C sort | while IFS= read -r file; do
    first=$(tar --list --file="$file" 2>/dev/null | head --lines=1 || true)
    echo "$(stat --format=%s "$file") $file $first"
  done
) > "$out/CONTENTS.txt"
# GitHub takes files of less than 2 GiB.
tar --create --directory="$work" --sort=name --owner=0 --group=0 --numeric-owner \
  refold-archive | split --bytes=1900M --numeric-suffixes - "$out/refold-archive.tar.part-"
(cd "$out" && sha256sum refold-archive.tar.part-* CONTENTS.txt > SHA256SUMS)
remove "$archive"

echo "== Build refold from it, as README.md says, without a network"
as_root=()
[[ $(id -u) == 0 ]] || as_root=(sudo)
# Without a server of Bazel's, as there is not even a network in the machine, and
# without the statistics of the network, which crash Bazel then.
# sudo may set a JAVA_HOME of its own, from /etc/environment.
"${as_root[@]}" env JAVA_HOME="$JAVA_HOME" unshare --net bash -euo pipefail -c '
  mkdir "$2/restored"
  cd "$2/restored"
  (cd "$1" && sha256sum --check SHA256SUMS)
  cat "$1"/refold-archive.tar.part-* | tar --extract
  cd refold-archive
  git clone --quiet refold.bundle refold
  cd refold
  shift 2
  ../bazel --batch --output_base="$PWD/../base" "$@" \
    --repository_cache="$PWD/../cache" --noexperimental_collect_system_network_usage
  cmp bazel-bin/refold/refold ../../../refold
' bash "$out" "$work" "${build[@]}"
echo "It is the same program."
"${as_root[@]}" chmod -R u+w "$work"
"${as_root[@]}" rm -rf "$work"
