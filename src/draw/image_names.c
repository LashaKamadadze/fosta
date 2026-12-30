// Glyph names and what they mean, and the encodings of old fonts: facts from the
// Adobe Glyph List for New Fonts, the CFF specification and the PDF standard.
#include "draw/image_font.h"
#include <pthread.h>

static const char NAMES[] = // name and code point, in hexadecimal
    "space 20 exclam 21 quotedbl 22 numbersign 23 dollar 24 percent 25 ampersand 26 quotesingle 27 parenleft 28 parenleftBig 28 "
    "parenleftbig 28 parenright 29 parenrightBig 29 parenrightbig 29 asterisk 2A plus 2B comma 2C hyphen 2D period 2E slash 2F zero 30 "
    "one 31 two 32 three 33 four 34 five 35 six 36 seven 37 eight 38 nine 39 colon 3A semicolon 3B less 3C equal 3D greater 3E question 3F "
    "at 40 A 41 B 42 C 43 D 44 E 45 F 46 G 47 H 48 I 49 J 4A K 4B L 4C M 4D N 4E O 4F P 50 Q 51 R 52 S 53 T 54 U 55 V 56 W 57 X 58 Y 59 "
    "Z 5A bracketleft 5B bracketleftbig 5B backslash 5C bracketright 5D bracketrightbig 5D asciicircum 5E underscore 5F grave 60 a 61 b 62 "
    "c 63 d 64 e 65 f 66 g 67 h 68 i 69 j 6A k 6B l 6C m 6D n 6E o 6F p 70 q 71 r 72 s 73 t 74 u 75 v 76 w 77 x 78 y 79 z 7A braceleft 7B "
    "bar 7C braceright 7D asciitilde 7E nbspace A0 nonbreakingspace A0 exclamdown A1 cent A2 sterling A3 currency A4 yen A5 brokenbar A6 "
    "section A7 dieresis A8 copyright A9 ordfeminine AA guillemotleft AB logicalnot AC sfthyphen AD softhyphen AD registered AE macron AF "
    "overscore AF degree B0 plusminus B1 acute B4 mu B5 paragraph B6 middot B7 periodcentered B7 cedilla B8 ordmasculine BA "
    "guillemotright BB onequarter BC onehalf BD threequarters BE questiondown BF Agrave C0 Aacute C1 Acircumflex C2 Atilde C3 Adieresis C4 "
    "Aring C5 AE C6 Ccedilla C7 Egrave C8 Eacute C9 Ecircumflex CA Edieresis CB Igrave CC Iacute CD Icircumflex CE Idieresis CF Eth D0 "
    "Ntilde D1 Ograve D2 Oacute D3 Ocircumflex D4 Otilde D5 Odieresis D6 multiply D7 Oslash D8 Ugrave D9 Uacute DA Ucircumflex DB "
    "Udieresis DC Yacute DD Thorn DE germandbls DF agrave E0 aacute E1 acircumflex E2 atilde E3 adieresis E4 aring E5 ae E6 ccedilla E7 "
    "egrave E8 eacute E9 ecircumflex EA edieresis EB igrave EC iacute ED icircumflex EE idieresis EF eth F0 ntilde F1 ograve F2 oacute F3 "
    "ocircumflex F4 otilde F5 odieresis F6 divide F7 oslash F8 ugrave F9 uacute FA ucircumflex FB udieresis FC yacute FD thorn FE "
    "ydieresis FF Amacron 100 amacron 101 Abreve 102 abreve 103 Aogonek 104 aogonek 105 Cacute 106 cacute 107 Ccircumflex 108 "
    "ccircumflex 109 Cdotaccent 10A cdotaccent 10B Ccaron 10C ccaron 10D Dcaron 10E dcaron 10F Dcroat 110 Dslash 110 dcroat 111 "
    "dmacron 111 Emacron 112 emacron 113 Ebreve 114 ebreve 115 Edotaccent 116 edotaccent 117 Eogonek 118 eogonek 119 Ecaron 11A ecaron 11B "
    "Gcircumflex 11C gcircumflex 11D Gbreve 11E gbreve 11F Gdotaccent 120 gdotaccent 121 Hcircumflex 124 hcircumflex 125 Hbar 126 hbar 127 "
    "Itilde 128 itilde 129 Imacron 12A imacron 12B Ibreve 12C ibreve 12D Iogonek 12E iogonek 12F Idotaccent 130 dotlessi 131 IJ 132 ij 133 "
    "Jcircumflex 134 jcircumflex 135 kgreenlandic 138 Lacute 139 lacute 13A Lcaron 13D lcaron 13E Ldot 13F ldot 140 Lslash 141 lslash 142 "
    "Nacute 143 nacute 144 Ncommaaccent 145 ncommaaccent 146 Ncaron 147 ncaron 148 napostrophe 149 Eng 14A eng 14B Omacron 14C omacron 14D "
    "Obreve 14E obreve 14F Ohungarumlaut 150 ohungarumlaut 151 OE 152 oe 153 Racute 154 racute 155 Rcaron 158 rcaron 159 Sacute 15A "
    "sacute 15B Scircumflex 15C scircumflex 15D Scedilla 15E scedilla 15F Scaron 160 scaron 161 Tcommaaccent 162 tcommaaccent 163 "
    "Tcaron 164 tcaron 165 Tbar 166 tbar 167 Utilde 168 utilde 169 Umacron 16A umacron 16B Ubreve 16C ubreve 16D Uring 16E uring 16F "
    "Uhungarumlaut 170 uhungarumlaut 171 Uogonek 172 uogonek 173 Wcircumflex 174 wcircumflex 175 Ycircumflex 176 ycircumflex 177 "
    "Ydieresis 178 Zacute 179 zacute 17A Zdotaccent 17B zdotaccent 17C Zcaron 17D zcaron 17E longs 17F florin 192 Ohorn 1A0 ohorn 1A1 "
    "Uhorn 1AF uhorn 1B0 Gcaron 1E6 gcaron 1E7 Aringacute 1FA aringacute 1FB AEacute 1FC aeacute 1FD Oslashacute 1FE oslashacute 1FF "
    "circumflex 2C6 caron 2C7 breve 2D8 dotaccent 2D9 ring 2DA ogonek 2DB tilde 2DC hungarumlaut 2DD gravecomb 300 acutecomb 301 "
    "tildecomb 303 hookabovecomb 309 dotbelowcomb 323 commaaccent 326 negationslash 338 tonos 384 dieresistonos 385 Alphatonos 386 "
    "anoteleia 387 Epsilontonos 388 Etatonos 389 Iotatonos 38A Omicrontonos 38C Upsilontonos 38E Omegatonos 38F iotadieresistonos 390 "
    "Alpha 391 Beta 392 Gamma 393 Epsilon 395 Zeta 396 Eta 397 Theta 398 Iota 399 Kappa 39A Lambda 39B Mu 39C Nu 39D Xi 39E Omicron 39F "
    "Pi 3A0 Rho 3A1 Sigma 3A3 Tau 3A4 Upsilon 3A5 Phi 3A6 Chi 3A7 Psi 3A8 Iotadieresis 3AA Upsilondieresis 3AB alphatonos 3AC "
    "epsilontonos 3AD etatonos 3AE iotatonos 3AF upsilondieresistonos 3B0 alpha 3B1 beta 3B2 gamma 3B3 delta 3B4 epsilon 3B5 zeta 3B6 "
    "eta 3B7 theta 3B8 iota 3B9 kappa 3BA lambda 3BB nu 3BD xi 3BE omicron 3BF pi 3C0 rho 3C1 sigma1 3C2 sigma 3C3 tau 3C4 upsilon 3C5 "
    "phi 3C6 chi 3C7 psi 3C8 omega 3C9 iotadieresis 3CA upsilondieresis 3CB omicrontonos 3CC upsilontonos 3CD omegatonos 3CE theta1 3D1 "
    "Upsilon1 3D2 phi1 3D5 omega1 3D6 epsilon1 3F5 Wgrave 1E80 wgrave 1E81 Wacute 1E82 wacute 1E83 Wdieresis 1E84 wdieresis 1E85 "
    "Ygrave 1EF2 ygrave 1EF3 hyphentwo 2010 figuredash 2012 endash 2013 emdash 2014 dblverticalbar 2016 underscoredbl 2017 quoteleft 2018 "
    "quoteright 2019 quotesinglbase 201A quoteleftreversed 201B quotereversed 201B quotedblleft 201C quotedblright 201D quotedblbase 201E "
    "dagger 2020 daggerdbl 2021 bullet 2022 onedotenleader 2024 twodotenleader 2025 ellipsis 2026 perthousand 2030 perthousandzero 2030 "
    "minute 2032 second 2033 guilsinglleft 2039 guilsinglright 203A exclamdbl 203C tie 2040 fraction 2044 colonmonetary 20A1 franc 20A3 "
    "lira 20A4 peseta 20A7 won 20A9 sheqel 20AA dong 20AB Euro 20AC vector 20D7 Ifraktur 2111 lscript 2113 afii61352 2116 numero 2116 "
    "weierstrass 2118 Rfraktur 211C prescription 211E trademark 2122 Omega 2126 estimated 212E aleph 2135 onethird 2153 twothirds 2154 "
    "oneeighth 215B threeeighths 215C fiveeighths 215D seveneighths 215E arrowleft 2190 arrowup 2191 arrowright 2192 arrowdown 2193 "
    "arrowboth 2194 arrowupdn 2195 arrownortheast 2197 arrowsoutheast 2198 mapsto 21A6 arrowupdnbse 21A8 carriagereturn 21B5 "
    "arrowdblleft 21D0 arrowdblup 21D1 arrowdblright 21D2 arrowdbldown 21D3 arrowdblboth 21D4 universal 2200 partialdiff 2202 "
    "existential 2203 emptyset 2205 Delta 2206 gradient 2207 element 2208 notelement 2209 suchthat 220B product 220F productdisplay 220F "
    "producttext 220F coproduct 2210 summation 2211 summationdisplay 2211 summationtext 2211 minus 2212 minusplus 2213 asteriskmath 2217 "
    "bulletoperator 2219 radical 221A radicalBig 221A radicalbig 221A proportional 221D infinity 221E orthogonal 221F angle 2220 "
    "logicaland 2227 logicalor 2228 intersection 2229 union 222A integral 222B integraldisplay 222B integraltext 222B contourintegral 222E "
    "therefore 2234 similar 223C similarequal 2243 congruent 2245 approxequal 2248 notequal 2260 equivalence 2261 lessequal 2264 "
    "greaterequal 2265 precedes 227A follows 227B propersubset 2282 propersuperset 2283 notsubset 2284 reflexsubset 2286 "
    "reflexsuperset 2287 circleplus 2295 circlemultiply 2297 perpendicular 22A5 dotmath 22C5 star 22C6 house 2302 revlogicalnot 2310 "
    "integraltp 2320 integralbt 2321 angleleft 2329 angleright 232A visiblespace 2423 SF100000 2500 SF110000 2502 SF010000 250C "
    "SF030000 2510 SF020000 2514 SF040000 2518 SF080000 251C SF090000 2524 SF060000 252C SF070000 2534 SF050000 253C SF430000 2550 "
    "SF240000 2551 SF510000 2552 SF520000 2553 SF390000 2554 SF220000 2555 SF210000 2556 SF250000 2557 SF500000 2558 SF490000 2559 "
    "SF380000 255A SF280000 255B SF270000 255C SF260000 255D SF360000 255E SF370000 255F SF420000 2560 SF190000 2561 SF200000 2562 "
    "SF230000 2563 SF470000 2564 SF480000 2565 SF410000 2566 SF450000 2567 SF460000 2568 SF400000 2569 SF540000 256A SF530000 256B "
    "SF440000 256C upblock 2580 dnblock 2584 block 2588 lfblock 258C rtblock 2590 ltshade 2591 shade 2592 dkshade 2593 blacksquare 25A0 "
    "filledbox 25A0 squaresolid 25A0 H22073 25A1 square 25A1 H18543 25AA H18551 25AB filledrect 25AC triagup 25B2 triangleright 25B7 "
    "triagrt 25BA triagdn 25BC triangleleft 25C1 triaglf 25C4 lozenge 25CA circle 25CB bullseye 25CE H18533 25CF invbullet 25D8 "
    "invcircle 25D9 openbullet 25E6 circlecopyrt 25EF smileface 263A invsmileface 263B sun 263C female 2640 male 2642 spade 2660 club 2663 "
    "heart 2665 diamond 2666 musicalnote 266A musicalnotedbl 266B check 2713 checkmark 2713 angbracketleft 27E8 langle 27E8 "
    "angbracketright 27E9 rangle 27E9 dotlessj F6BE rupiah F6DD ff FB00 fi FB01 fl FB02 ffi FB03 ffl FB04";
static const char CFF_STRINGS[] = // the names every CFF font knows, in order
    ".notdef space exclam quotedbl numbersign dollar percent ampersand quoteright parenleft parenright asterisk plus comma hyphen period "
    "slash zero one two three four five six seven eight nine colon semicolon less equal greater question at A B C D E F G H I J K L M N O "
    "P Q R S T U V W X Y Z bracketleft backslash bracketright asciicircum underscore quoteleft a b c d e f g h i j k l m n o p q r s t u v "
    "w x y z braceleft bar braceright asciitilde exclamdown cent sterling fraction yen florin section currency quotesingle quotedblleft "
    "guillemotleft guilsinglleft guilsinglright fi fl endash dagger daggerdbl periodcentered paragraph bullet quotesinglbase quotedblbase "
    "quotedblright guillemotright ellipsis perthousand questiondown grave acute circumflex tilde macron breve dotaccent dieresis ring "
    "cedilla hungarumlaut ogonek caron emdash AE ordfeminine Lslash Oslash OE ordmasculine ae dotlessi lslash oslash oe germandbls "
    "onesuperior logicalnot mu trademark Eth onehalf plusminus Thorn onequarter divide brokenbar degree thorn threequarters twosuperior "
    "registered minus eth multiply threesuperior copyright Aacute Acircumflex Adieresis Agrave Aring Atilde Ccedilla Eacute Ecircumflex "
    "Edieresis Egrave Iacute Icircumflex Idieresis Igrave Ntilde Oacute Ocircumflex Odieresis Ograve Otilde Scaron Uacute Ucircumflex "
    "Udieresis Ugrave Yacute Ydieresis Zcaron aacute acircumflex adieresis agrave aring atilde ccedilla eacute ecircumflex edieresis "
    "egrave iacute icircumflex idieresis igrave ntilde oacute ocircumflex odieresis ograve otilde scaron uacute ucircumflex udieresis "
    "ugrave yacute ydieresis zcaron exclamsmall Hungarumlautsmall dollaroldstyle dollarsuperior ampersandsmall Acutesmall "
    "parenleftsuperior parenrightsuperior twodotenleader onedotenleader zerooldstyle oneoldstyle twooldstyle threeoldstyle fouroldstyle "
    "fiveoldstyle sixoldstyle sevenoldstyle eightoldstyle nineoldstyle commasuperior threequartersemdash periodsuperior questionsmall "
    "asuperior bsuperior centsuperior dsuperior esuperior isuperior lsuperior msuperior nsuperior osuperior rsuperior ssuperior tsuperior "
    "ff ffi ffl parenleftinferior parenrightinferior Circumflexsmall hyphensuperior Gravesmall Asmall Bsmall Csmall Dsmall Esmall Fsmall "
    "Gsmall Hsmall Ismall Jsmall Ksmall Lsmall Msmall Nsmall Osmall Psmall Qsmall Rsmall Ssmall Tsmall Usmall Vsmall Wsmall Xsmall Ysmall "
    "Zsmall colonmonetary onefitted rupiah Tildesmall exclamdownsmall centoldstyle Lslashsmall Scaronsmall Zcaronsmall Dieresissmall "
    "Brevesmall Caronsmall Dotaccentsmall Macronsmall figuredash hypheninferior Ogoneksmall Ringsmall Cedillasmall questiondownsmall "
    "oneeighth threeeighths fiveeighths seveneighths onethird twothirds zerosuperior foursuperior fivesuperior sixsuperior sevensuperior "
    "eightsuperior ninesuperior zeroinferior oneinferior twoinferior threeinferior fourinferior fiveinferior sixinferior seveninferior "
    "eightinferior nineinferior centinferior dollarinferior periodinferior commainferior Agravesmall Aacutesmall Acircumflexsmall "
    "Atildesmall Adieresissmall Aringsmall AEsmall Ccedillasmall Egravesmall Eacutesmall Ecircumflexsmall Edieresissmall Igravesmall "
    "Iacutesmall Icircumflexsmall Idieresissmall Ethsmall Ntildesmall Ogravesmall Oacutesmall Ocircumflexsmall Otildesmall Odieresissmall "
    "OEsmall Oslashsmall Ugravesmall Uacutesmall Ucircumflexsmall Udieresissmall Yacutesmall Thornsmall Ydieresissmall 001.000 001.001 "
    "001.002 001.003 Black Bold Book Light Medium Regular Roman Semibold";
static const char STANDARD[] = // Adobe's standard encoding, from 32 on; - is empty
    "space exclam quotedbl numbersign dollar percent ampersand quoteright parenleft parenright asterisk plus comma hyphen period slash "
    "zero one two three four five six seven eight nine colon semicolon less equal greater question at A B C D E F G H I J K L M N O P Q R "
    "S T U V W X Y Z bracketleft backslash bracketright asciicircum underscore quoteleft a b c d e f g h i j k l m n o p q r s t u v w x y "
    "z braceleft bar braceright asciitilde - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - exclamdown cent sterling "
    "fraction yen florin section currency quotesingle quotedblleft guillemotleft guilsinglleft guilsinglright fi fl - endash dagger "
    "daggerdbl periodcentered - paragraph bullet quotesinglbase quotedblbase quotedblright guillemotright ellipsis perthousand - "
    "questiondown - grave acute circumflex tilde macron breve dotaccent dieresis - ring cedilla - hungarumlaut ogonek caron emdash - - - - "
    "- - - - - - - - - - - - AE - ordfeminine - - - - Lslash Oslash OE ordmasculine - - - - - ae - - - dotlessi - - lslash oslash oe "
    "germandbls";
static const u16 CP1252[32] = { // 128 to 159, the rest is Latin 1
    0x20AC,0x2022,0x201A,0x192,0x201E,0x2026,0x2020,0x2021,0x2C6,0x2030,0x160,0x2039,0x152,0x2022,0x17D,0x2022,0x2022,0x2018,0x2019,
    0x201C,0x201D,0x2022,0x2013,0x2014,0x2DC,0x2122,0x161,0x203A,0x153,0x2022,0x17E,0x178
};
static const u16 MAC_ROMAN[128] = {
    0xC4,0xC5,0xC7,0xC9,0xD1,0xD6,0xDC,0xE1,0xE0,0xE2,0xE4,0xE3,0xE5,0xE7,0xE9,0xE8,0xEA,0xEB,0xED,0xEC,0xEE,0xEF,0xF1,0xF3,0xF2,0xF4,
    0xF6,0xF5,0xFA,0xF9,0xFB,0xFC,0x2020,0xB0,0xA2,0xA3,0xA7,0x2022,0xB6,0xDF,0xAE,0xA9,0x2122,0xB4,0xA8,0x2260,0xC6,0xD8,0x221E,0xB1,
    0x2264,0x2265,0xA5,0xB5,0x2202,0x2211,0x220F,0x3C0,0x222B,0xAA,0xBA,0x3A9,0xE6,0xF8,0xBF,0xA1,0xAC,0x221A,0x192,0x2248,0x2206,0xAB,
    0xBB,0x2026,0xA0,0xC0,0xC3,0xD5,0x152,0x153,0x2013,0x2014,0x201C,0x201D,0x2018,0x2019,0xF7,0x25CA,0xFF,0x178,0x2044,0x20AC,0x2039,
    0x203A,0xFB01,0xFB02,0x2021,0xB7,0x201A,0x201E,0x2030,0xC2,0xCA,0xC1,0xCB,0xC8,0xCD,0xCE,0xCF,0xCC,0xD3,0xD4,0xF8FF,0xD2,0xDA,0xDB,
    0xD9,0x131,0x2C6,0x2DC,0xAF,0x2D8,0x2D9,0x2DA,0xB8,0x2DD,0x2DB,0x2C7
};
static const u16 SYMBOL[224] = { // from 32 on
    0x20,0x21,0x2200,0x23,0x2203,0x25,0x26,0x220B,0x28,0x29,0x2217,0x2B,0x2C,0x2212,0x2E,0x2F,0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,
    0x38,0x39,0x3A,0x3B,0x3C,0x3D,0x3E,0x3F,0x2245,0x391,0x392,0x3A7,0x2206,0x395,0x3A6,0x393,0x397,0x399,0x3D1,0x39A,0x39B,0x39C,0x39D,
    0x39F,0x3A0,0x398,0x3A1,0x3A3,0x3A4,0x3A5,0x3C2,0x2126,0x39E,0x3A8,0x396,0x5B,0x2234,0x5D,0x22A5,0x5F,0x203E,0x3B1,0x3B2,0x3C7,0x3B4,
    0x3B5,0x3C6,0x3B3,0x3B7,0x3B9,0x3D5,0x3BA,0x3BB,0xB5,0x3BD,0x3BF,0x3C0,0x3B8,0x3C1,0x3C3,0x3C4,0x3C5,0x3D6,0x3C9,0x3BE,0x3C8,0x3B6,
    0x7B,0x7C,0x7D,0x223C,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x20AC,0x3D2,0x2032,0x2264,0x2044,0x221E,
    0x192,0x2663,0x2666,0x2665,0x2660,0x2194,0x2190,0x2191,0x2192,0x2193,0xB0,0xB1,0x2033,0x2265,0xD7,0x221D,0x2202,0x2022,0xF7,0x2260,
    0x2261,0x2248,0x2026,0x23D0,0x23AF,0x21B5,0x2135,0x2111,0x211C,0x2118,0x2297,0x2295,0x2205,0x2229,0x222A,0x2283,0x2287,0x2284,0x2282,
    0x2286,0x2208,0x2209,0x2220,0x2207,0xAE,0xA9,0x2122,0x220F,0x221A,0x22C5,0xAC,0x2227,0x2228,0x21D4,0x21D0,0x21D1,0x21D2,0x21D3,0x25CA,
    0x2329,0xAE,0xA9,0x2122,0x2211,0x239B,0x239C,0x239D,0x23A1,0x23A2,0x23A3,0x23A7,0x23A8,0x23A9,0x23AA,0,0x232A,0x222B,0x2320,0x23AE,
    0x2321,0x239E,0x239F,0x23A0,0x23A4,0x23A5,0x23A6,0x23AB,0x23AC,0x23AD,0
};

typedef struct { const char *s; u16 len; u16 cp; } Name;
static Name *by_name, *by_cp;
static int name_count;
static struct { const char *s; int len; } cff_strings[391], standard[256];

static int cmp_name(const void *a, const void *b) {
    const Name *x = a, *y = b;
    int c = memcmp(x->s, y->s, MIN(x->len, y->len));
    return c ? c : x->len - y->len;
}
static int cmp_cp(const void *a, const void *b) {
    const Name *x = a, *y = b;
    return x->cp != y->cp ? x->cp - y->cp : x->s < y->s ? -1 : 1;
}
static const char *word(const char **s, int *len) {
    const char *w = *s, *e = strchrnul(w, ' ');
    *len = (int)(e - w);
    *s = *e ? e + 1 : e;
    return w;
}
static void names_init(void) {
    int n = 0, len;
    for (const char *s = NAMES; *s; s++) n += *s == ' ';
    by_name = xcalloc((size_t)n / 2 + 1, sizeof *by_name);
    by_cp = xcalloc((size_t)n / 2 + 1, sizeof *by_cp);
    for (const char *s = NAMES; *s;) {
        Name *x = &by_name[name_count++];
        x->s = word(&s, &len);
        x->len = (u16)len;
        x->cp = (u16)strtoul(s, NULL, 16);
        word(&s, &len);
    }
    memcpy(by_cp, by_name, (size_t)name_count * sizeof *by_cp);
    qsort(by_name, (size_t)name_count, sizeof *by_name, cmp_name);
    qsort(by_cp, (size_t)name_count, sizeof *by_cp, cmp_cp);
    const char *s = CFF_STRINGS;
    for (int i = 0; i < 391; i++) cff_strings[i].s = word(&s, &cff_strings[i].len);
    s = STANDARD;
    for (int i = 32; *s; i++) {
        standard[i].s = word(&s, &standard[i].len);
        if (standard[i].s[0] == '-') standard[i].len = 0;
    }
}
static void names_ready(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, names_init);
}
static bool hex(const char *s, int n, u32 *out) {
    u32 v = 0;
    for (int i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'))) return false;
        v = v << 4 | (u32)(c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
    }
    *out = v;
    return true;
}
u32 glyph_name_cp(const char *s, int n) {
    names_ready();
    for (int i = 1; i < n; i++) if (s[i] == '.' || s[i] == '_') { n = i; break; } // a.alt, f_f
    Name key = {s, (u16)MIN(n, 65535), 0}, *f = bsearch(&key, by_name, (size_t)name_count, sizeof key, cmp_name);
    if (f) return f->cp;
    u32 v;
    if (n >= 7 && !memcmp(s, "uni", 3) && hex(s + 3, 4, &v)) return v;
    if (n >= 5 && n <= 7 && s[0] == 'u' && hex(s + 1, n - 1, &v)) return v <= 0x10FFFF ? v : 0;
    return 0;
}
const char *glyph_cp_name(u32 cp, int *n) {
    names_ready();
    int lo = 0, hi = name_count;
    while (lo < hi) { int mid = (lo + hi) / 2; if (by_cp[mid].cp < cp) lo = mid + 1; else hi = mid; }
    if (lo >= name_count || by_cp[lo].cp != cp) return NULL;
    *n = by_cp[lo].len;
    return by_cp[lo].s;
}
const char *cff_string(int sid, int *n) {
    names_ready();
    if (sid < 0 || sid >= 391) return NULL;
    *n = cff_strings[sid].len;
    return cff_strings[sid].s;
}
const char *standard_name(int code, int *n) {
    names_ready();
    if (code < 0 || code > 255 || !standard[code].len) return NULL;
    *n = standard[code].len;
    return standard[code].s;
}
static u32 dingbat(int c) {
    static const u16 odd[] = {0x25, 0x260E, 0x2A, 0x261B, 0x2B, 0x261E, 0x48, 0x2605, 0x6C, 0x25CF, 0x6E, 0x25A0, 0x73, 0x25B2, 0x74, 0x25BC,
        0x75, 0x25C6, 0x77, 0x25D7, 0xA8, 0x2663, 0xA9, 0x2666, 0xAA, 0x2665, 0xAB, 0x2660, 0xD5, 0x2192, 0xD6, 0x2194, 0xD7, 0x2195, 0xF0, 0};
    for (int i = 0; i < COUNT(odd); i += 2) if (odd[i] == c) return odd[i + 1];
    if (c <= 0x20) return c == 0x20 ? 0x20 : 0;
    if (c < 0x7F) return 0x26E0 + (u32)c;
    if (c < 0xA1 || c > 0xFE) return 0;
    return c < 0xA8 ? 0x26C0 + (u32)c : c < 0xB6 ? 0x23B4 + (u32)c : 0x26C0 + (u32)c;
}
u32 encoding_cp(Encoding e, int c) {
    if (c < 0 || c > 255) return 0;
    int n;
    const char *s;
    switch (e) {
    case ENC_STANDARD: s = standard_name(c, &n); return s ? glyph_name_cp(s, n) : 0;
    case ENC_WIN: return c >= 128 && c < 160 ? CP1252[c - 128] : c == 0xAD ? '-' : (u32)c;
    case ENC_MAC: return c >= 128 ? MAC_ROMAN[c - 128] : (u32)c;
    case ENC_SYMBOL: return c >= 32 ? SYMBOL[c - 32] : 0;
    case ENC_DINGBATS: return dingbat(c);
    }
    return 0;
}
