{
  lib,
  stdenv,
  fetchFromGitHub,
  fetchurl,

  cmake,
  git,
  lld,
  ninja,
  pkg-config,
  vulkan-headers,
  makeWrapper,

  capstone,
  curl,
  fontconfig,
  gamemode,
  glib,
  glib-networking,
  gtk4,
  hicolor-icon-theme,
  libadwaita,
  elfutils,
  ffmpeg,
  libglvnd,
  libplacebo,
  libpng,
  libsecret,
  libsoup_3,
  libutf8proc,
  libyaml,
  minizip,
  nlohmann_json,
  openssl,
  openxr-loader,
  sdl3,
  sdl3-ttf,
  vulkan-loader,
  webkitgtk_6_0,
  zlib,
}:
let
  # submodules are not part of the flake source tree
  # so Vulkan-Headers is fetched from its pinned upstream revision
  vulkanHeadersSrc = fetchFromGitHub {
    owner = "KhronosGroup";
    repo = "Vulkan-Headers";
    rev = "d277a0a3cda9c682708c93279f0c72cd6b0ae3f3";
    hash = "sha256-TovDv0Aj7HI5FtTFfGuLmjlMt79djZsuyKpGG2lsaoU=";
  };

  # The VR renderer needs only SMAA's lookup textures and licence.
  smaaFile =
    path: hash:
    fetchurl {
      url = "https://raw.githubusercontent.com/iryoku/smaa/71c806a838bdd7d517df19192a20f0c61b3ca29d/${path}";
      inherit hash;
    };
  smaaAreaTex = smaaFile "Textures/AreaTex.h" "sha256-GTO/Q86GunH37V8PqUsUhhDGNNwzlbm8Z6gX1R7nOvI=";
  smaaSearchTex = smaaFile "Textures/SearchTex.h" "sha256-H6wxWrX4e2AIPJuDh68X8FYgTT0b8hUA8qzFs+jBo3o=";
  smaaLicense = smaaFile "LICENSE.txt" "sha256-K4SLZ7pQrEC1PhHPHM2u4qGQyoO0ZSy6aVpfHOgfUq4=";

  src = ../..;

  lines = lib.splitString "\n" (builtins.readFile (lib.path.append src "CMakeLists.txt"));

  matches = map (builtins.match "[[:space:]]*VERSION[[:space:]]+([0-9][0-9.]*).*") lines;

  match = lib.findFirst (m: m != null) null matches;

  version =
    if match == null then throw "could not find VERSION in CMakeLists.txt" else builtins.elemAt match 0;
in
stdenv.mkDerivation (finalAttrs: {
  pname = "nightcap";
  inherit version;
  inherit src;

  nativeBuildInputs = [
    cmake
    git
    lld
    ninja
    pkg-config
    vulkan-headers
    makeWrapper
  ];

  buildInputs = [
    capstone
    curl
    fontconfig
    # Loaded with dlmopen at runtime. Keeping it here also adds libgamemode.so.0
    # to the wrapped binaries' and development shell's LD_LIBRARY_PATH.
    gamemode
    glib
    glib-networking
    gtk4
    hicolor-icon-theme
    libadwaita
    elfutils
    ffmpeg
    libglvnd
    libplacebo
    libpng
    libsecret
    libsoup_3
    libutf8proc
    libyaml
    minizip
    nlohmann_json
    openssl
    openxr-loader
    sdl3
    sdl3-ttf
    vulkan-loader
    webkitgtk_6_0
    zlib
  ];

  preConfigure = ''
    rm -rf third_party/Vulkan-Headers
    cp -r --no-preserve=mode ${vulkanHeadersSrc} third_party/Vulkan-Headers
    install -Dm644 ${smaaAreaTex} third_party/smaa/Textures/AreaTex.h
    install -Dm644 ${smaaSearchTex} third_party/smaa/Textures/SearchTex.h
    install -Dm644 ${smaaLicense} third_party/smaa/LICENSE.txt
  '';

  # nixpkgs installs the header we need under include/libutf8proc
  NIX_CFLAGS_COMPILE = "-I${libutf8proc}/include/libutf8proc";

  cmakeFlags = [
    "-DCMAKE_BUILD_TYPE=Release"
    "-DCMAKE_INSTALL_LIBDIR=lib"
    "-DMOCKTAIL_DEFAULT_COMPATIBILITY_MANIFEST=${placeholder "out"}/share/mocktail/metadata/roblox_compatibility.json"
    "-DMOCKTAIL_DEFAULT_SIGNING_TRUST_MANIFEST=${placeholder "out"}/share/mocktail/metadata/roblox_signing_certificates.json"
    "-DMOCKTAIL_ENABLE_VR=ON"
    "-DMOCKTAIL_USE_SYSTEM_OPENXR=ON"
    "-DBUILD_TESTING=OFF"
  ];

  postInstall = ''
    for binary in $out/bin/*; do
    	wrapProgram "$binary" --prefix LD_LIBRARY_PATH : ${lib.makeLibraryPath finalAttrs.buildInputs} --prefix GIO_EXTRA_MODULES : "${glib-networking}/lib/gio/modules"
    done
  '';

  meta = with lib; {
    description = "Android x86-64 Roblox compatibility runtime for Linux";
    homepage = "https://github.com/CoderDayton/nightcap";
    license = licenses.asl20;
    platforms = [
      "x86_64-linux"
      "aarch64-linux"
    ];
    mainProgram = "mocktail";
  };
})
