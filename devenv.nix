{ pkgs, inputs, ... }:
let
  qt = pkgs.qt6;
  pluginPrefix = qt.qtbase.qtPluginPrefix;
  jank = inputs.jank.packages.${pkgs.stdenv.system}.default;
in
{
  packages = [
    jank
    qt.qtbase
    qt.qtwayland
    pkgs.portaudio
    pkgs.alsa-lib   # MIDI input (ALSA sequencer)
    pkgs.pipewire   # ALSA plugin: Nix alsa-lib can't load the host's
    pkgs.clang      # builds target/libdaisysp.so against the same glibc as jank
    pkgs.gcc
    pkgs.pkg-config
  ];

  env = {
    # Same flag name as jank-qt: one glibc, no host-binary patching needed.
    JQT_NIX_ENV = "1";
    JANK = "${jank}/bin/jank";
    # Host ALSA config (Fedora: /etc/alsa/conf.d/*pipewire*) routes the
    # default device to PipeWire; Nix's alsa-lib looks for the plugin in its
    # own store path unless told otherwise.
    ALSA_PLUGIN_DIR = "${pkgs.pipewire}/lib/alsa-lib";
    QT_PLUGIN_PATH = "${qt.qtbase}/${pluginPrefix}:${qt.qtwayland}/${pluginPrefix}";
    FONTCONFIG_FILE = pkgs.makeFontsConf { fontDirectories = [ pkgs.dejavu_fonts ]; };
  };

  scripts.dev.exec = ''
    cd "$DEVENV_ROOT" && exec ./dev "$@"
  '';
  scripts.test.exec = ''
    cd "$DEVENV_ROOT" && exec ./run-tests "$@"
  '';

  enterTest = ''
    test
  '';
}
