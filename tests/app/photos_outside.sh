#!/usr/bin/env bash
# What tests/test_photo.c cannot see with our own readers: photos and films by many encoders and options, each with a place, names and comments written in, are written anew,
# and other programs say that the pixels, the frames and the sound are the same, and that no word is left.   tests/app/photos_outside.sh [PHOTO, the built tests/test_photo] [SEED]
[ -n "${INSIDE:-}" ] || exec env INSIDE=1 nix shell nixpkgs#exiftool nixpkgs#imagemagick nixpkgs#ffmpeg-full nixpkgs#libjxl -c bash "$0" "$(realpath "${1:-build/tests/photo}")" "${2:-1}"
photo=$1 seed=$2 dir=$(mktemp -d /tmp/fosta-outside-XXXXXX); trap 'rm -rf "$dir"' EXIT; cd "$dir" || exit 1; mkdir new
w=$((40 + seed * 37 % 160)) h=$((30 + seed * 53 % 120))
export SVT_LOG=0
magick -seed "$seed" -size ${w}x$h plasma:red-blue b.png; magick -seed "$seed" -size 33x21 plasma:green-yellow c.png
icc=$(ls "$(nix build --no-link --print-out-paths nixpkgs#colord 2>/dev/null | tail -1)"/share/color/icc/colord/sRGB.icc 2>/dev/null); [ -n "$icc" ] && cp "$icc" p.icc
G="-GPSLatitude=41.7151 -GPSLatitudeRef=N -GPSLongitude=44.8271 -GPSLongitudeRef=E -Make=Testcam -Artist=Ana -Copyright=Ana"; X="-XMP-exif:GPSLatitude=41.7151 -XMP-photoshop:City=Tbilisi -IPTC:City=Tbilisi"
i=0; for o in "-quality 90" "-quality 50 -interlace JPEG" "-colorspace Gray" "-colorspace CMYK" "-sampling-factor 1x1" "-sampling-factor 2x1 -define jpeg:restart-interval=2" "-quality 100 -define jpeg:arithmetic-coding=true"; do i=$((i+1)); magick b.png $o j$i.jpg; [ -n "$icc" ] && [ $i != 3 ] && [ $i != 4 ] && magick j$i.jpg -profile p.icc j$i.jpg; exiftool -q -overwrite_original -Orientation#=$((i % 8 + 1)) $G $X j$i.jpg; done
i=0; for o in "-compress none" "-compress LZW" "-compress LZW -define tiff:predictor=2" "-compress Zip -endian MSB" "-compress RLE" "-compress JPEG" "-monochrome -compress Group4" "-monochrome -compress Fax" "-depth 16 -compress none" "-define tiff:tile-geometry=32x32 -compress Zip" "-colors 16 -type Palette" "-alpha set -channel A -evaluate set 50% +channel" "-colorspace CMYK" "-define tiff:rows-per-strip=5 -compress none" "-interlace plane"; do i=$((i+1)); magick b.png $o t$i.tif; exiftool -q -overwrite_original $G $X t$i.tif; done
magick b.png c.png -compress LZW t20.tif; exiftool -q -overwrite_original $G t20.tif; magick b.png TIFF64:t21.tif; exiftool -q -overwrite_original $G t21.tif
i=0; for o in "-type Palette" "-depth 16" "-colorspace Gray" "-alpha set -channel A -evaluate set 50% +channel" "-interlace PNG" "-colors 2"; do i=$((i+1)); magick b.png $o p$i.png; [ -n "$icc" ] && [ $i != 3 ] && magick p$i.png -profile p.icc p$i.png; exiftool -q -overwrite_original $G $X -PNG:Comment=Tbilisi p$i.png; done
magick -delay 10 b.png \( b.png -negate \) \( b.png -flop \) -loop 0 a1.gif; magick b.png -colors 30 -comment Tbilisi a2.gif; magick -delay 10 b.png \( b.png -negate \) -loop 3 -quality 80 a3.webp; magick b.png -define webp:lossless=true a4.webp; magick b.png -alpha set -channel A -evaluate set 50% +channel -quality 70 a5.webp
for f in a1.gif a2.gif; do exiftool -q -overwrite_original -XMP-photoshop:City=Tbilisi $f; done; for f in a3.webp a4.webp a5.webp; do exiftool -q -overwrite_original -Orientation#=6 $G -XMP-photoshop:City=Tbilisi $f; done
for o in "BMP3:m1.bmp" "BMP:m2.bmp"; do magick b.png $o; done; magick b.png -colors 16 -type Palette m3.bmp; magick b.png -monochrome m4.bmp; cat c.png >> m1.bmp
i=0; for o in "-quality 60" "-quality 60 -depth 10" "-alpha set -channel A -evaluate set 50% +channel" "-define heic:chroma=444"; do i=$((i+1)); magick b.png $o h$i.heic; magick b.png $o v$i.avif; exiftool -q -overwrite_original $G $X h$i.heic v$i.avif; done; magick -size 1100x900 plasma:red-blue h9.heic; exiftool -q -overwrite_original $G h9.heic
magick b.png -quality 40 k1.jp2; magick b.png -quality 0 k2.jp2; magick b.png k3.j2c; exiftool -q -overwrite_original $G $X k1.jp2 k2.jp2
S="-f lavfi -i testsrc2=s=160x120:d=1:r=25 -f lavfi -i sine=d=1"; M="-metadata location=+41.7151+044.8271/ -metadata title=Tbilisi -metadata comment=Tbilisi"
f() { ffmpeg -v error $S $M "$@"; }
f -c:v libx264 -bf 2 -c:a aac f1.mp4; f -c:v libx265 -tag:v hvc1 -c:a aac f2.mp4; f -c:v libsvtav1 -c:a libopus f3.mp4; f -c:v libvpx-vp9 -c:a flac -strict -2 f4.mp4; f -c:v prores_ks -c:a pcm_s16le f5.mov; f -c:v libx264 -c:a alac f6.mov; f -c:v mpeg4 -c:a libmp3lame f7.mp4; f -c:v libx264 -c:a ac3 -movflags +faststart f8.mp4; f -c:v libx264 -c:a aac -movflags +frag_keyframe+empty_moov f9.mp4; f -c:v libx264 -an f10.mp4
ffmpeg -v error -display_rotation 90 -i f1.mp4 -c copy f11.mp4; printf '1\n00:00:00,000 --> 00:00:01,000\n[latitude: 41.7151]\n' > s.srt; ffmpeg -v error -i f1.mp4 -i s.srt -map 0 -map 1 -c copy -c:s mov_text f12.mp4; f -c:v mjpeg f13.mov; f -c:v libx264 f14.mkv; f -c:v libvpx f15.webm; f -c:v mpeg4 f16.avi; exiftool -q -overwrite_original -Keys:GPSCoordinates="41.7151, 44.8271, 490" -UserData:GPSCoordinates="41.7151, 44.8271, 490" $X f1.mp4 f2.mp4 f6.mov 

cjxl b.png l1.jxl >/dev/null 2>&1; cjxl j1.jpg l2.jxl >/dev/null 2>&1; cjxl j1.jpg l3.jxl --compress_boxes=0 >/dev/null 2>&1
bad=0 n=0 unsure=
frames() { ffmpeg -v error -i "$1" -map 0:v? -map 0:a? -f md5 - 2>&1 | grep MD5; }
for f in *.*; do
    case $f in b.png|c.png|p.icc|s.srt|*_original) continue ;; esac
    is=$("$photo" write "$f" "new/$f"); n=$((n + 1)) o=new/$f same=
    if [ "$is" = unsure ]; then unsure="$unsure $f"; continue; fi
    case ${f##*.} in
    mp4|mov) [ -n "$(frames "$f")" ] && [ "$(frames "$f")" = "$(frames "$o")" ] && same=1 ;;
    jxl) djxl "$f" x.ppm >/dev/null 2>&1 && djxl "$o" y.ppm >/dev/null 2>&1 && cmp -s x.ppm y.ppm && same=1 ;;
    bmp) magick "$o" y.rgba && same=1; [ "$f" = m1.bmp ] || { magick "$f" x.rgba; cmp -s x.rgba y.rgba || same=; } ;; # m1 has something behind it, for which ImageMagick does not read it at all
    *) magick "$f" -coalesce x.rgba && magick "$o" -coalesce y.rgba && cmp -s x.rgba y.rgba && same=1 ;;
    esac
    left=$(exiftool -a -G1 -s -ee "$o" 2>/dev/null | grep -iE 'GPS|Tbilisi|Testcam|Ana$|41\.7|XMP|IPTC|Comment' | head -3); left+=$(grep -aoE 'Tbilisi|Testcam|41\.7151|GPSL' "$o" | head -1)
    [ -n "$same" ] || { bad=1; echo "FAILED  $f: the picture is another one"; }
    [ -z "$left" ] || { bad=1; echo "FAILED  $f: $left"; }
done
# Those of whose parts no list is certain: Motion JPEG, Matroska, WebM, AVI, MPEG-4 part 2, a film in fragments
[ "$(echo $unsure)" = "f13.mov f14.mkv f15.webm f16.avi f7.mp4 f9.mp4" ] || { bad=1; echo "FAILED  not checked:$unsure"; }
echo "$n files, seed $seed"; [ $bad = 0 ] && echo "ok      the same pictures, and nothing else in them"; exit $bad
