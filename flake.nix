{
  description = "free_horses — out-of-tree LKM that frees the horses";

  # Tracks nixpkgs-unstable, so the kernel here drifts from the host's `uname -r`
  # as unstable advances. Building always works; insmod on the host only works
  # when the two happen to agree. `make check` and the shellHook below both
  # catch the mismatch, and flake.lock pins the drift until you `nix flake update`.
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";

  outputs = { self, nixpkgs }:
    let
      # This flake is deliberately scoped to this machine: one system, one
      # kernel. Building for other kernels is the Makefile's job — point it at
      # any kernel build tree with `make KDIR=...`.
      system = "x86_64-linux";
      pkgs = import nixpkgs { inherit system; };
      lib = pkgs.lib;

      # Host runs 6.18.43; unstable's 6.18 series will be at or ahead of that
      # point release.
      kernelPackages = pkgs.linuxPackages_6_18 or pkgs.linuxPackages;
      kernel = kernelPackages.kernel;
      kdir = "${kernel.dev}/lib/modules/${kernel.modDirVersion}/build";
    in
    {
      packages.${system}.default = pkgs.stdenv.mkDerivation {
        pname = "free_horses";
        version = "0.1.0";
        src = lib.cleanSource ./.;

        nativeBuildInputs = kernel.moduleBuildDependencies;
        makeFlags = [ "KDIR=${kdir}" ];

        installPhase = ''
          install -Dm444 free_horses.ko \
            $out/lib/modules/${kernel.modDirVersion}/extra/free_horses.ko
        '';

        meta = {
          description = "free_horses built against Linux ${kernel.version}";
          platforms = [ system ];
        };
      };

      checks.${system}.build = self.packages.${system}.default;

      devShells.${system}.default = pkgs.mkShell {
        nativeBuildInputs = kernel.moduleBuildDependencies ++ (with pkgs; [
          gnumake
          kmod # insmod / rmmod / modinfo
          bear # compile_commands.json for clangd
          clang-tools
          qemu_kvm # never load an untested tty hook on the host
          socat # drive a pty from a script
          util-linux
          pahole
        ]);

        KDIR = kdir;
        KVER = kernel.modDirVersion;

        shellHook = ''
          echo "free_horses dev shell"
          echo "  target kernel  : ${kernel.modDirVersion}"
          echo "  running kernel : $(uname -r)"
          if [ "${kernel.modDirVersion}" != "$(uname -r)" ]; then
            echo "  !! mismatch — builds fine, but insmod on this host will fail."
          fi
        '';
      };

      formatter.${system} = pkgs.nixpkgs-fmt;
    };
}
