#!/bin/sh
# Builds one kind of package into dist/: build.sh source|deb|rpm|appimage VERSION
set -eu
cd "$(dirname "$0")/.."
kind=$1 version=$2
dist=$PWD/dist
work=$(mktemp -d)
trap 'rm -rf "${work:?}"' EXIT
mkdir -p "$dist"

install_to() {	# the files as a package has them
	make BUILD="$work/build" PREFIX=/usr UNITS=/usr/lib/systemd/user DESTDIR="$1" install
	strip "$1/usr/bin/orpheus"
	install -Dm644 LICENSE "$1/usr/share/doc/orpheus/copyright"
}

case $kind in
source)
	git archive --prefix="orpheus-$version/" -o "$dist/orpheus-$version.tar.gz" HEAD ;;
deb)
	install_to "$work/root"
	mkdir "$work/root/DEBIAN"
	sed "s/@VERSION@/$version/; s/@ARCH@/$(dpkg --print-architecture)/" packaging/control \
		> "$work/root/DEBIAN/control"
	dpkg-deb --root-owner-group --build "$work/root" "$dist/" ;;
rpm)
	[ -f "$dist/orpheus-$version.tar.gz" ] || "$0" source "$version"
	rpmbuild -bb --define "_topdir $work" --define "_sourcedir $dist" \
		--define "version_ $version" packaging/orpheus.spec
	cp "$work"/RPMS/*/*.rpm "$dist/" ;;
appimage)	# appimagetool has to be on the PATH, or in $APPIMAGETOOL
	install_to "$work/root"
	rm -r "$work/root/usr/lib"
	install -m755 packaging/AppRun "$work/root/AppRun"
	cp packaging/orpheus.desktop assets/icon.svg "$work/root/"
	mv "$work/root/icon.svg" "$work/root/orpheus.svg"
	ARCH=$(uname -m) "${APPIMAGETOOL:-appimagetool}" --no-appstream "$work/root" \
		"$dist/Orpheus-$version-$(uname -m).AppImage" ;;
esac
ls -l "$dist"
