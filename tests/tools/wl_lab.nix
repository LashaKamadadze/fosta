let pkgs = (builtins.getFlake "nixpkgs").legacyPackages.${builtins.currentSystem};
    gi = with pkgs; [ gtk4 pango.out gdk-pixbuf graphene glib.out harfbuzz.out gobject-introspection-unwrapped cairo ];
in pkgs.runCommand "wl-lab" { } ''
  mkdir -p $out/bin
  ln -s ${pkgs.python3.withPackages (p: [ p.pygobject3 p.pycairo p.pyqt6 ])}/bin/python3 $out/bin/lab-python
  cat > $out/env <<X
  export GI_TYPELIB_PATH=${pkgs.lib.makeSearchPath "lib/girepository-1.0" gi}
  export QT_PLUGIN_PATH=${pkgs.qt6.qtbase}/lib/qt-6/plugins:${pkgs.qt6.qtwayland}/lib/qt-6/plugins
  export LAB_ICONS=${pkgs.adwaita-icon-theme}/share/icons
  export LAB_SCHEMAS=${pkgs.gtk4}/share/gsettings-schemas/${pkgs.gtk4.name}:${pkgs.gsettings-desktop-schemas}/share/gsettings-schemas/${pkgs.gsettings-desktop-schemas.name}
  X
''
