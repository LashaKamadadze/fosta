// Key names to characters, dead keys and the Compose key
#include "wl/keymap.h"
#include "wl/wl.h"

// ── Letters with marks ──────────────────────────────────────────
// Each pair: the letter, then the letter with the mark
static const struct { u16 mark; const char *names, *pairs; } marks[] = {
    {0x300, "grave", "aàeèiìvǜеѐиѝoòuùnǹwẁyỳâầêềôồăằơờưừüǜēḕōṑαὰεὲηὴιὶοὸυὺωὼἀἂἐἒἠἢἰἲὀὂὐὒὠὢἁἃἑἓἡἣἱἳὁὃὑὓὡὣϊῒϋῢ"},
    {0x301, "acute", "aáeéiívǘoóuúyýcćgǵkḱlĺmḿnńpṕrŕsśwẃzźâấêếôốăắơớưứüǘïḯõṍũṹøǿæǽåǻçḉēḗōṓгѓкќαάεέηήιίοόυύωώϊΐϋΰἀἄἐἔἠἤἰἴὀὄὐὔὠὤἁἅἑἕἡἥἱἵὁὅὑὕὡὥ"},
    {0x302, "circumflex", "0⁰1¹2²3³4⁴5⁵6⁶7⁷8⁸9⁹+⁺-⁻=⁼(⁽)⁾aâcĉeêgĝhĥiîjĵoôsŝuûwŵyŷzẑ"},
    {0x303, "tilde", "aãeẽiĩnñoõuũvṽyỹâẫêễôỗăẵơỡưữ"},
    {0x304, "macron", "aāeēgḡiīvǖoōuūyȳæǣäǟöȫüǖȧǡȯȱõȭǫǭиӣуӯαᾱιῑυῡ"},
    {0x306, "breve", "aăeĕgğiĭoŏuŭạặȩḝаӑеӗжӂийуўαᾰιῐυῠ"},
    {0x307, "abovedot", "aȧbḃcċdḋeėfḟgġhḣmṁnṅoȯpṗrṙsṡtṫwẇxẋyẏzżśṥšṧ"},
    {0x308, "diaeresis", "aäeëhḧiïoötẗuüwẅxẍyÿūṻõṏаӓеёжӝзӟиӥіїоӧуӱчӵыӹэӭιϊυϋίΐύΰ"},
    {0x309, "hook", "aảeẻiỉoỏuủyỷâẩêểôổăẳơởưử"},
    {0x30A, "abovering", "aåuůwẘyẙ"},
    {0x30B, "doubleacute", "oőuűуӳ"},
    {0x30C, "caron", "aǎcčdďeěgǧhȟiǐjǰkǩlľnňoǒrřsštťuǔzžüǚvǚʒǯ"},
    {0x30F, "doublegrave", "aȁeȅiȉoȍrȑuȕѵѷ"},
    {0x311, "invertedbreve", "aȃeȇiȋoȏrȓuȗ"},
    {0x313, "psili", "αἀεἐηἠιἰοὀρῤυὐωὠ"},
    {0x314, "dasia", "αἁεἑηἡιἱοὁρῥυὑωὡ"},
    {0x31B, "horn", "oơuưóớòờỏởõỡọợúứùừủửũữụự"},
    {0x323, "belowdot", "aạbḅdḍeẹhḥiịkḳlḷmṃnṇoọrṛsṣtṭuụvṿwẉyỵzẓơợưựâậêệôộăặ"},
    {0x324, "belowdiaeresis", "uṳ"},
    {0x325, "belowring", "aḁ"},
    {0x326, "belowcomma", "sștț"},
    {0x327, "cedilla", "cçdḑeȩgģhḩkķlļnņrŗsştţ"},
    {0x328, "ogonek", "aąeęiįoǫuųōǭ"},
    {0x32D, "belowcircumflex", "dḓeḙlḽnṋtṱuṷ"},
    {0x32E, "belowbreve", "hḫ"},
    {0x330, "belowtilde", "eḛiḭuṵ"},
    {0x331, "belowmacron", "bḇdḏkḵlḻnṉrṟtṯzẕ"},
    {0x338, "stroke", "aⱥbƀcȼdđeɇgǥhħiɨjɉlłoøpᵽrɍtŧuʉyɏzƶ"},
    {0x342, "perispomeni", "αᾶηῆιῖυῦωῶἀἆἠἦἰἶὐὖὠὦἁἇἡἧἱἷὑὗὡὧϊῗϋῧ"},
    {0x345, "iota", "αᾳηῃωῳὰᾲάᾴὴῂήῄὼῲώῴᾶᾷῆῇῶῷἀᾀἁᾁἠᾐἡᾑὠᾠὡᾡ"},
    {0x3099, "voiced_sound", "かがきぎくぐけげこごさざしじすずせぜそぞただちぢつづてでとどはばひびふぶへべほぼウヴカガキギクグケゲコゴサザシジスズセゼソゾタダチヂツヅテデトドハバヒビフブヘベホボ"},
    {0x309A, "semivoiced_sound", "はぱひぴふぷへぺほぽハパヒピフプヘペホポ"},
};

u32 cp_upper(u32 c) {
    if (c < 0x80) return c >= 'a' && c <= 'z' ? c - 32 : c;
    if (c == 0xB5) return 0x39C;
    if (c == 0xDF) return 0x1E9E;
    if (c == 0xFF) return 0x178;
    if (c == 0x131) return 'I';
    if (c == 0x17F) return 'S';
    if (c >= 0x3AC && c <= 0x3CE) {
        if (c == 0x3AC) return 0x386;
        if (c <= 0x3AF) return c - 37;
        if (c == 0x3C2) return 0x3A3;
        if (c == 0x3CC) return 0x38C;
        if (c >= 0x3CD) return c - 63;
        return c == 0x3B0 ? c : c - 32;
    }
    static const u16 odd[][2] = {{0x180, 0x243}, {0x1C6, 0x1C4}, {0x1DD, 0x18E}, {0x23C, 0x23B}, {0x253, 0x181}, {0x254, 0x186}, {0x256, 0x189},
        {0x257, 0x18A}, {0x259, 0x18F}, {0x25B, 0x190}, {0x260, 0x193}, {0x263, 0x194}, {0x268, 0x197}, {0x269, 0x196}, {0x26F, 0x19C},
        {0x272, 0x19D}, {0x275, 0x19F}, {0x283, 0x1A9}, {0x288, 0x1AE}, {0x289, 0x244}, {0x28A, 0x1B1}, {0x28B, 0x1B2}, {0x292, 0x1B7},
        {0x2C65, 0x23A}, {0x1D7D, 0x2C63}, {0x199, 0x198}, {0x1A1, 0x1A0}, {0x1B0, 0x1AF}, {0x1B6, 0x1B5}, {0x4CF, 0x4C0}, {0x3F0, 0x39A}, {0x3D0, 0x392}, {0x3FB, 0x3FA}, {0x3F8, 0x3F7}, {0x3F3, 0x37F}, {0x3D6, 0x3A0}, {0x37B, 0x3FD}, {0x37C, 0x3FE}, {0x37D, 0x3FF},
        {0x3F2, 0x3F9}, {0x3F5, 0x395}, {0x3D1, 0x398}, {0x3D5, 0x3A6}, {0x3D7, 0x3CF}, {0x3F1, 0x3A1}, {0x1F5, 0x1F4}, {0x188, 0x187}, {0x18C, 0x18B}, {0x192, 0x191},
        {0x1A8, 0x1A7}, {0x1AD, 0x1AC}, {0x1B4, 0x1B3}, {0x1B9, 0x1B8}, {0x1BD, 0x1BC}, {0x1BF, 0x1F7}, {0x1C9, 0x1C7}, {0x1CC, 0x1CA}, {0x1F3, 0x1F1}};
    for (int i = 0; i < COUNT(odd); i++) if (odd[i][0] == c) return odd[i][1];
    if (c >= 0x561 && c <= 0x586) return c - 48;
    if (c >= 0x10D0 && c <= 0x10FF && c != 0x10FB && c != 0x10FC) return c - 0x10D0 + 0x1C90;
    if (c >= 0x1F00 && c <= 0x1FFF) { // Greek with several marks
        if (c < 0x1F70 && !(c & 8) && !((c & 0xF0) == 0x50 && !(c & 1)) && !(((c & 0xF0) == 0x10 || (c & 0xF0) == 0x40) && (c & 7) > 5)) return c + 8;
        if ((c >= 0x1F80 && c <= 0x1FAF && !(c & 8)) || c == 0x1FB3 || c == 0x1FC3 || c == 0x1FF3) return c == (c & ~0xFu) + 3 && c >= 0x1FB0 ? c + 9 : c + 8;
        if (c == 0x1FB0 || c == 0x1FB1 || c == 0x1FD0 || c == 0x1FD1 || c == 0x1FE0 || c == 0x1FE1) return c + 8;
        if (c == 0x1FE5) return 0x1FEC;
        if (c == 0x1F70 || c == 0x1F71) return c + 74;
        if (c >= 0x1F72 && c <= 0x1F75) return c + 86;
        if (c == 0x1F76 || c == 0x1F77) return c + 100;
        if (c == 0x1F78 || c == 0x1F79) return c + 128;
        if (c == 0x1F7A || c == 0x1F7B) return c + 112;
        if (c == 0x1F7C || c == 0x1F7D) return c + 126;
        return c;
    }
    if (c >= 0x2170 && c <= 0x217F) return c - 16;
    if (c >= 0x24D0 && c <= 0x24E9) return c - 26;
    if ((c >= 0xE0 && c <= 0xFE && c != 0xF7) || (c >= 0x430 && c <= 0x44F)) return c - 32;
    if (c >= 0x450 && c <= 0x45F) return c - 80;
    bool even_upper = (c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177) || (c >= 0x1DE && c <= 0x1EF) || (c >= 0x1F8 && c <= 0x21F) ||
        (c >= 0x222 && c <= 0x233) || (c >= 0x182 && c <= 0x185) || (c >= 0x1A2 && c <= 0x1A5) || (c >= 0x3D8 && c <= 0x3EF) ||
        (c >= 0x246 && c <= 0x24F) || (c >= 0x460 && c <= 0x481) || (c >= 0x48A && c <= 0x4BF) ||
        (c >= 0x4D0 && c <= 0x52F) || (c >= 0x1E00 && c <= 0x1E95) || (c >= 0x1EA0 && c <= 0x1EFF);
    if (even_upper && c != 0x138 && c != 0x149) return c & 1 ? c - 1 : c;
    bool odd_upper = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E) || (c >= 0x1CD && c <= 0x1DC) || (c >= 0x4C1 && c <= 0x4CE);
    if (odd_upper) return c & 1 ? c : c - 1;
    return c;
}

static u32 in_pairs(const char *s, u32 base) {
    const char *end = s + strlen(s);
    while (s < end) {
        u32 from = utf8_next(&s, end), to = utf8_next(&s, end);
        if (from == base) return to;
    }
    return 0;
}
static u32 add_mark(u32 base, u32 mark) {
    for (int i = 0; i < COUNT(marks); i++) {
        if (marks[i].mark != mark) continue;
        u32 c = in_pairs(marks[i].pairs, base);
        if (c || base == 'i') return c;
        if (base == 'I' && mark == 0x307) return 0x130;
        // Capitals follow from the small letters
        const char *s = marks[i].pairs, *end = s + strlen(s);
        while (s < end) {
            u32 from = utf8_next(&s, end), to = utf8_next(&s, end), up = cp_upper(to);
            if (from != base && cp_upper(from) == base && up != to) return up;
        }
        return 0;
    }
    return 0;
}
u32 compose_pair(u32 base, u32 mark) {
    if (mark == 0x303 && base >= 0x370 && base < 0x2000) mark = 0x342; // Greek layouts have the tilde for the perispomeni
    u32 c = add_mark(base, mark);
    if (c || base < 0x80) return c;
    // The letter may have a mark already that has to come second: á and ^ make ấ
    for (int i = 0; i < COUNT(marks); i++) {
        const char *s = marks[i].pairs, *end = s + strlen(s);
        while (s < end) {
            u32 from = utf8_next(&s, end), to = utf8_next(&s, end);
            u32 plain = to == base ? from : cp_upper(to) == base ? cp_upper(from) : 0;
            u32 first = plain ? add_mark(plain, mark) : 0, both = first ? add_mark(first, marks[i].mark) : 0;
            if (both) return both;
        }
    }
    return 0;
}

// ── Names ───────────────────────────────────────────────────────
// Characters in a row, named in a row; "-" has no name of its own
static const struct { u32 first; const char *names; } runs[] = {
    {0x20, "space exclam quotedbl numbersign dollar percent ampersand apostrophe parenleft parenright asterisk plus comma minus period slash"},
    {0x3A, "colon semicolon less equal greater question at"},
    {0x5B, "bracketleft backslash bracketright asciicircum underscore grave"},
    {0x7B, "braceleft bar braceright asciitilde"},
    {0xA0, "nobreakspace exclamdown cent sterling currency yen brokenbar section diaeresis copyright ordfeminine guillemotleft notsign hyphen "
           "registered macron degree plusminus twosuperior threesuperior acute mu paragraph periodcentered cedilla onesuperior masculine "
           "guillemotright onequarter onehalf threequarters questiondown"},
    {0x2002, "enspace emspace em3space em4space - digitspace punctspace thinspace hairspace"},
    {0x2017, "hebrew_doublelowline leftsinglequotemark rightsinglequotemark singlelowquotemark - leftdoublequotemark rightdoublequotemark "
             "doublelowquotemark - dagger doubledagger enfilledcircbullet - - doubbaselinedot ellipsis"},
    {0x2012, "figdash endash emdash Greek_horizbar"},
    {0x2153, "onethird twothirds onefifth twofifths threefifths fourfifths onesixth fivesixths oneeighth threeeighths fiveeighths seveneighths"},
    {0x2190, "leftarrow uparrow rightarrow downarrow"},
    {0x2070, "zerosuperior - - - foursuperior fivesuperior sixsuperior sevensuperior eightsuperior ninesuperior"},
    {0x2080, "zerosubscript onesubscript twosubscript threesubscript foursubscript fivesubscript sixsubscript sevensubscript eightsubscript ninesubscript"},
    {0x3001, "kana_comma kana_fullstop"},
    {0x300C, "kana_openingbracket kana_closingbracket"},
    {0x309B, "voicedsound semivoicedsound"},
    {0x30A1, "kana_a kana_A kana_i kana_I kana_u kana_U kana_e kana_E kana_o kana_O kana_KA - kana_KI - kana_KU - kana_KE - kana_KO - kana_SA - "
             "kana_SHI - kana_SU - kana_SE - kana_SO - kana_TA - kana_CHI - kana_tsu kana_TSU - kana_TE - kana_TO - kana_NA kana_NI kana_NU "
             "kana_NE kana_NO kana_HA - - kana_HI - - kana_FU - - kana_HE - - kana_HO - - kana_MA kana_MI kana_MU kana_ME kana_MO kana_ya "
             "kana_YA kana_yu kana_YU kana_yo kana_YO kana_RA kana_RI kana_RU kana_RE kana_RO - kana_WA - - kana_WO kana_N"},
    {0x30FB, "kana_conjunctive prolongedsound"},
};
// The same with a common prefix, which is left out
static const struct { const char *prefix; u32 first; const char *names; } scripts[] = {
    {"Georgian_", 0x10D0, "an ban gan don en vin zen tan in kan las man nar on par zhar rae san tar un phar khar ghan qar shin chin can jil cil "
                          "char xan jhan hae he hie we har hoe fi"},
    {"Cyrillic_", 0x430, "a be ve ghe de ie zhe ze i shorti ka el em en o pe er es te u ef ha tse che sha shcha hardsign yeru softsign e yu ya - io "
                         "- - - - - - je lje nje - - - - dzhe"},
    {"Serbian_", 0x452, "dje - - - - - je lje nje tshe - - - dze"},
    {"Macedonia_", 0x453, "gje - dse - - - - - - kje"},
    {"Ukrainian_", 0x454, "ie - i yi"},
    {"Ukranian_", 0x454, "je - i yi"},
    {"Byelorussian_", 0x45E, "shortu"},
    {"Ukrainian_", 0x491, "ghe_with_upturn"},
    {"Cyrillic_", 0x493, "ghe_bar - - - zhe_descender - - - ka_descender - ka_vertstroke - - - - - en_descender - - - - - - - - - - - u_straight - "
                         "u_straight_bar - ha_descender - - - che_descender - che_vertstroke - shha"},
    {"Cyrillic_", 0x4D9, "schwa - - - - - - - - - i_macron - - - - - o_bar - - - - - u_macron"},
    {"Greek_", 0x3AC, "alphaaccent epsilonaccent etaaccent iotaaccent upsilonaccentdieresis alpha beta gamma delta epsilon zeta eta theta iota "
                      "kappa lamda mu nu xi omicron pi rho finalsmallsigma sigma tau upsilon phi chi psi omega iotadieresis upsilondieresis "
                      "omicronaccent upsilonaccent omegaaccent"},
    {"Greek_", 0x385, "accentdieresis"},
    {"Greek_", 0x390, "iotaaccentdieresis"},
    {"hebrew_", 0x5D0, "aleph bet gimel dalet he waw zain chet tet yod finalkaph kaph lamed finalmem mem finalnun nun samech ayin finalpe pe "
                       "finalzade zade qoph resh shin taw"},
    {"Arabic_", 0x621, "hamza maddaonalef hamzaonalef hamzaonwaw hamzaunderalef hamzaonyeh alef beh tehmarbuta teh theh jeem hah khah dal thal ra "
                       "zain seen sheen sad dad tah zah ain ghain - - - - - tatweel feh qaf kaf lam meem noon ha waw alefmaksura yeh fathatan "
                       "dammatan kasratan fatha damma kasra shadda sukun madda_above hamza_above hamza_below"},
    {"Arabic_", 0x647, "heh"},
    {"Arabic_", 0x660, "0 1 2 3 4 5 6 7 8 9 percent"},
    {"Farsi_", 0x6F0, "0 1 2 3 4 5 6 7 8 9"},
    {"Thai_", 0xE01, "kokai khokhai khokhuat khokhwai khokhon khorakhang ngongu chochan choching chochang soso chochoe yoying dochada topatak thothan "
                     "thonangmontho thophuthao nonen dodek totao thothung thothahan thothong nonu bobaimai popla phophung fofa phophan fofan "
                     "phosamphao moma yoyak rorua ru loling lu wowaen sosala sorusi sosua hohip lochula oang honokhuk paiyannoi saraa maihanakat "
                     "saraaa saraam sarai saraii saraue sarauee sarau sarauu phinthu - - - - baht sarae saraae sarao saraaimaimuan "
                     "saraaimaimalai lakkhangyao maiyamok maitaikhu maiek maitho maitri maichattawa thanthakhat nikhahit - - leksun leknung "
                     "leksong leksam leksi lekha lekhok lekchet lekpaet lekkao"},
    {"Armenian_", 0x561, "ayb ben gim da yech za e at to zhe ini lyun khe tsa ken ho dza ghat tche men hi nu sha vo cha pe je ra se vev tyun re tso vyun "
                         "pyur ke o fe ligature_ew - full_stop yentamna"},
    {"Armenian_", 0x55A, "apostrophe shesht amanak but paruyk"},
    {"Armenian_", 0x55B, "accent exclam separation_mark question"},
    {"Sinh_", 0xD82, "ng h2 - a aa ae aee i ii u uu ri rii lu luu e ee ai o oo au - - - ka kha ga gha ng2 nga ca cha ja jha nya jnya nja tta ttha dda "
                     "ddha nna ndda tha thha dha dhha na - ndha pa pha ba bha ma mba ya ra - la - - va sha ssha sa ha lla fa - - - al - - - - aa2 "
                     "ae2 aee2 i2 ii2 u2 - uu2 - ru2 e2 ee2 ai2 o2 oo2 au2 lu2"},
    {"Sinh_", 0xDF2, "ruu2 luu2 kunddaliya"},
};
// Names on their own; the character first
static const char singles[] =
    "'quoteright `quoteleft «guillemetleft »guillemetright ºordmasculine ·middot ÐEth ðeth ÐETH ÞThorn þthorn ÞTHORN ßssharp ÆAE æae "
    "ŁLstroke łlstroke ĐDstroke đdstroke ĦHstroke ħhstroke ŦTslash ŧtslash ıidotless İIabovedot ĸkra ĸkappa ŊENG ŋeng ŒOE œoe ƏSCHWA əschwa "
    "ØOslash ØOoblique øooblique øoslash ẞSsharp ẞSSHARP ÅAring åaring ŮUring ůuring ŸYdiaeresis ƵZstroke ƶzstroke ƟObarred ɵobarred ƷEZH ʒezh "
    "ΛGreek_LAMBDA λGreek_lambda ΪGreek_IOTAdiaeresis ΣGreek_SIGMA ƠOhorn ơohorn ƯUhorn ưuhorn ǦGcaron ǧgcaron ǑOcaron ǒocaron "
    "€EuroSign ₠EcuSign ₡ColonSign ₢CruzeiroSign ₣FFrancSign ₤LiraSign ₥MillSign ₦NairaSign ₧PesetaSign ₨RupeeSign ₩WonSign ₪NewSheqelSign "
    "₫DongSign ₩Korean_Won №numerosign ™trademark ℞prescription ℗phonographcopyright ℅careof ❖uninterrupted "
    "‰permille ′minutes ″seconds ‹leftsingleanglequotemark ›rightsingleanglequotemark ‾overline ¯overbar _underbar .decimalpoint √squareroot "
    "\xCC\x80" "combining_grave \xCC\x81" "combining_acute \xCC\x83" "combining_tilde \xCC\x89" "combining_hook \xCC\xA3" "combining_belowdot "
    "↑uparrow ─horizconnector │vertconnector ┌upleftcorner ┐uprightcorner └lowleftcorner ┘lowrightcorner ├leftt ┤rightt ┬topt ┴bott ┼crossinglines "
    "▲filledtribulletup ▼filledtribulletdown ▶filledrighttribullet ◀filledlefttribullet △opentribulletup ▽opentribulletdown ▷rightopentriangle "
    "◁leftopentriangle ☆openstar ●emfilledcircle ○emopencircle ▪enfilledsqbullet ▫enopensquarebullet ◦enopencircbullet ☞rightpointer ☜leftpointer "
    "⎷leftradical ┌topleftradical ⌠topintegral ⌡botintegral ⎡topleftsqbracket ⎣botleftsqbracket ⎤toprightsqbracket ⎦botrightsqbracket "
    "⎛topleftparens ⎝botleftparens ⎞toprightparens ⎠botrightparens ⎨leftmiddlecurlybrace ⎬rightmiddlecurlybrace ⎺horizlinescan1 ⎻horizlinescan3 "
    "─horizlinescan5 ⎼horizlinescan7 ⎽horizlinescan9 │vertbar ☓signaturemark ▯emopenrectangle ▬filledrectbullet ▮emfilledrect ▭openrectbullet "
    "<leftcaret >rightcaret ∨downcaret ∧upcaret ∩upshoe ∪downshoe ⊃rightshoe ⊂leftshoe ฾Thai_maihanakat_maitho "
    "۔Arabic_fullstop یArabic_farsi_yeh ㇳ- ・kana_middledot ッkana_tu チkana_TI ツkana_TU フkana_HU "
    "˘breve ˝doubleacute ˇcaron ˛ogonek ˙abovedot ␣signifblank ⁀- "
    "≠notequal ≤lessthanequal ≥greaterthanequal ÷division ×multiply ∫integral ∴therefore ∵because ∞infinity ∝variation ∼approximate ≃similarequal "
    "⇔ifonlyif ⇒implies ≡identical √radical ⊂includedin ⊃includes ∩intersection ∪union ∧logicaland ∨logicalor ∂partialderivative ∂partdifferential "
    "ƒfunction ∇nabla ∅emptyset ∈elementof ∉notelementof ∋containsas ∛cuberoot ∜fourthroot ∬dintegral ∭tintegral ≈approxeq ≇notapproxeq "
    "≢notidentical ≣stricteq ⌊downstile ⌈upstile ⊤downtack ⊥uptack ⊢righttack ⊣lefttack ∘jot ⎕quad ○circle ⟩rightanglebracket ⟨leftanglebracket "
    "♂malesymbol ♀femalesymbol ✓checkmark ✗ballotcross ♯musicalsharp ♭musicalflat ✠maltesecross ✝latincross ♣club ♦diamond ♥heart ☎telephone "
    "⌕telephonerecorder ‸caret ◆soliddiamond ▒checkerboard ␉ht ␌ff ␍cr ␊lf ␤nl ␋vt ♪musicalnote "
    "،Arabic_comma ؛Arabic_semicolon ؟Arabic_question_mark ۔Arabic_fullstop ٰArabic_superscript_alef ٹArabic_tteh پArabic_peh چArabic_tcheh "
    "ڈArabic_ddal ڑArabic_rreh ژArabic_jeh ڤArabic_veh کArabic_keheh گArabic_gaf ںArabic_noon_ghunna ھArabic_heh_doachashmee ہArabic_heh_goal "
    "یFarsi_yeh ےArabic_yeh_baree יhebrew_yud זhebrew_zayin חhebrew_het טhebrew_teth ךhebrew_finalkaph גhebrew_gimmel דhebrew_daleth "
    "בhebrew_beth סhebrew_samekh ץhebrew_finalzadi צhebrew_zadi קhebrew_kuf תhebrew_taf ๎Thai_yamakkan ฿Thai_baht ๏Thai_fongman "
    "։Armenian_verjaket ՝Armenian_but ։Armenian_full_stop ֊Armenian_hyphen ḶLbelowdot ḷlbelowdot ";
static const struct { const char *name; Sym sym; } keys[] = {
    {"BackSpace", KEY_BACKSPACE}, {"Tab", KEY_TAB}, {"ISO_Left_Tab", KEY_TAB}, {"Return", KEY_ENTER}, {"ISO_Enter", KEY_ENTER}, {"Escape", KEY_ESC},
    {"Delete", KEY_DELETE}, {"Left", KEY_LEFT}, {"Right", KEY_RIGHT}, {"Up", KEY_UP}, {"Down", KEY_DOWN}, {"Home", KEY_HOME}, {"End", KEY_END},
    {"Prior", KEY_PGUP}, {"Page_Up", KEY_PGUP}, {"Next", KEY_PGDN}, {"Page_Down", KEY_PGDN}, {"Insert", KEY_INSERT}, {"Menu", KEY_MENU},
    {"Multi_key", SYM_COMPOSE},
};
static const struct { const char *name; Sym sym; } keypad[] = {
    {"Enter", KEY_ENTER}, {"Tab", KEY_TAB}, {"Space", ' '}, {"Home", KEY_HOME}, {"Left", KEY_LEFT}, {"Up", KEY_UP}, {"Right", KEY_RIGHT},
    {"Down", KEY_DOWN}, {"Prior", KEY_PGUP}, {"Page_Up", KEY_PGUP}, {"Next", KEY_PGDN}, {"Page_Down", KEY_PGDN}, {"End", KEY_END}, {"Begin", 0},
    {"Insert", KEY_INSERT}, {"Delete", KEY_DELETE}, {"Equal", '='}, {"Multiply", '*'}, {"Add", '+'}, {"Separator", ','}, {"Subtract", '-'},
    {"Decimal", '.'}, {"Divide", '/'}, {"F1", KEY_F1}, {"F2", KEY_F2}, {"F3", KEY_F3}, {"F4", KEY_F4},
};
// Dead keys whose names differ from the mark's
static const struct { const char *name; u16 mark; } dead[] = {
    {"belowmacron", 0x331}, {"perispomeni", 0x342}, {"slash", 0x338}, {"longsolidusoverlay", 0x338}, {"abovecomma", 0x313},
    {"abovereversedcomma", 0x314}, {"ring", 0x30A}, {"lowline", 0x332}, {"aboveverticalline", 0x30D}, {"belowverticalline", 0x329},
};

static bool is(const char *name, const char *s, size_t n) { return strlen(name) == n && !memcmp(name, s, n); }

// Position of a word in a list separated by spaces, or -1
static int word_at(const char *list, const char *s, size_t n, bool any_case) {
    for (int i = 0;; i++) {
        size_t len = strcspn(list, " ");
        if (len == n && !(n == 1 && *list == '-') && !(any_case ? strncasecmp(list, s, n) : memcmp(list, s, n))) return i;
        if (!list[len]) return -1;
        list += len + 1;
    }
}
// "ecircumflexacute": a letter, then the names of its marks
static u32 marked_letter(const char *s, size_t n) {
    if (n < 4 || !((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z'))) return 0;
    u32 c = (u8)*s++;
    n--;
    while (n) {
        int hit = -1;
        size_t used = 0;
        for (int i = 0; i < COUNT(marks); i++) {
            size_t len = strlen(marks[i].names);
            if (len > used && len <= n && !memcmp(marks[i].names, s, len)) { hit = i; used = len; }
        }
        if (hit < 0 || !(c = compose_pair(c, marks[hit].mark))) return 0;
        s += used;
        n -= used;
    }
    return c;
}
static u32 script_letter(const char *s, size_t n) {
    for (int i = 0; i < COUNT(scripts); i++) {
        size_t p = strlen(scripts[i].prefix);
        if (n <= p || memcmp(scripts[i].prefix, s, p)) continue;
        bool cased = strchr("CGSMUBA", scripts[i].prefix[0]) && strcmp(scripts[i].prefix, "Georgian_") && strcmp(scripts[i].prefix, "Arabic_");
        int at = word_at(scripts[i].names, s + p, n - p, cased);
        if (at < 0) continue;
        u32 c = scripts[i].first + (u32)at;
        return cased && s[p] >= 'A' && s[p] <= 'Z' ? cp_upper(c) : c;
    }
    return 0;
}
// Dead keys that are no mark: they mean something only through a Compose file
enum { NO_MARK = 0x10FF00 };
static const char lettered[] = "a A e E i I o O u U small_schwa capital_schwa greek hamza apostrophe currency";
static Sym dead_key(const char *s, size_t n) {
    if (is("schwa", s, n)) return SYM_DEAD | (NO_MARK + 10);
    if (is("SCHWA", s, n)) return SYM_DEAD | (NO_MARK + 11);
    for (int i = 0; i < COUNT(dead); i++) if (is(dead[i].name, s, n)) return SYM_DEAD | dead[i].mark;
    for (int i = 0; i < COUNT(marks); i++) if (is(marks[i].names, s, n)) return SYM_DEAD | marks[i].mark;
    int at = word_at(lettered, s, n, false);
    return at >= 0 ? SYM_DEAD | (Sym)(NO_MARK + at) : 0;
}
// ── Numbers: some compositors write 0xff0d instead of Return ────
// The old character sets, from before keysyms were Unicode; a space is a gap
static const struct { u16 first; const char *chars; } legacy[] = {
    {0x1a1, "Ą˘Ł ĽŚ  ŠŞŤŹ ŽŻ ą˛ł ľśˇ šşťź˝žżŔ  Ă ĹĆ Č Ę Ě  ĎĐŃŇ  Ő  ŘŮ Ű  Ţ ŕ  ă ĺć č ę ě  ďđńň  ő  řů ű  ţ˙"},
    {0x2a1, "Ħ    Ĥ  İ ĞĴ    ħ    ĥ  ı ğĵ        ĊĈ              Ġ  Ĝ    ŬŜ      ċĉ              ġ  ĝ    ŭŝ"},
    {0x3a2, "ĸŖ ĨĻ   ĒĢŦ      ŗ ĩļ   ēģŧŊ ŋĀ      Į    Ė  Ī ŅŌĶ     Ų   ŨŪ ā      į    ė  ī ņōķ     ų   ũū"},
    {0x47e, "‾"},
    {0x4a1, "。「」、・ヲァィゥェォャュョッーアイウエオカキクケコサシスセソタチツテトナニヌネノハヒフヘホマミムメモヤユヨラリルレロワン゛゜"},
    {0x5ac, "،              ؛   ؟ ءآأؤإئابةتثجحخدذرزسشصضطظعغ     ـفقكلمنهوىيًٌٍَُِّْ"},
    {0x6a1, "ђѓёєѕіїјљњћќґўџ№ЂЃЁЄЅІЇЈЉЊЋЌҐЎЏюабцдефгхийклмнопярстужвьызшэщчъЮАБЦДЕФГХИЙКЛМНОПЯРСТУЖВЬЫЗШЭЩЧЪ"},
    {0x7a1, "ΆΈΉΊΪ ΌΎΫ Ώ  ΅― άέήίϊΐόύϋΰώ     ΑΒΓΔΕΖΗΘΙΚΛΜΝΞΟΠΡΣ ΤΥΦΧΨΩ       αβγδεζηθικλμνξοπρσςτυφχψω"},
    {0x8a1, "⎷┌─⌠⌡│⎡⎣⎤⎦⎛⎝⎞⎠⎨⎬           ≤≠≥∫∴∝∞  ∇  ∼≃   ⇔⇒≡      √   ⊂⊃∩∪∧∨               ∂      ƒ    ←↑→↓"},
    {0x9e0, "◆▒␉␌␍␊  ␤␋┘┐┌└┼⎺⎻─⎼⎽├┤┴┬│"},
    {0xaa1, "        —– ␣ …‥⅓⅔⅕⅖⅗⅘⅙⅚℅  ‒⟨.⟩    ⅛⅜⅝⅞  ™☓ ◁▷○▯‘’“”℞‰′″ ✝ ▬◀▶●▮◦▫▭△▽☆•▪▲▼☜☞♣♦♥ ✠†‡✓✗♯♭♂♀☎⌕℗‸‚„"},
    {0xba3, "<  > ∨∧                      ¯ ⊤∩⌊ _   ∘ ⎕ ⊥○   ⌈  ∪ ⊃ ⊂ ⊣                               ⊢"},
    {0xcdf, "‗אבגדהוזחטיךכלםמןנסעףפץצקרשת"},
    {0xda1, "กขฃคฅฆงจฉชซฌญฎฏฐฑฒณดตถทธนบปผฝพฟภมยรฤลฦวศษสหฬอฮฯะัาำิีึืฺุู   ฾฿เแโใไๅๆ็่้๊๋์ํ  ๐๑๒๓๔๕๖๗๘๙"},
    {0xea1, "ㄱㄲㄳㄴㄵㄶㄷㄸㄹㄺㄻㄼㄽㄾㄿㅀㅁㅂㅃㅄㅅㅆㅇㅈㅉㅊㅋㅌㅍㅎㅏㅐㅑㅒㅓㅔㅕㅖㅗㅘㅙㅚㅛㅜㅝㅞㅟㅠㅡㅢㅣᆨᆩᆪᆫᆬᆭᆮᆯᆰᆱᆲᆳᆴᆵᆶᆷᆸᆹᆺᆻᆼᆽᆾᆿᇀᇁᇂㅭㅱㅸㅿㆁㆄㆆㆍㆎᇫᇰᇹ    ₩"},
    {0x13bc, "ŒœŸ"},
    {0x20ac, "€"},
};
static Sym numbered(u32 v) {
    if ((v >= 0x20 && v < 0x7F) || (v >= 0xA0 && v <= 0xFF)) return v;
    if (v >= 0x1000020 && v <= 0x110FFFF) return v >= 0x100D800 && v < 0x100E000 ? 0 : v - 0x1000000;
    if (v < 0x20FF) {
        for (int i = COUNT(legacy) - 1; i >= 0; i--) {
            if (v < legacy[i].first) continue;
            const char *s = legacy[i].chars, *end = s + strlen(s);
            u32 c = ' ';
            for (u32 at = legacy[i].first; at <= v; at++) c = s < end ? utf8_next(&s, end) : ' ';
            if (c != ' ') return c;
            break;
        }
    }
    static const u16 dead_marks[] = { // from 0xfe50
        0x300, 0x301, 0x302, 0x303, 0x304, 0x306, 0x307, 0x308, 0x30A, 0x30B, 0x30C, 0x327, 0x328, 0x345, 0x3099, 0x309A, 0x323, 0x309, 0x31B, 0x338,
        0x313, 0x314, 0x30F, 0x325, 0x331, 0x32D, 0x330, 0x32E, 0x324, 0x311, 0x326,
    };
    if (v >= 0xFE50 && v < 0xFE50 + COUNT(dead_marks)) return SYM_DEAD | dead_marks[v - 0xFE50];
    if (v >= 0xFE80 && v <= 0xFE8E) return SYM_DEAD | (NO_MARK + v - 0xFE80);
    if (v == 0xFE6F) return SYM_DEAD | (NO_MARK + 15);
    if (v >= 0xFE90 && v <= 0xFE93) return SYM_DEAD | (const u16[]){0x332, 0x30D, 0x329, 0x338}[v - 0xFE90];
    if (v >= 0xFFBE && v <= 0xFFC9) return KEY_F1 + v - 0xFFBE;
    if (v >= 0xFFB0 && v <= 0xFFB9) return SYM_KEYPAD | (v - 0xFFB0 + '0');
    static const struct { u16 first, n; Sym syms[14]; } series[] = {
        {0xFF50, 8, {KEY_HOME, KEY_LEFT, KEY_UP, KEY_RIGHT, KEY_DOWN, KEY_PGUP, KEY_PGDN, KEY_END}},
        {0xFF91, 14, {KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_HOME, KEY_LEFT, KEY_UP, KEY_RIGHT, KEY_DOWN, KEY_PGUP, KEY_PGDN, KEY_END, 0, KEY_INSERT}},
        {0xFFAA, 6, {'*', '+', ',', '-', '.', '/'}},
    };
    for (int i = 0; i < COUNT(series); i++)
        if (v >= series[i].first && v < (u32)series[i].first + series[i].n) return series[i].syms[v - series[i].first] | (i ? SYM_KEYPAD : 0);
    switch (v) {
    case 0xFF08: return KEY_BACKSPACE;
    case 0xFF09: case 0xFE20: return KEY_TAB;
    case 0xFF0D: case 0xFE34: return KEY_ENTER;
    case 0xFF1B: return KEY_ESC;
    case 0xFFFF: return KEY_DELETE;
    case 0xFF63: return KEY_INSERT;
    case 0xFF67: return KEY_MENU;
    case 0xFF20: return SYM_COMPOSE;
    case 0xFF80: return SYM_KEYPAD | ' ';
    case 0xFF89: return SYM_KEYPAD | KEY_TAB;
    case 0xFF8D: return SYM_KEYPAD | KEY_ENTER;
    case 0xFF9F: return SYM_KEYPAD | KEY_DELETE;
    case 0xFFBD: return SYM_KEYPAD | '=';
    case 0: case 0xFFFFFF: return 0; // VoidSymbol
    default: return SYM_OTHER | (v & 0x1FFFFFFF);
    }
}

Sym sym_from_name(const char *s, size_t n) {
    if (!n || n > 64 || is("NoSymbol", s, n) || is("VoidSymbol", s, n)) return 0;
    if (n == 1 && s[0] > ' ' && s[0] < 127) return (u8)s[0];
    char name[65];
    memcpy(name, s, n);
    name[n] = 0;
    char *end;
    if (n >= 3 && name[0] == '0' && (name[1] == 'x' || name[1] == 'X')) {
        unsigned long v = strtoul(name, &end, 16);
        return *end || v > 0x1FFFFFFF ? 0 : numbered((u32)v);
    }
    if (name[0] == 'U' && n >= 5 && n <= 9 && strspn(name + 1, "0123456789abcdefABCDEF") == n - 1) {
        unsigned long v = strtoul(name + 1, NULL, 16);
        return v >= 0x20 && v <= 0x10FFFF && !(v >= 0xD800 && v < 0xE000) && !(v >= 0x7F && v < 0xA0) ? (Sym)v : 0;
    }
    for (int i = 0; i < COUNT(keys); i++) if (is(keys[i].name, s, n)) return keys[i].sym;
    if (name[0] == 'F' && n <= 3) {
        long f = strtol(name + 1, &end, 10);
        if (!*end && f >= 1 && f <= 12) return KEY_F1 + (Sym)f - 1;
    }
    if (n > 3 && !memcmp(s, "KP_", 3)) {
        if (n == 4 && s[3] >= '0' && s[3] <= '9') return SYM_KEYPAD | (u8)s[3];
        for (int i = 0; i < COUNT(keypad); i++) if (is(keypad[i].name, s + 3, n - 3)) return SYM_KEYPAD | keypad[i].sym;
    }
    if (!strncmp(name, "braille_", 8)) {
        u32 dots = 0;
        if (!strcmp(name + 8, "blank")) return 0x2800;
        if (!strncmp(name + 8, "dots_", 5)) for (const char *d = name + 13; *d >= '1' && *d <= '8'; d++) dots |= 1u << (*d - '1');
        if (dots) return 0x2800 + dots;
    }
    if (n > 5 && !memcmp(s, "dead_", 5)) {
        Sym d = dead_key(s + 5, n - 5);
        if (d) return d;
    }
    for (int i = 0; i < COUNT(runs); i++) {
        int at = word_at(runs[i].names, s, n, false);
        if (at >= 0) return runs[i].first + (Sym)at;
    }
    for (const char *p = singles, *stop = singles + sizeof singles - 1; p < stop;) {
        u32 c = utf8_next(&p, stop);
        size_t len = strcspn(p, " ");
        if (len == n && !memcmp(p, s, n)) return c;
        p += len + 1;
    }
    u32 c = script_letter(s, n);
    if (!c) c = marked_letter(s, n);
    return c ? c : SYM_OTHER | (u32)(hash_bytes(s, n, 0) & 0x7FFFFFF) | 0x8000000;
}

// ── Dead keys and Compose, without a file ───────────────────────────────────────
// What a dead key types on its own: with Space, and when pressed twice
static const struct { u16 mark; u16 space, twice; } alone[] = {
    {0x300, '`', '`'}, {0x301, '\'', 0xB4}, {0x302, '^', '^'}, {0x303, '~', '~'}, {0x304, 0xAF, 0xAF}, {0x306, 0x2D8, 0x2D8}, {0x307, 0x2D9, 0x2D9},
    {0x308, '"', 0xA8}, {0x30A, 0xB0, 0xB0}, {0x30B, 0x2DD, 0x2DD}, {0x30C, 0x2C7, 0x2C7}, {0x327, 0xB8, 0xB8}, {0x328, 0x2DB, 0x2DB},
    {0x338, '/', '/'}, {0x345, 0x37A, 0x37A}, {0x309, 0x309, 0x309},
};
// Compose sequences beyond a letter and its accent: "keys result"
static const char *const sequences[] = {
    "--- —", "--. –", ".. …", "-> →", "<- ←", "=> ⇒", "oc ©", "OC ©", "or ®", "OR ®", "tm ™", "TM ™", "ss ß", "SS ẞ", "ae æ", "AE Æ", "oe œ", "OE Œ",
    "/o ø", "o/ ø", "/O Ø", "O/ Ø", "/l ł", "/L Ł", "l/ ł", "L/ Ł", "-d đ", "-D Đ", "dh ð", "DH Ð", "th þ", "TH Þ", "oa å", "OA Å", "oo °", "aa å", "AA Å",
    "<< «", ">> »", "<' ‘", "'< ‘", ">' ’", "'> ’", ",' ‚", "', ‚", "<\" “", "\"< “", ">\" ”", "\"> ”", ",\" „", "\", „", "=e €", "e= €", "=E €", "E= €",
    "=C €", "C= €", "c= €", "-L £", "L- £", "=L ₤", "=Y ¥", "Y= ¥", "=y ¥", "|c ¢", "c| ¢", "/c ¢", "ox ¤", "xo ¤", "so §", "os §", "P! ¶", "p! ¶", "PP ¶", "!! ¡",
    "?? ¿", "+- ±", "-+ ±", "xx ×", ":- ÷", "-: ÷", "/= ≠", "=/ ≠", "<= ≤", ">= ≥", "~~ ≈", "^0 ⁰", "^1 ¹", "^2 ²", "^3 ³", "^4 ⁴", "^5 ⁵", "^6 ⁶", "^7 ⁷",
    "^8 ⁸", "^9 ⁹", "_0 ₀", "_1 ₁", "_2 ₂", "_3 ₃", "12 ½", "13 ⅓", "23 ⅔", "14 ¼", "34 ¾", "18 ⅛", "38 ⅜", "58 ⅝", "78 ⅞", "^_a ª", "^_o º", "mu µ", "88 ∞",
    "No №", "NO №", ".- ·", ".^ ·", "<3 ♥", ":) ☺", ":( ☹", "i. ı", "#b ♭", "## ♯", "   \xC2\xA0", "'' ´", ",, ¸", "\"\" ¨", "^^ ^", "/v √", "v/ √", "=c €", "Rs ₨",
};
static u32 ascii_mark(u32 c) {
    switch (c) {
    case '`': return 0x300;
    case '\'': return 0x301;
    case '^': return 0x302;
    case '~': return 0x303;
    case '-': return 0x304;
    case '"': case ':': return 0x308;
    case ',': return 0x327;
    case ';': return 0x328;
    case '.': return 0x307;
    case '<': return 0x30C;
    case '/': return 0x338;
    case '=': return 0x30B;
    case '*': return 0x30A;
    case '!': return 0x323;
    default: return 0;
    }
}
static void put(char out[32], u32 a, u32 b) {
    int n = 0;
    if (a) n += utf8_put(out, a);
    if (b) n += utf8_put(out + n, b);
    out[n] = 0;
}
static int compose_multi(ComposeRules *c, u32 ch, char out[32]) {
    size_t len = strlen(c->seq);
    char t[5] = {0};
    if (!ch || len + (size_t)utf8_put(t, ch) >= sizeof c->seq) { *c = (ComposeRules){0}; return COMPOSE_WAIT; }
    strcat(c->seq, t);
    len = strlen(c->seq);
    bool longer = false;
    for (int i = 0; i < COUNT(sequences); i++) {
        if (strncmp(sequences[i], c->seq, len)) continue;
        size_t want = (size_t)(strrchr(sequences[i], ' ') - sequences[i]);
        if (want == len) { snprintf(out, 32, "%s", sequences[i] + want + 1); *c = (ComposeRules){0}; return COMPOSE_TEXT; }
        longer |= want > len;
    }
    const char *p = c->seq, *end = p + len;
    u32 a = utf8_next(&p, end), b = p < end ? utf8_next(&p, end) : 0;
    if (b) {
        u32 r = ascii_mark(a) ? compose_pair(b, ascii_mark(a)) : 0;
        if (!r && ascii_mark(b)) r = compose_pair(a, ascii_mark(b));
        if (r) { put(out, r, 0); *c = (ComposeRules){0}; return COMPOSE_TEXT; }
        if (!longer) *c = (ComposeRules){0};
    }
    return COMPOSE_WAIT;
}
int compose_rules(ComposeRules *c, Sym s, char out[32]) {
    if (s == SYM_COMPOSE) { *c = (ComposeRules){.multi = true}; return COMPOSE_WAIT; }
    u32 v = SYM_VALUE(s);
    bool is_dead = s & SYM_DEAD;
    if (c->multi && !is_dead) return compose_multi(c, v, out);
    if (is_dead) {
        if (c->multi) *c = (ComposeRules){0};
        if (!c->n || (c->mark[c->n - 1] != v && c->n < COUNT(c->mark))) { c->mark[c->n++] = v; return COMPOSE_WAIT; }
    }
    // A character, or the same dead key again
    ComposeRules was = *c;
    *c = (ComposeRules){0};
    u32 last = was.mark[was.n - 1], single = last >= NO_MARK ? 0 : last;
    for (int i = 0; i < COUNT(alone); i++) if (alone[i].mark == last) single = is_dead ? alone[i].twice : alone[i].space;
    if (is_dead || v == ' ' || v == 0xA0) { put(out, v == 0xA0 && single ? last : single, 0); return COMPOSE_TEXT; }
    // In whichever order the marks fit
    u32 forward = v, backward = v;
    for (int i = 0; i < was.n; i++) {
        if (forward) forward = compose_pair(forward, was.mark[i]);
        if (backward) backward = compose_pair(backward, was.mark[was.n - 1 - i]);
    }
    if (forward || backward) put(out, forward ? forward : backward, 0);
    // Nothing fits: both, so that no key press is lost. Fonts can stack the mark on letters like Cyrillic а́
    else if (single && v >= 0x100 && (cp_upper(v) != v || cp_lower(v) != v)) put(out, v, last);
    else put(out, single, v);
    return COMPOSE_TEXT;
}
