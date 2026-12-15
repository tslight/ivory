# Maintainer: tslight <tslight@pm.me>
pkgname=ivory-git
_pkgname=ivory
pkgver=0.1
pkgrel=1
pkgdesc='Suckless vertical bar for Wayland compositors'
arch=(x86_64)
url='https://github.com/tslight/ivory'
license=(ISC)
depends=(glibc wayland pixman fcft libpng ttf-dejavu
         fuzzel cliphist wl-clipboard waylock wireplumber brightnessctl)
makedepends=(git wayland-protocols)
optdepends=('systemd: apps launched in their own scopes'
            'emacs: pinned app'
            'librewolf: pinned app')
provides=("$_pkgname")
conflicts=("$_pkgname")
options=(!debug)
source=("git+$url.git")
sha256sums=(SKIP)

# a version per commit, so pacman -Syu sees each one as an update
pkgver() {
	cd "$_pkgname"
	printf '0.1.r%s.%s' "$(git rev-list --count HEAD)" "$(git rev-parse --short=7 HEAD)"
}

build() {
	make -C "$_pkgname" PREFIX=/usr
}

package() {
	make -C "$_pkgname" PREFIX=/usr DESTDIR="$pkgdir" install
	install -Dm644 "$_pkgname/LICENSE" "$pkgdir/usr/share/licenses/$pkgname/LICENSE"
}
