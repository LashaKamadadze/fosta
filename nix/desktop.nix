# What a desktop reads: the entry, the service, the description for software centres, the icons
{
  runCommand,
  appstream,
  desktop-file-utils,
  fosta,
  librsvg,
}:

runCommand "fosta-desktop"
  {
    nativeBuildInputs = [
      appstream
      desktop-file-utils
      librsvg
    ];
  }
  ''
    id=ge.fosta.Mail share=${fosta}/share
    desktop-file-validate $share/applications/$id.desktop
    appstreamcli validate --no-net $share/metainfo/$id.metainfo.xml
    grep -q '<release version="${fosta.version}"' $share/metainfo/$id.metainfo.xml
    # A launcher starts it by its service (DBusActivatable), so name and path must be right
    grep -qx "Name=$id" $share/dbus-1/services/$id.service
    grep -qx "Exec=${fosta}/bin/fosta --hidden" $share/dbus-1/services/$id.service
    grep -qx "Icon=$id" $share/applications/$id.desktop
    for size in 16 24 32 48 64 128 256 512; do
      test -s $share/icons/hicolor/''${size}x$size/apps/$id.png
    done
    rsvg-convert $share/icons/hicolor/scalable/apps/$id.svg -o icon.png
    touch $out
  ''
