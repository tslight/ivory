{
  description = "ivory: moonchild's bar";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { self, nixpkgs }:
    let
      systems = [
        "x86_64-linux"
        "aarch64-linux"
      ];
      each = f: nixpkgs.lib.genAttrs systems (s: f nixpkgs.legacyPackages.${s});
    in
    {
      # nixpkgs.overlays = [ ivory.overlays.default ]; then pkgs.ivory
      overlays.default = final: prev: {
        ivory = final.callPackage ./package.nix {
          version = "0.1-${self.shortRev or self.dirtyShortRev or "dirty"}";
        };
      };

      packages = each (pkgs: rec {
        ivory = (pkgs.extend self.overlays.default).ivory;
        default = ivory;
      });

      checks = each (pkgs: {
        inherit (self.packages.${pkgs.stdenv.hostPlatform.system}) ivory;
      });

      formatter = each (pkgs: pkgs.nixfmt-tree);
    };
}
