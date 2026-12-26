# ivory for nix: nix build, or the overlay in flake.nix. its menus run
# fuzzel, cliphist, wl-clipboard, waylock, wpctl and brightnessctl from
# PATH: moonchild's NixOS module installs them (and waylock's pam)
{
  lib,
  stdenv,
  pkg-config,
  wayland-scanner,
  wayland-protocols,
  wayland,
  pixman,
  fcft,
  libpng,
  version ? "git",
}:

stdenv.mkDerivation {
  pname = "ivory";
  inherit version;

  # the source, not the gifs
  src = lib.fileset.toSource {
    root = ./.;
    fileset = lib.fileset.unions [
      ./Makefile
      ./config.h
      ./ivory.c
      ./ivory-menu
      ./ivory.1
      ./ivory-menu.1
      ./protocols
      ./LICENSE
    ];
  };

  strictDeps = true;
  nativeBuildInputs = [
    pkg-config
    wayland-scanner
  ];
  buildInputs = [
    wayland
    wayland-protocols
    pixman
    fcft
    libpng
  ];

  makeFlags = [ "PREFIX=$(out)" ];

  meta = {
    description = "moonchild's bar";
    homepage = "https://github.com/tslight/ivory";
    license = lib.licenses.isc;
    platforms = lib.platforms.linux;
    mainProgram = "ivory";
  };
}
