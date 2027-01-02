// Character sets to UTF-8. The single-byte sets are written out below as the
// characters they hold; the big East Asian ones go through libc's iconv.
#include "pim/pim.h"
#include "pim/conv.h"
#include <math.h>

// The upper half of each set as text, from byte `first` on; � where nothing is
// assigned. Below `first` (0x80 to 0x9F in the ISO sets) mail has always meant
// what Windows puts there.
typedef struct { const char *name; int first; const char *chars; } Set;
static const Set sets[] = {
    {"iso88592", 0xA0, "\u00a0Ą˘Ł¤ĽŚ§¨ŠŞŤŹ\u00adŽŻ°ą˛ł´ľśˇ¸šşťź˝žżŔÁÂĂÄĹĆÇČÉĘËĚÍÎĎ"
        "ĐŃŇÓÔŐÖ×ŘŮÚŰÜÝŢßŕáâăäĺćçčéęëěíîďđńňóôőö÷řůúűüýţ˙"},
    {"iso88593", 0xA0, "\u00a0Ħ˘£¤�Ĥ§¨İŞĞĴ\u00ad�Ż°ħ²³´µĥ·¸ışğĵ½�żÀÁÂ�ÄĊĈÇÈÉÊËÌÍÎÏ"
        "�ÑÒÓÔĠÖ×ĜÙÚÛÜŬŜßàáâ�äċĉçèéêëìíîï�ñòóôġö÷ĝùúûüŭŝ˙"},
    {"iso88594", 0xA0, "\u00a0ĄĸŖ¤ĨĻ§¨ŠĒĢŦ\u00adŽ¯°ą˛ŗ´ĩļˇ¸šēģŧŊžŋĀÁÂÃÄÅÆĮČÉĘËĖÍÎĪ"
        "ĐŅŌĶÔÕÖ×ØŲÚÛÜŨŪßāáâãäåæįčéęëėíîīđņōķôõö÷øųúûüũū˙"},
    {"iso88595", 0xA0, "\u00a0ЁЂЃЄЅІЇЈЉЊЋЌ\u00adЎЏАБВГДЕЖЗИЙКЛМНОПРСТУФХЦЧШЩЪЫЬЭЮЯ"
        "абвгдежзийклмнопрстуфхцчшщъыьэюя№ёђѓєѕіїјљњћќ§ўџ"},
    {"iso88596", 0xA0, "\u00a0���¤�������،\u00ad�������������؛���؟�ءآأؤإئابةتثجحخد"
        "ذرزسشصضطظعغ�����\u0640فقكلمنهوىي\u064b\u064c\u064d\u064e\u064f\u0650\u0651\u0652�������������"},
    {"iso88597", 0xA0, "\u00a0‘’£€₯¦§¨©ͺ«¬\u00ad�―°±²³΄΅Ά·ΈΉΊ»Ό½ΎΏΐΑΒΓΔΕΖΗΘΙΚΛΜΝΞΟ"
        "ΠΡ�ΣΤΥΦΧΨΩΪΫάέήίΰαβγδεζηθικλμνξοπρςστυφχψωϊϋόύώ�"},
    {"iso88598", 0xA0, "\u00a0�¢£¤¥¦§¨©×«¬\u00ad®¯°±²³´µ¶·¸¹÷»¼½¾�����������������"
        "���������������‗אבגדהוזחטיךכלםמןנסעףפץצקרשת��\u200e\u200f�"},
    {"iso885910", 0xA0, "\u00a0ĄĒĢĪĨĶ§ĻĐŠŦŽ\u00adŪŊ°ąēģīĩķ·ļđšŧž―ūŋĀÁÂÃÄÅÆĮČÉĘËĖÍÎÏ"
        "ÐŅŌÓÔÕÖŨØŲÚÛÜÝÞßāáâãäåæįčéęëėíîïðņōóôõöũøųúûüýþĸ"},
    {"iso885913", 0xA0, "\u00a0”¢£¤„¦§Ø©Ŗ«¬\u00ad®Æ°±²³“µ¶·ø¹ŗ»¼½¾æĄĮĀĆÄÅĘĒČÉŹĖĢĶĪĻ"
        "ŠŃŅÓŌÕÖ×ŲŁŚŪÜŻŽßąįāćäåęēčéźėģķīļšńņóōõö÷ųłśūüżž’"},
    {"iso885914", 0xA0, "\u00a0Ḃḃ£ĊċḊ§Ẁ©ẂḋỲ\u00ad®ŸḞḟĠġṀṁ¶ṖẁṗẃṠỳẄẅṡÀÁÂÃÄÅÆÇÈÉÊËÌÍÎÏ"
        "ŴÑÒÓÔÕÖṪØÙÚÛÜÝŶßàáâãäåæçèéêëìíîïŵñòóôõöṫøùúûüýŷÿ"},
    {"iso885915", 0xA0, "\u00a0¡¢£€¥Š§š©ª«¬\u00ad®¯°±²³Žµ¶·ž¹º»ŒœŸ¿ÀÁÂÃÄÅÆÇÈÉÊËÌÍÎÏ"
        "ÐÑÒÓÔÕÖ×ØÙÚÛÜÝÞßàáâãäåæçèéêëìíîïðñòóôõö÷øùúûüýþÿ"},
    {"iso885916", 0xA0, "\u00a0ĄąŁ€„Š§š©Ș«Ź\u00adźŻ°±ČłŽ”¶·žčș»ŒœŸżÀÁÂĂÄĆÆÇÈÉÊËÌÍÎÏ"
        "ĐŃÒÓÔŐÖŚŰÙÚÛÜĘȚßàáâăäćæçèéêëìíîïđńòóôőöśűùúûüęțÿ"},
    {"cp1250", 0x80, "€�‚�„…†‡�‰Š‹ŚŤŽŹ�‘’“”•–—�™š›śťžź\u00a0ˇ˘Ł¤Ą¦§¨©Ş«¬\u00ad®Ż°±˛ł´µ¶·¸ąş»Ľ˝ľż"
        "ŔÁÂĂÄĹĆÇČÉĘËĚÍÎĎĐŃŇÓÔŐÖ×ŘŮÚŰÜÝŢßŕáâăäĺćçčéęëěíîďđńňóôőö÷řůúűüýţ˙"},
    {"cp1251", 0x80, "ЂЃ‚ѓ„…†‡€‰Љ‹ЊЌЋЏђ‘’“”•–—�™љ›њќћџ\u00a0ЎўЈ¤Ґ¦§Ё©Є«¬\u00ad®Ї°±Ііґµ¶·ё№є»јЅѕї"
        "АБВГДЕЖЗИЙКЛМНОПРСТУФХЦЧШЩЪЫЬЭЮЯабвгдежзийклмнопрстуфхцчшщъыьэюя"},
    {"cp1252", 0x80, "€�‚ƒ„…†‡ˆ‰Š‹Œ�Ž��‘’“”•–—˜™š›œ�žŸ\u00a0¡¢£¤¥¦§¨©ª«¬\u00ad®¯°±²³´µ¶·¸¹º»¼½¾¿"
        "ÀÁÂÃÄÅÆÇÈÉÊËÌÍÎÏÐÑÒÓÔÕÖ×ØÙÚÛÜÝÞßàáâãäåæçèéêëìíîïðñòóôõö÷øùúûüýþÿ"},
    {"cp1253", 0x80, "€�‚ƒ„…†‡�‰�‹�����‘’“”•–—�™�›����\u00a0΅Ά£¤¥¦§¨©�«¬\u00ad®―°±²³΄µ¶·ΈΉΊ»Ό½ΎΏ"
        "ΐΑΒΓΔΕΖΗΘΙΚΛΜΝΞΟΠΡ�ΣΤΥΦΧΨΩΪΫάέήίΰαβγδεζηθικλμνξοπρςστυφχψωϊϋόύώ�"},
    {"cp1254", 0x80, "€�‚ƒ„…†‡ˆ‰Š‹Œ����‘’“”•–—˜™š›œ��Ÿ\u00a0¡¢£¤¥¦§¨©ª«¬\u00ad®¯°±²³´µ¶·¸¹º»¼½¾¿"
        "ÀÁÂÃÄÅÆÇÈÉÊËÌÍÎÏĞÑÒÓÔÕÖ×ØÙÚÛÜİŞßàáâãäåæçèéêëìíîïğñòóôõö÷øùúûüışÿ"},
    {"cp1255", 0x80, "€�‚ƒ„…†‡ˆ‰�‹�����‘’“”•–—˜™�›����\u00a0¡¢£₪¥¦§¨©×«¬\u00ad®¯°±²³´µ¶·¸¹÷»¼½¾¿"
        "\u05b0\u05b1\u05b2\u05b3\u05b4\u05b5\u05b6\u05b7\u05b8\u05b9�\u05bb\u05bc\u05bd\u05be\u05bf\u05c0\u05c1\u05c2\u05c3װױײ׳״�������אבגדהוזחטיךכלםמןנסעףפץצקרשת��\u200e\u200f�"},
    {"cp1256", 0x80, "€پ‚ƒ„…†‡ˆ‰ٹ‹Œچژڈگ‘’“”•–—ک™ڑ›œ\u200c\u200dں\u00a0،¢£¤¥¦§¨©ھ«¬\u00ad®¯°±²³´µ¶·¸¹؛»¼½¾؟"
        "ہءآأؤإئابةتثجحخدذرزسشصض×طظعغ\u0640فقكàلâمنهوçèéêëىيîï\u064b\u064c\u064d\u064eô\u064f\u0650÷\u0651ù\u0652ûü\u200e\u200fے"},
    {"cp1257", 0x80, "€�‚�„…†‡�‰�‹�¨ˇ¸�‘’“”•–—�™�›�¯˛�\u00a0�¢£¤�¦§Ø©Ŗ«¬\u00ad®Æ°±²³´µ¶·ø¹ŗ»¼½¾æ"
        "ĄĮĀĆÄÅĘĒČÉŹĖĢĶĪĻŠŃŅÓŌÕÖ×ŲŁŚŪÜŻŽßąįāćäåęēčéźėģķīļšńņóōõö÷ųłśūüżž˙"},
    {"cp1258", 0x80, "€�‚ƒ„…†‡ˆ‰�‹Œ����‘’“”•–—˜™�›œ��Ÿ\u00a0¡¢£¤¥¦§¨©ª«¬\u00ad®¯°±²³´µ¶·¸¹º»¼½¾¿"
        "ÀÁÂĂÄÅÆÇÈÉÊË\u0300ÍÎÏĐÑ\u0309ÓÔƠÖ×ØÙÚÛÜƯ\u0303ßàáâăäåæçèéêë\u0301íîïđñ\u0323óôơö÷øùúûüư₫ÿ"},
    {"cp874", 0x80, "€����…�����������‘’“”•–—��������\u00a0กขฃคฅฆงจฉชซฌญฎฏฐฑฒณดตถทธนบปผฝพฟ"
        "ภมยรฤลฦวศษสหฬอฮฯะ\u0e31าำ\u0e34\u0e35\u0e36\u0e37\u0e38\u0e39\u0e3a����฿เแโใไๅๆ\u0e47\u0e48\u0e49\u0e4a\u0e4b\u0e4c\u0e4d\u0e4e๏๐๑๒๓๔๕๖๗๘๙๚๛����"},
    {"koi8r", 0x80, "─│┌┐└┘├┤┬┴┼▀▄█▌▐░▒▓⌠■∙√≈≤≥\u00a0⌡°²·÷═║╒ё╓╔╕╖╗╘╙╚╛╜╝╞╟╠╡Ё╢╣╤╥╦╧╨╩╪╫╬©"
        "юабцдефгхийклмнопярстужвьызшэщчъЮАБЦДЕФГХИЙКЛМНОПЯРСТУЖВЬЫЗШЭЩЧЪ"},
    {"koi8u", 0x80, "─│┌┐└┘├┤┬┴┼▀▄█▌▐░▒▓⌠■∙√≈≤≥\u00a0⌡°²·÷═║╒ёє╔ії╗╘╙╚╛ґ╝╞╟╠╡ЁЄ╣ІЇ╦╧╨╩╪Ґ╬©"
        "юабцдефгхийклмнопярстужвьызшэщчъЮАБЦДЕФГХИЙКЛМНОПЯРСТУЖВЬЫЗШЭЩЧЪ"},
    {"macroman", 0x80, "ÄÅÇÉÑÖÜáàâäãåçéèêëíìîïñóòôöõúùûü†°¢£§•¶ß®©™´¨≠ÆØ∞±≤≥¥µ∂∑∏π∫ªºΩæø"
        "¿¡¬√ƒ≈∆«»…\u00a0ÀÃÕŒœ–—“”‘’÷◊ÿŸ⁄€‹›\ufb01\ufb02‡·‚„‰ÂÊÁËÈÍÎÏÌÓÔ\uf8ffÒÚÛÙıˆ˜¯˘˙˚¸˝˛ˇ"},
    {"maccyrillic", 0x80, "АБВГДЕЖЗИЙКЛМНОПРСТУФХЦЧШЩЪЫЬЭЮЯ†°Ґ£§•¶І®©™Ђђ≠Ѓѓ∞±≤≥іµґЈЄєЇїЉљЊњ"
        "јЅ¬√ƒ≈∆«»…\u00a0ЋћЌќѕ–—“”‘’÷„ЎўЏџ№Ёёяабвгдежзийклмнопрстуфхцчшщъыьэю€"},
    {"cp437", 0x80, "ÇüéâäàåçêëèïîìÄÅÉæÆôöòûùÿÖÜ¢£¥₧ƒáíóúñÑªº¿⌐¬½¼¡«»░▒▓│┤╡╢╖╕╣║╗╝╜╛┐"
        "└┴┬├─┼╞╟╚╔╩╦╠═╬╧╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀αßΓπΣσµτΦΘΩδ∞φε∩≡±≥≤⌠⌡÷≈°∙·√ⁿ²■\u00a0"},
    {"cp850", 0x80, "ÇüéâäàåçêëèïîìÄÅÉæÆôöòûùÿÖÜø£Ø×ƒáíóúñÑªº¿®¬½¼¡«»░▒▓│┤ÁÂÀ©╣║╗╝¢¥┐"
        "└┴┬├─┼ãÃ╚╔╩╦╠═╬¤ðÐÊËÈıÍÎÏ┘┌█▄¦Ì▀ÓßÔÒõÕµþÞÚÛÙýÝ¯´\u00ad±‗¾¶§÷¸°¨·¹³²■\u00a0"},
    {"cp852", 0x80, "ÇüéâäůćçłëŐőîŹÄĆÉĹĺôöĽľŚśÖÜŤťŁ×čáíóúĄąŽžĘę¬źČş«»░▒▓│┤ÁÂĚŞ╣║╗╝Żż┐"
        "└┴┬├─┼Ăă╚╔╩╦╠═╬¤đĐĎËďŇÍÎě┘┌█▄ŢŮ▀ÓßÔŃńňŠšŔÚŕŰýÝţ´\u00ad˝˛ˇ˘§÷¸°¨˙űŘř■\u00a0"},
    {"cp866", 0x80, "АБВГДЕЖЗИЙКЛМНОПРСТУФХЦЧШЩЪЫЬЭЮЯабвгдежзийклмноп░▒▓│┤╡╢╖╕╣║╗╝╜╛┐"
        "└┴┬├─┼╞╟╚╔╩╦╠═╬╧╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀рстуфхцчшщъыьэюяЁёЄєЇїЎў°∙·√№¤■\u00a0"},
    {"georgianps", 0x80, "€�‚ƒ„…†‡ˆ‰Š‹Œ����‘’“”•–—˜™š›œ��Ÿ\u00a0¡¢£¤¥¦§¨©ª«¬\u00ad®¯°±²³´µ¶·¸¹º»¼½¾¿"
        "აბგდევზჱთიკლმნჲოპჟრსტჳუფქღყშჩცძწჭხჴჯჰჵæçèéêëìíîïðñòóôõö÷øùúûüýþÿ"},
    {"georgianacademy", 0x80, "€�‚ƒ„…†‡ˆ‰Š‹Œ����‘’“”•–—˜™š›œ��Ÿ\u00a0¡¢£¤¥¦§¨©ª«¬\u00ad®¯°±²³´µ¶·¸¹º»¼½¾¿"
        "აბგდევზთიკლმნოპჟრსტუფქღყშჩცძწჭხჯჰჱჲჳჴჵჶçèéêëìíîïðñòóôõö÷øùúûüýþÿ"},
    {"geostd8", 0x80, "€�‚ƒ„…†‡ˆ‰Š‹Œ����‘’“”•–—˜™š›œ��Ÿ\u00a0¡¢£¤¥¦§¨©ª«¬\u00ad®¯°±²³´µ¶·¸¹º»¼½¾¿"
        "აბგდევზჱთიკლმნჲოპჟრსტჳუფქღყშჩცძწჭხჴჯჰჵ�����������������������№��"},
};
// Other names, spelled without punctuation and in small letters
static const char *const aliases[][2] = {
    {"iso88591", "cp1252"}, {"latin1", "cp1252"}, {"l1", "cp1252"}, {"windows1252", "cp1252"}, {"ansi", "cp1252"}, {"iso885911987", "cp1252"},
    {"latin2", "iso88592"}, {"l2", "iso88592"}, {"latin3", "iso88593"}, {"latin4", "iso88594"}, {"cyrillic", "iso88595"}, {"arabic", "iso88596"},
    {"greek", "iso88597"}, {"greek8", "iso88597"}, {"hebrew", "iso88598"}, {"iso88598i", "iso88598"}, {"iso88598e", "iso88598"}, {"logical", "iso88598"},
    {"iso88596i", "iso88596"}, {"iso88596e", "iso88596"}, {"iso88599", "cp1254"}, {"latin5", "cp1254"}, {"l5", "cp1254"}, {"latin6", "iso885910"},
    {"iso885911", "cp874"}, {"tis620", "cp874"}, {"tis62025330", "cp874"}, {"windows874", "cp874"}, {"dos874", "cp874"}, {"latin7", "iso885913"},
    {"latin8", "iso885914"}, {"latin9", "iso885915"}, {"latin0", "iso885915"}, {"latin10", "iso885916"}, {"koi8", "koi8r"}, {"koi8ru", "koi8u"},
    {"macintosh", "macroman"}, {"mac", "macroman"}, {"xmacroman", "macroman"}, {"xmaccyrillic", "maccyrillic"}, {"xmacukrainian", "maccyrillic"},
    {"ibm437", "cp437"}, {"437", "cp437"}, {"ibm850", "cp850"}, {"850", "cp850"}, {"ibm852", "cp852"}, {"852", "cp852"}, {"ibm866", "cp866"},
    {"866", "cp866"}, {"alt", "cp866"}, {"geostd", "geostd8"}, {"geo8", "geostd8"},
    {"csiso88595", "iso88595"}, {"cskoi8r", "koi8r"}, {"cswindows1251", "cp1251"}, {"csisolatin1", "cp1252"}, {"csisolatin2", "iso88592"}, {"csisolatin5", "cp1254"},
    // To iconv, always the widest member of the family
    {"shiftjis", "CP932"}, {"sjis", "CP932"}, {"xsjis", "CP932"}, {"cp932", "CP932"}, {"windows31j", "CP932"}, {"csshiftjis", "CP932"}, {"ms932", "CP932"}, {"mskanji", "CP932"},
    {"eucjp", "EUC-JP-MS"}, {"xeucjp", "EUC-JP-MS"}, {"ujis", "EUC-JP-MS"},
    {"euckr", "CP949"}, {"ksc56011987", "CP949"}, {"ksc5601", "CP949"}, {"cp949", "CP949"}, {"uhc", "CP949"}, {"windows949", "CP949"}, {"korean", "CP949"}, {"iso2022kr", "ISO-2022-KR"},
    {"gb2312", "GB18030"}, {"gbk", "GB18030"}, {"gb18030", "GB18030"}, {"gb231280", "GB18030"}, {"euccn", "GB18030"}, {"cp936", "GB18030"}, {"windows936", "GB18030"}, {"xgbk", "GB18030"}, {"chinese", "GB18030"},
    {"big5", "BIG5-HKSCS"}, {"big5hkscs", "BIG5-HKSCS"}, {"cp950", "CP950"}, {"xxbig5", "BIG5-HKSCS"}, {"cnbig5", "BIG5-HKSCS"}, {"euctw", "EUC-TW"},
};

static void normal_name(const char *s, char out[32]) {
    int n = 0;
    for (; s && *s && n < 31; s++) {
        char c = *s >= 'A' && *s <= 'Z' ? (char)(*s + 32) : *s;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out[n++] = c;
    }
    out[n] = 0;
    if (str_starts(out, "windows125") || str_starts(out, "xcp125") || str_starts(out, "ibm125")) { // cp1251 and the like
        char *d = strstr(out, "125");
        if (strlen(d) == 4) { char t[8]; snprintf(t, sizeof t, "cp%.4s", d); memcpy(out, t, 7); }
    }
}
static bool valid_utf8(const char *p, size_t n) {
    for (const char *end = p + n; p < end;) {
        const char *was = p;
        if (utf8_next(&p, end) == 0xFFFD && p - was == 1) return false;
    }
    return true;
}
static void add_utf8(const char *p, size_t n, Buf *out) {
    const char *end = p + n, *ok = p;
    while (p < end) {
        const char *was = p;
        if (utf8_next(&p, end) == 0xFFFD && p - was == 1) {
            buf_add(out, ok, (size_t)(was - ok));
            buf_utf8(out, 0xFFFD);
            ok = p;
        }
    }
    buf_add(out, ok, (size_t)(p - ok));
}
static void add_single(const Set *s, const u8 *p, size_t n, Buf *out) {
    const Set *low = s;
    for (int i = 0; i < COUNT(sets); i++) if (str_eq(sets[i].name, "cp1252")) low = &sets[i];
    u32 map[128];
    const char *l = low->chars, *c = s->chars;
    for (int i = 0; i < 128; i++) {
        if (i + 128 < s->first) map[i] = utf8_next(&l, l + 4);
        else map[i] = *c ? utf8_next(&c, c + strlen(c)) : 0xFFFD;
    }
    for (size_t i = 0; i < n; i++) {
        if (p[i] < 0x80) buf_ch(out, (char)p[i]);
        else buf_utf8(out, map[p[i] - 128]);
    }
}
static void add_utf16(const u8 *p, size_t n, int big, Buf *out) { // big: 1, 0, or -1 to find out
    if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) big = 1, p += 2, n -= 2;
    else if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) big = 0, p += 2, n -= 2;
    else if (big < 0) {
        size_t even = 0, odd = 0;
        for (size_t i = 0; i + 1 < n; i += 2) even += !p[i], odd += !p[i + 1];
        big = even >= odd;
    }
    u32 high = 0;
    for (size_t i = 0; i + 1 < n; i += 2) {
        u32 u = big ? (u32)p[i] << 8 | p[i + 1] : (u32)p[i + 1] << 8 | p[i];
        if (high && u >= 0xDC00 && u < 0xE000) { buf_utf8(out, 0x10000 + ((high - 0xD800) << 10) + (u - 0xDC00)); high = 0; continue; }
        if (high) buf_utf8(out, 0xFFFD);
        high = u >= 0xD800 && u < 0xDC00 ? u : 0;
        if (!high) buf_utf8(out, u); // a lone low half becomes U+FFFD there
    }
    if (high || n % 2) buf_utf8(out, 0xFFFD);
}
static void add_utf32(const u8 *p, size_t n, int big, Buf *out) {
    if (n >= 4 && !p[0] && !p[1] && p[2] == 0xFE && p[3] == 0xFF) big = 1, p += 4, n -= 4;
    else if (n >= 4 && p[0] == 0xFF && p[1] == 0xFE && !p[2] && !p[3]) big = 0, p += 4, n -= 4;
    else if (big < 0) big = n < 4 || !p[0];
    for (size_t i = 0; i + 3 < n; i += 4) {
        u32 c = big ? (u32)p[i] << 24 | (u32)p[i + 1] << 16 | (u32)p[i + 2] << 8 | p[i + 3]
                    : (u32)p[i + 3] << 24 | (u32)p[i + 2] << 16 | (u32)p[i + 1] << 8 | p[i];
        buf_utf8(out, c);
    }
}
static int b64_value(int c) {
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
}
static void add_utf7(const u8 *p, size_t n, Buf *out) {
    Buf wide = {0};
    for (size_t i = 0; i < n;) {
        if (p[i] != '+') { if (p[i] < 0x80) buf_ch(out, (char)p[i]); else buf_utf8(out, 0xFFFD); i++; continue; }
        if (++i < n && p[i] == '-') { buf_ch(out, '+'); i++; continue; }
        u32 bits = 0;
        int have = 0, v;
        wide.n = 0;
        for (; i < n && (v = b64_value(p[i])) >= 0; i++) {
            bits = bits << 6 | (u32)v;
            if ((have += 6) >= 8) have -= 8, buf_ch(&wide, (char)(bits >> have));
        }
        if (i < n && p[i] == '-') i++;
        if (wide.n >= 2) add_utf16((const u8 *)wide.p, wide.n & ~(size_t)1, 1, out);
    }
    buf_free(&wide);
}

// ── Through iconv ───────────────────────────────────────────────
static Conv kept[] = {{"GB18030"}, {"BIG5-HKSCS"}, {"CP950"}, {"CP932"}, {"EUC-JP-MS"}, {"EUC-JP"}, {"CP949"}, {"ISO-2022-KR"}, {"EUC-TW"}, {"JOHAB"}, {"TCVN"}, {"KOI8-T"}, {"VISCII"}, {"ISO-2022-CN"}, {"IBM037"}, {"IBM500"}, {"IBM1047"}};
static bool boxed;
void charset_box_init(void) { conv_keep(kept, COUNT(kept), "UTF-8"); boxed = true; }
static bool add_iconv(const char *name, const char *p, size_t n, Buf *out) {
    iconv_t cd = boxed ? conv_kept(kept, COUNT(kept), name) : iconv_open("UTF-8", name);
    if (cd == (iconv_t)-1) return false;
    char *in = (char *)p, tmp[4096];
    while (n) {
        char *o = tmp;
        size_t left = sizeof tmp, before = n;
        size_t r = iconv(cd, &in, &n, &o, &left);
        buf_add(out, tmp, sizeof tmp - left);
        if (r != (size_t)-1) break;
        if (left > sizeof tmp - 16 && n == before) { // stuck: damaged, or cut off in the middle
            if ((u8)*in >= 0x20 || *in == 0x1B) buf_utf8(out, 0xFFFD);
            in++, n--;
            iconv(cd, NULL, NULL, NULL, NULL);
        }
    }
    char *o = tmp;
    size_t left = sizeof tmp;
    iconv(cd, NULL, NULL, &o, &left);
    buf_add(out, tmp, sizeof tmp - left);
    if (!boxed) iconv_close(cd);
    return true;
}
// ISO-2022-JP becomes EUC first, so that the vendors' extra characters work too
static bool add_jis(const u8 *p, size_t n, Buf *out) {
    Buf euc = {0};
    int mode = 0; // 0 ASCII, 1 two bytes, 2 kana, 3 the second plane
    for (size_t i = 0; i < n;) {
        if (p[i] == 0x1B && i + 2 < n) {
            if (p[i + 1] == '$' && p[i + 2] == '(' && i + 3 < n) { mode = p[i + 3] == 'D' ? 3 : 1; i += 4; continue; }
            if (p[i + 1] == '$') { mode = 1; i += 3; continue; }
            if (p[i + 1] == '(') { mode = p[i + 2] == 'I' ? 2 : 0; i += 3; continue; }
        }
        if (p[i] == 0x0E) { mode = 2; i++; continue; }
        if (p[i] == 0x0F) { mode = 0; i++; continue; }
        if (p[i] == '\n') mode = 0;
        if (p[i] <= 0x20 || p[i] >= 0x7F || !mode) { buf_ch(&euc, (char)p[i++]); continue; }
        if (mode == 2) { buf_ch(&euc, (char)0x8E); buf_ch(&euc, (char)(p[i++] | 0x80)); continue; }
        if (i + 1 >= n) break;
        if (mode == 3) buf_ch(&euc, (char)0x8F);
        buf_ch(&euc, (char)(p[i] | 0x80));
        buf_ch(&euc, (char)(p[i + 1] | 0x80));
        i += 2;
    }
    bool ok = !euc.n || add_iconv("EUC-JP-MS", euc.p, euc.n, out) || add_iconv("EUC-JP", euc.p, euc.n, out);
    buf_free(&euc);
    return ok;
}
static bool add_hz(const u8 *p, size_t n, Buf *out) {
    Buf gb = {0};
    bool two = false;
    for (size_t i = 0; i < n;) {
        if (p[i] == '~' && i + 1 < n && strchr("{}~\n", p[i + 1]) && p[i + 1]) {
            if (p[i + 1] == '~') buf_ch(&gb, '~');
            else if (p[i + 1] != '\n') two = p[i + 1] == '{';
            i += 2;
        } else if (two && p[i] > 0x20 && i + 1 < n) {
            buf_ch(&gb, (char)(p[i] | 0x80));
            buf_ch(&gb, (char)(p[i + 1] | 0x80));
            i += 2;
        } else buf_ch(&gb, (char)p[i++]);
    }
    bool ok = !gb.n || add_iconv("GB18030", gb.p, gb.n, out);
    buf_free(&gb);
    return ok;
}

static const Set *find_set(const char *name) {
    for (int i = 0; i < COUNT(sets); i++) if (str_eq(sets[i].name, name)) return &sets[i];
    return NULL;
}
const char *charset_guess_cyrillic(const void *data, size_t n) {
    // The ten letters that make up most of every Russian, Ukrainian and Bulgarian text, small: о е а и н т с р в л
    static const char win[] = "\xEE\xE5\xE0\xE8\xED\xF2\xF1\xF0\xE2\xEB", koi[] = "\xCF\xC5\xC1\xC9\xCE\xD4\xD3\xD2\xD7\xCC";
    const u8 *p = data;
    size_t high = 0, whole = 0, in_win = 0, in_koi = 0;
    for (size_t i = 0; i < n;) {
        if (p[i] < 0xC0 && !(p[i] >= 'A' && p[i] <= 'Z') && !(p[i] >= 'a' && p[i] <= 'z')) { i++; continue; }
        const size_t from = i;
        size_t up = 0;
        for (; i < n && (p[i] >= 0xC0 || (p[i] >= 'A' && p[i] <= 'Z') || (p[i] >= 'a' && p[i] <= 'z')); i++) if (p[i] >= 0xC0) {
            up++;
            in_win += memchr(win, p[i], 10) != NULL, in_koi += memchr(koi, p[i], 10) != NULL;
        }
        high += up;
        if (up == i - from && up > 1) whole += up; // a word with none of our letters in it. In the languages of Latin 1 there is hardly one
    }
    if (high < 5 || whole * 10 < high * 8) return NULL;
    const size_t best = MAX(in_win, in_koi);
    return best * 100 < high * 48 ? NULL : in_koi > in_win ? "koi8r" : "cp1251"; // Greek, Hebrew and Arabic letters lie there as well, but others of them are frequent
}
static void add_unlabelled(const char *p, size_t n, Buf *out) {
    const char *name = charset_guess_cyrillic(p, n);
    add_single(find_set(name ? name : "cp1252"), (const u8 *)p, n, out);
}
static void guess(const char *p, size_t n, Buf *out) {
    if (memmem(p, n, "\x1B$B", 3) && add_jis((const u8 *)p, n, out)) return;
    if (valid_utf8(p, n)) add_utf8(p, n, out);
    else add_unlabelled(p, n, out);
}

// Cyrillic words are written with high bytes alone; in the others an accented letter stands among plain ones
const char *charset_likely(const void *data, size_t n) {
    const u8 *p = data;
    if (valid_utf8(data, n)) return "utf-8";
    size_t words = 0, single = 0;
    for (size_t i = 0, run = 0; i <= n; i++) {
        if (i < n && (p[i] >= 0xC0 || p[i] == 0xA8 || p[i] == 0xB8)) { run++; continue; }
        if (run > 2) words += run; else single += run;
        run = 0;
    }
    return words > single ? "cp1251" : "cp1252";
}

bool charset_to_utf8(const char *charset, const void *data, size_t n, Buf *out) {
    char name[32];
    const char *p = data;
    const u8 *u = data;
    if (!out->p) buf_add(out, "", 0); // never a NULL text, even for nothing
    normal_name(charset, name);
    if (n >= 3 && !memcmp(p, "\xEF\xBB\xBF", 3)) { add_utf8(p + 3, n - 3, out); return true; } // says so itself
    if (str_eq(name, "utf8") || str_eq(name, "unicode11utf8") || str_eq(name, "xunicode20utf8") || str_eq(name, "utf8mb4") || str_eq(name, "cp65001")) {
        if (valid_utf8(p, n)) { buf_add(out, p, n); return true; }
        // One stray byte is damage; mostly strays means the label is wrong
        size_t good = 0, bad = 0;
        for (const char *s = p, *end = p + n; s < end;) {
            const char *was = s;
            u32 c = utf8_next(&s, end);
            if (c == 0xFFFD && s - was == 1) bad++;
            else if (c >= 0x80) good++;
        }
        if (good) add_utf8(p, n, out);
        else if (bad) add_unlabelled(p, n, out);
        return true;
    }
    if (str_eq(name, "usascii") || str_eq(name, "ascii") || str_starts(name, "ansix34") || str_eq(name, "iso646us") || str_eq(name, "us")) {
        guess(p, n, out);
        return true;
    }
    if (str_eq(name, "utf16") || str_eq(name, "ucs2") || str_eq(name, "unicode") || str_eq(name, "iso10646ucs2")) { add_utf16(u, n, -1, out); return true; }
    if (str_eq(name, "utf16be") || str_eq(name, "utf16le")) { add_utf16(u, n, name[5] == 'b', out); return true; }
    if (str_eq(name, "utf32") || str_eq(name, "ucs4")) { add_utf32(u, n, -1, out); return true; }
    if (str_eq(name, "utf32be") || str_eq(name, "utf32le")) { add_utf32(u, n, name[5] == 'b', out); return true; }
    if (str_eq(name, "utf7") || str_eq(name, "unicode11utf7")) { add_utf7(u, n, out); return true; }
    if ((str_starts(name, "iso2022jp") || str_eq(name, "csiso2022jp") || str_eq(name, "cp50220") || str_eq(name, "cp50221") || str_eq(name, "jis")) && add_jis(u, n, out)) return true;
    if (str_starts(name, "hzgb2312") || str_eq(name, "hz")) if (add_hz(u, n, out)) return true;
    const char *real = name;
    for (int i = 0; i < COUNT(aliases); i++) if (str_eq(aliases[i][0], name)) real = aliases[i][1];
    const Set *s = find_set(real);
    if (s) { add_single(s, u, n, out); return true; }
    if (real != name && add_iconv(real, p, n, out)) return true;
    // Whatever else libc knows; a slash would let the name pick options
    if (*name && real == name && strlen(charset) < 40 && !strchr(charset, '/') && add_iconv(charset, p, n, out)) return true;
    guess(p, n, out);
    return false;
}

// ── Guessing with care ──────────────────────────────────────────
// Names and addresses of a file that does not say how it was written. Every set is tried, and what comes out is held against the
// languages it was made for: how often a letter stands there, small letters before large ones, letters of two scripts in one word,
// signs where a letter should be. The likeliest counts, and it is sure only when it is far likelier than every other that reads differently
typedef struct { const char *letters; bool alone; } Tongue; // small letters, the frequent ones first. alone: it has nothing to do with a to z; else only the letters that are not among those
static const char LATIN_REST[] = "áàâäãåāăąæçćčďđéèêëēėęěğģíìîïīįķłľļĺñńňņóòôöõőøœŕřßśšşșťţțúùûüūůűųýÿźžżıðþ";
static const Tongue tongues[] = {
    {"üöäßé"}, {"éèçàêëôîâïûüœù"}, {"áéíóñúü"}, {"ãçáéóíêõâôú"}, {"øåæöäéü"}, {"áíóðöéþúýæ"}, {"àèòéùì"}, {"łęąóżśćńź"}, {"íáéýřčžšěůúťďňóäľôĺŕ"}, {"áéíöőóüúű"}, {"čšžćđ"}, {"ăîşţâșț"}, {"ışğüöçâî"}, {"āšėīžčūąļēęķņģįųõäöü"},
    {"оеаинтсрвлкмдпуяыьгзбчйхжшюцщэфъёіїєґўјљњћђџѓќѕ", true}, {"αοιετσνηυρπκμλςίόάέήωδγύχθφώβξζψϊϋΐΰ", true}, {"აიეოსრბმნდლვთგუკხცშქყწჩძჭპფტზჯღჟჰჱჲჳჴჵჶ", true},
    {"יוהלאמרתבשנחקדכעםפגזטצסןךףץ", true}, {"ايلنمرتبوعدسهحكفقجشطصخزضثذغظءأةىئإآؤپچژگکی", true},
    {"านรอก\u0e48\u0e49เ\u0e34งม\u0e35\u0e31ยลวดทสตะปบ\u0e38คหแ\u0e4cจพช\u0e39ข\u0e37\u0e32ใไโ\u0e36ผธศถณษซฟฉภญฐฝฮฏฎฌฆฬ\u0e47\u0e4a\u0e4b\u0e33", true}};
enum { WEST = 0x7F, CENTRAL = 0xF80, TURKISH = 1 << 12, BALTIC = 1 << 13, CYRILLIC = 1 << 14, GREEK = 1 << 15, GEORGIAN = 1 << 16, HEBREW = 1 << 17, ARABIC = 1 << 18, THAI = 1 << 19 }; // places in the list above
// Two bytes to a sign: in what frequent names consist of, and up to which first byte the usual ones reach
static const char JAPANESE[] = "田中山本佐藤鈴木高橋伊渡辺村小林加吉松井口上野原川岡島清水森池内大石前後長谷部近坂今西東南北三浦金子太郎一二美恵智和真由裕健博正明幸夫男雄介直樹彦治隆久義弘株式会社京都市区県町",
    KOREAN[] = "김이박최정강조윤장임한오서신권황안송류전홍고문양손배백허유남심노하곽성차주우구민진지현수영준호은경미희연상재동철선혜원기대태인석용훈순자광종일규승창병환복명옥숙길봉근시회사식",
    SIMPLE[] = "王李张刘陈杨黄赵吴周徐孙马朱胡郭何高林罗郑梁谢宋唐许韩冯邓曹彭曾肖田董袁潘于蒋蔡余杜叶程苏魏吕丁任沈姚卢姜崔钟谭陆汪范金石廖贾夏韦付方白邹孟熊秦邱江尹薛段雷侯龙史陶黎贺顾毛郝龚邵万钱严武戴莫孔向汤伟芳娜敏静丽强磊军洋勇艳杰娟涛明超秀兰霞平刚桂英华文建国红玉春海小晓东志新永生中大山天北京市省区路号公司有限",
    FULL[] = "陳林黃張李王吳劉蔡楊許鄭謝郭洪曾邱廖賴周徐蘇葉莊呂江何蕭羅高簡朱鍾施游詹沈彭胡余盧潘顏梁趙柯翁魏方孫戴范歐宋鄧杜侯曹薛丁卓馬董唐藍石蔣田康鄒白尤韓龔嚴袁志明俊傑建宏家豪淑芬惠美雅婷怡君玉文華秀英台北市中正路號公司有限大小子";
typedef struct { const char *set; int tongues; float before; const char *common; u8 from, to; } Way; // before: how likely it is, before one has looked
static const Way ways[] = {
    {"cp1252", WEST, 3}, {"cp1250", CENTRAL, 1}, {"iso88592", CENTRAL, -.5f}, {"cp852", CENTRAL, -2.5f}, {"cp1251", CYRILLIC, 1}, {"koi8r", CYRILLIC, 0}, {"koi8u", CYRILLIC, -.5f}, {"cp866", CYRILLIC, -.5f},
    {"iso88595", CYRILLIC, -1}, {"maccyrillic", CYRILLIC, -2}, {"cp1253", GREEK, .5f}, {"iso88597", GREEK, -.5f}, {"cp1254", TURKISH, .5f}, {"cp1257", BALTIC, .5f}, {"cp1255", HEBREW, 0}, {"cp1256", ARABIC, 0},
    {"cp874", THAI, 0}, {"geostd8", GEORGIAN, 0}, {"georgianacademy", GEORGIAN, 0}, {"georgianps", GEORGIAN, -.5f}, {"cp850", WEST, -2.5f}, {"macroman", WEST, -3},
    {"shiftjis", 0, 0, JAPANESE, 0x88, 0x97}, {"eucjp", 0, -.5f, JAPANESE, 0xB0, 0xCF}, {"euckr", 0, 0, KOREAN, 0xB0, 0xC8}, {"gb18030", 0, 0, SIMPLE, 0xB0, 0xD7}, {"big5", 0, 0, FULL, 0xA4, 0xC6}};

static int place_in(const char *list, u32 c, int *n) { // which one it is, -1; n: how many there are
    int at = -1;
    *n = 0;
    for (const char *p = list, *end = p + strlen(p); p < end; ++*n) if (utf8_next(&p, end) == c) at = *n;
    return at;
}
static bool in_list(const char *list, u32 c) { int n; return place_in(list, c, &n) >= 0; }
static bool plain_letter(u32 c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static double told_by(const Tongue *t, const char *p, size_t n) { // the logarithm of how likely this is as a text of that language
    double sum = 0, all = 0, odds[128] = {0};
    int count;
    place_in(t->letters, 0, &count);
    count = MIN(count, (int)COUNT(odds));
    for (int i = 0; i < count; i++) all += 1.0 / (i + 2);
    for (int i = 0; i < count; i++) odds[i] = log(1.0 / (i + 2) / all);
    enum { NOTHING, PLAIN, SMALL, LARGE } before = NOTHING, now;
    bool high = false; // the letter before was one of these, not of a to z
    for (const char *end = p + n; p < end; before = now) {
        const u32 c = utf8_next(&p, end), low = c == 0x130 ? 'i' : cp_lower(c);
        if (c < 0x80) {
            now = plain_letter(c) ? PLAIN : NOTHING;
            if (t->alone && now == PLAIN && high) sum -= 4;
            else if (now == PLAIN && before == SMALL && low != c) sum -= 3;
            high = false;
            continue;
        }
        int none;
        const int at = place_in(t->letters, low, &none);
        const bool letter = at >= 0 || (c == 0x130 && in_list(t->letters, 0x131));
        if (c == 0xF1 && !(p < end && ((u8)*p >= 0x80 || strchr("aeiou", *p)))) sum -= 4; // Peña, but never Kamiñski
        if (at >= 0) sum += odds[at];
        else if (letter) sum += odds[0];
        else if (!t->alone && in_list(LATIN_REST, low)) sum -= 7.5;
        else if (c == 0xFFFD) sum -= 14;
        else if (c == 0x2019 && before != NOTHING) sum -= 3;
        else if (in_list("«»–—“”‘’„…№°´·©®\u00a0", c) && !(before != NOTHING && p < end && ((u8)*p >= 0x80 || plain_letter((u8)*p)))) sum -= 4; // not in the middle of a word
        else sum -= 8.5;
        now = !letter ? NOTHING : low != c ? LARGE : SMALL;
        if (letter && t->alone && before == PLAIN) sum -= 4;
        if (letter && !t->alone && high) sum -= 2;
        if (now == LARGE && (before == SMALL || (before == PLAIN && plain_letter((u8)p[-3]) && p[-3] >= 'a'))) sum -= 5;
        if (now == SMALL && before == NOTHING && cp_lower(c - 32) == c) sum -= 1; // names begin with a large one, where there are any
        high = letter;
    }
    return sum;
}
static double told_wide(const Way *w, const u8 *b, size_t n, const char *p, size_t len) { // b as it stands in the file, p as this set reads it
    double sum = 0;
    const char *end = p + len;
    for (size_t i = 0; i < n && p < end;) {
        if (b[i] < 0x80) { i++; utf8_next(&p, end); continue; }
        const u32 c = utf8_next(&p, end);
        const bool kana = str_eq(w->set, "shiftjis") && b[i] >= 0xA1 && b[i] <= 0xDF;
        const size_t takes = kana ? 1 : str_eq(w->set, "eucjp") && b[i] == 0x8F ? 3 : str_eq(w->set, "gb18030") && i + 1 < n && b[i + 1] >= '0' && b[i + 1] <= '9' ? 4 : 2;
        if (c == 0xFFFD) { sum -= 14; i++; continue; }
        if (kana) sum -= 6;
        else if (in_list(w->common, c)) sum -= 4.6;
        else if (c >= 0x3041 && c <= 0x30FC) sum -= w->common == JAPANESE ? 4.4 : 9;
        else if (b[i] >= w->from && b[i] <= w->to) sum -= w->common == KOREAN ? 6.8 : 7.6;
        else sum -= takes > 2 ? 14 : 10.5;
        i += takes;
    }
    return sum;
}
const char *charset_way(int i) { return i >= 0 && i < COUNT(ways) ? ways[i].set : NULL; }
_Static_assert(COUNT(ways) < 32);
void charset_words_add(CharsetWords *w, const char *p, size_t n) { // each once: a name stands in N and in FN, a street in twenty cards, and that says it no better
    enum { ENOUGH = 1 << 15 };
    if (str_eq(charset_likely(p, n), "utf-8")) { for (size_t i = 0; i < n && !w->others; i++) w->others = (u8)p[i] >= 0x80; return; }
    for (size_t at = 0, k; at < n && w->all.n < ENOUGH; at += k + 1) { // what parts them is no second byte of any set
        for (k = 0; at + k < n && !strchr(" ,;\t\"\r\n", p[at + k]); k++) {}
        const u64 h = hash_bytes(p + at, k, 1);
        bool known = !k || str_eq(charset_likely(p + at, k), "utf-8");
        for (int i = 0; i < w->seen.n && !known; i++) known = w->seen.v[i] == h;
        if (!known) vec_push(&w->seen, h), buf_add(&w->all, p + at, k), buf_ch(&w->all, '\n');
    }
}
const char *charset_of_words(CharsetWords *w, u32 only, bool *sure) {
    *sure = true;
    const char *is = w->all.n ? charset_guess(w->all.p, w->all.n, w->others, only, sure) : "utf-8";
    buf_free(&w->all), vec_free(&w->seen);
    return is;
}
const char *charset_guess(const void *data, size_t n, bool others, u32 only, bool *sure) {
    enum { MOST = 1 << 15, FAR = 3 }; // far: some fifty times as likely as the next
    Buf best = {0};
    const char *name = "cp1252", *p = data;
    double top = -INFINITY, next = -INFINITY;
    size_t high = 0, letters = 0, strays = 0;
    n = MIN(n, (size_t)MOST);
    for (const char *s = p, *end = p + n; s < end;) { // damaged UTF-8 is still UTF-8
        const char *was = s;
        const u32 c = utf8_next(&s, end);
        if (c >= 0x80) high++;
        if (c == 0xFFFD && s - was == 1) strays++; else letters += c >= 0x80;
    }
    *sure = true;
    if (!high) return "utf-8";
    if (others ? letters > strays : letters >= 4 && letters >= 4 * strays) return "utf-8";
    if (memmem(p, n, "\x1B$", 2)) return "iso-2022-jp";
    for (int i = 0; i < COUNT(ways); i++) {
        const Way *w = &ways[i];
        if (only && !(only & 1u << i)) continue;
        Buf t = {0};
        charset_to_utf8(w->set, p, n, &t);
        double is = -INFINITY;
        for (int k = 0; k < COUNT(tongues); k++) if (w->tongues & 1 << k) is = MAX(is, told_by(&tongues[k], t.p, t.n));
        if (w->common) is = told_wide(w, data, n, t.p, t.n);
        is += w->before;
        const bool same = best.p && t.n == best.n && !memcmp(t.p, best.p, t.n); // it does not matter which of the two it is
        if (is > top) {
            if (!same) next = top;
            top = is, name = w->set;
            Buf old = best;
            best = t, t = old;
        } else if (!same) next = MAX(next, is);
        buf_free(&t);
    }
    buf_free(&best);
    *sure = top - next >= FAR && top > -7.5 * (double)high;
    return name;
}
