#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "octant_edit.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>

#ifndef _WIN32
  #include <unistd.h>
  #include <termios.h>
  #include <signal.h>
  #include <sys/ioctl.h>
  #include <sys/select.h>
#endif

/* ---------------------------------------------------------------------------
 * Multilingual IME Keyboard Layouts (EN / FA ISIRI-9147 / AR 101 / RU JCUKEN)
 * --------------------------------------------------------------------------- */

const char *oct_ed_layout_name(OctEdLayout l) {
    switch (l) {
        case OCT_ED_LAYOUT_EN: return "EN";
        case OCT_ED_LAYOUT_FA: return "FA";
        case OCT_ED_LAYOUT_AR: return "AR";
        case OCT_ED_LAYOUT_RU: return "RU";
        default:               return "EN";
    }
}

bool oct_ed_layout_is_rtl(OctEdLayout l) {
    return (l == OCT_ED_LAYOUT_FA || l == OCT_ED_LAYOUT_AR);
}

OctEdLayout oct_ed_parse_layout(const char *s) {
    if (!s || !s[0]) return OCT_ED_LAYOUT_EN;
    if (oct_str_eq_ci(s, "fa") || oct_str_eq_ci(s, "ir") || oct_str_eq_ci(s, "persian"))
        return OCT_ED_LAYOUT_FA;
    if (oct_str_eq_ci(s, "ar") || oct_str_eq_ci(s, "arabic"))
        return OCT_ED_LAYOUT_AR;
    if (oct_str_eq_ci(s, "ru") || oct_str_eq_ci(s, "russian"))
        return OCT_ED_LAYOUT_RU;
    return OCT_ED_LAYOUT_EN;
}

int oct_ed_map_ascii_to_layout(OctEdLayout layout, unsigned char ch, char out[16]) {
    if (layout == OCT_ED_LAYOUT_EN || ch < 0x20 || ch > 0x7E) {
        out[0] = (char)ch;
        out[1] = '\0';
        return 1;
    }

    uint32_t cp1 = 0, cp2 = 0;

    if (layout == OCT_ED_LAYOUT_FA) {
        /* Standard Persian ISIRI 9147 Keyboard Layout */
        switch (ch) {
            /* Digits row */
            case '`': cp1 = 0x200Du; break; /* ZWJ */
            case '~': cp1 = 0x00F7u; break; /* ÷ */
            case '1': cp1 = 0x06F1u; break; /* ۱ */
            case '2': cp1 = 0x06F2u; break; /* ۲ */
            case '3': cp1 = 0x06F3u; break; /* ۳ */
            case '4': cp1 = 0x06F4u; break; /* ۴ */
            case '5': cp1 = 0x06F5u; break; /* ۵ */
            case '6': cp1 = 0x06F6u; break; /* ۶ */
            case '7': cp1 = 0x06F7u; break; /* ۷ */
            case '8': cp1 = 0x06F8u; break; /* ۸ */
            case '9': cp1 = 0x06F9u; break; /* ۹ */
            case '0': cp1 = 0x06F0u; break; /* ۰ */
            case '-': cp1 = '-';     break;
            case '=': cp1 = '=';     break;
            case '!': cp1 = '!';     break;
            case '@': cp1 = 0x066Cu; break; /* ٬ thousands separator */
            case '#': cp1 = 0x066Bu; break; /* ٫ decimal separator */
            case '$': cp1 = 0xFDFCu; break; /* ﷼ Rial */
            case '%': cp1 = 0x066Au; break; /* ٪ Persian percent */
            case '^': cp1 = 0x00D7u; break; /* × */
            case '&': cp1 = 0x060Cu; break; /* ، Persian comma */
            case '*': cp1 = '*';     break;
            case '(': cp1 = ')';     break; /* Paired RTL brackets */
            case ')': cp1 = '(';     break;
            case '_': cp1 = 0x0640u; break; /* ـ Tatweel */
            case '+': cp1 = '+';     break;

            /* Top letter row */
            case 'q': cp1 = 0x0636u; break; /* ض */
            case 'w': cp1 = 0x0635u; break; /* ص */
            case 'e': cp1 = 0x062Bu; break; /* ث */
            case 'r': cp1 = 0x0642u; break; /* ق */
            case 't': cp1 = 0x0641u; break; /* ف */
            case 'y': cp1 = 0x063Au; break; /* غ */
            case 'u': cp1 = 0x0639u; break; /* ع */
            case 'i': cp1 = 0x0647u; break; /* ه */
            case 'o': cp1 = 0x062Eu; break; /* خ */
            case 'p': cp1 = 0x062Du; break; /* ح */
            case '[': cp1 = 0x062Cu; break; /* ج */
            case ']': cp1 = 0x0686u; break; /* چ */
            case '\\': cp1 = '\\';   break;

            case 'Q': cp1 = 0x0652u; break; /* ْ sukun */
            case 'W': cp1 = 0x064Cu; break; /* ٌ dammatan */
            case 'E': cp1 = 0x064Du; break; /* ٍ kasratan */
            case 'R': cp1 = 0x064Bu; break; /* ً fathatan */
            case 'T': cp1 = 0x064Fu; break; /* ُ damma */
            case 'Y': cp1 = 0x0650u; break; /* ِ kasra */
            case 'U': cp1 = 0x064Eu; break; /* َ fatha */
            case 'I': cp1 = 0x0651u; break; /* ّ shadda */
            case 'O': cp1 = ']';     break;
            case 'P': cp1 = '[';     break;
            case '{': cp1 = '}';     break;
            case '}': cp1 = '{';     break;
            case '|': cp1 = '|';     break;

            /* Home letter row */
            case 'a': cp1 = 0x0634u; break; /* ش */
            case 's': cp1 = 0x0633u; break; /* س */
            case 'd': cp1 = 0x06CCu; break; /* ی */
            case 'f': cp1 = 0x0628u; break; /* ب */
            case 'g': cp1 = 0x0644u; break; /* ل */
            case 'h': cp1 = 0x0627u; break; /* ا */
            case 'j': cp1 = 0x062Au; break; /* ت */
            case 'k': cp1 = 0x0646u; break; /* ن */
            case 'l': cp1 = 0x0645u; break; /* م */
            case ';': cp1 = 0x06A9u; break; /* ک */
            case '\'': cp1 = 0x06AFu; break; /* گ */

            case 'A': cp1 = 0x0624u; break; /* ؤ */
            case 'S': cp1 = 0x0626u; break; /* ئ */
            case 'D': cp1 = 0x064Au; break; /* ي */
            case 'F': cp1 = 0x0625u; break; /* إ */
            case 'G': cp1 = 0x0623u; break; /* أ */
            case 'H': cp1 = 0x0622u; break; /* آ */
            case 'J': cp1 = 0x0629u; break; /* ة */
            case 'K': cp1 = 0x00BBu; break; /* » */
            case 'L': cp1 = 0x00ABu; break; /* « */
            case ':': cp1 = ':';     break;
            case '"': cp1 = 0x061Bu; break; /* ؛ */

            /* Bottom letter row */
            case 'z': cp1 = 0x0638u; break; /* ظ */
            case 'x': cp1 = 0x0637u; break; /* ط */
            case 'c': cp1 = 0x0632u; break; /* ز */
            case 'v': cp1 = 0x0631u; break; /* ر */
            case 'b': cp1 = 0x0630u; break; /* ذ */
            case 'n': cp1 = 0x062Fu; break; /* د */
            case 'm': cp1 = 0x067Eu; break; /* پ */
            case ',': cp1 = 0x0648u; break; /* و */
            case '.': cp1 = '.';     break;
            case '/': cp1 = '/';     break;

            case 'Z': cp1 = 0x0643u; break; /* ك */
            case 'X': cp1 = 0x0653u; break; /* ٓ madda above */
            case 'C': cp1 = 0x0698u; break; /* ژ */
            case 'V': cp1 = 0x0670u; break; /* ٰ superscript alef */
            case 'B': cp1 = 0x200Cu; break; /* ZWNJ (نیم‌فاصله) */
            case 'N': cp1 = 0x0654u; break; /* ٔ hamza above */
            case 'M': cp1 = 0x0621u; break; /* ء */
            case '<': cp1 = '>';     break;
            case '>': cp1 = '<';     break;
            case '?': cp1 = 0x061Fu; break; /* ؟ */

            default: cp1 = ch; break;
        }
    } else if (layout == OCT_ED_LAYOUT_AR) {
        /* Standard Arabic 101 Keyboard Layout */
        switch (ch) {
            case '`': cp1 = 0x0630u; break; /* ذ */
            case '~': cp1 = 0x0651u; break; /* ّ */
            case 'q': cp1 = 0x0636u; break; /* ض */
            case 'w': cp1 = 0x0635u; break; /* ص */
            case 'e': cp1 = 0x062Bu; break; /* ث */
            case 'r': cp1 = 0x0642u; break; /* ق */
            case 't': cp1 = 0x0641u; break; /* ف */
            case 'y': cp1 = 0x063Au; break; /* غ */
            case 'u': cp1 = 0x0639u; break; /* ع */
            case 'i': cp1 = 0x0647u; break; /* ه */
            case 'o': cp1 = 0x062Eu; break; /* خ */
            case 'p': cp1 = 0x062Du; break; /* ح */
            case '[': cp1 = 0x062Cu; break; /* ج */
            case ']': cp1 = 0x062Fu; break; /* د */
            case 'a': cp1 = 0x0634u; break; /* ش */
            case 's': cp1 = 0x0633u; break; /* س */
            case 'd': cp1 = 0x064Au; break; /* ي */
            case 'f': cp1 = 0x0628u; break; /* ب */
            case 'g': cp1 = 0x0644u; break; /* ل */
            case 'h': cp1 = 0x0627u; break; /* ا */
            case 'j': cp1 = 0x062Au; break; /* ت */
            case 'k': cp1 = 0x0646u; break; /* ن */
            case 'l': cp1 = 0x0645u; break; /* م */
            case ';': cp1 = 0x0643u; break; /* ك */
            case '\'': cp1 = 0x0637u; break; /* ط */
            case 'z': cp1 = 0x0626u; break; /* ئ */
            case 'x': cp1 = 0x0621u; break; /* ء */
            case 'c': cp1 = 0x0624u; break; /* ؤ */
            case 'v': cp1 = 0x0631u; break; /* ر */
            case 'b': cp1 = 0x0644u; cp2 = 0x0627u; break; /* لا */
            case 'n': cp1 = 0x0649u; break; /* ى */
            case 'm': cp1 = 0x0629u; break; /* ة */
            case ',': cp1 = 0x0648u; break; /* و */
            case '.': cp1 = 0x0632u; break; /* ز */
            case '/': cp1 = 0x0638u; break; /* ظ */

            case 'Q': cp1 = 0x064Eu; break; /* َ */
            case 'W': cp1 = 0x064Bu; break; /* ً */
            case 'E': cp1 = 0x064Fu; break; /* ُ */
            case 'R': cp1 = 0x064Cu; break; /* ٌ */
            case 'T': cp1 = 0x0644u; cp2 = 0x0625u; break; /* لإ */
            case 'Y': cp1 = 0x0625u; break; /* إ */
            case 'A': cp1 = 0x0650u; break; /* ِ */
            case 'S': cp1 = 0x064Du; break; /* ٍ */
            case 'G': cp1 = 0x0644u; cp2 = 0x0623u; break; /* لأ */
            case 'H': cp1 = 0x0623u; break; /* أ */
            case 'J': cp1 = 0x0640u; break; /* ـ */
            case 'K': cp1 = 0x060Cu; break; /* ، */
            case 'B': cp1 = 0x0644u; cp2 = 0x0622u; break; /* لآ */
            case 'N': cp1 = 0x0622u; break; /* آ */
            case 'X': cp1 = 0x0652u; break; /* ْ */
            case '?': cp1 = 0x061Fu; break; /* ؟ */
            case '(': cp1 = ')';     break;
            case ')': cp1 = '(';     break;
            default:  cp1 = ch;      break;
        }
    } else if (layout == OCT_ED_LAYOUT_RU) {
        /* Russian JCUKEN */
        switch (ch) {
            case '`': cp1 = 0x0451u; break; case '~': cp1 = 0x0401u; break;
            case 'q': cp1 = 0x0439u; break; case 'Q': cp1 = 0x0419u; break;
            case 'w': cp1 = 0x0446u; break; case 'W': cp1 = 0x0426u; break;
            case 'e': cp1 = 0x0443u; break; case 'E': cp1 = 0x0423u; break;
            case 'r': cp1 = 0x043Au; break; case 'R': cp1 = 0x041Au; break;
            case 't': cp1 = 0x0435u; break; case 'T': cp1 = 0x0415u; break;
            case 'y': cp1 = 0x043Du; break; case 'Y': cp1 = 0x041Du; break;
            case 'u': cp1 = 0x0433u; break; case 'U': cp1 = 0x0413u; break;
            case 'i': cp1 = 0x0448u; break; case 'I': cp1 = 0x0428u; break;
            case 'o': cp1 = 0x0449u; break; case 'O': cp1 = 0x0429u; break;
            case 'p': cp1 = 0x0437u; break; case 'P': cp1 = 0x0417u; break;
            case '[': cp1 = 0x0445u; break; case '{': cp1 = 0x0425u; break;
            case ']': cp1 = 0x044Au; break; case '}': cp1 = 0x042Au; break;
            case 'a': cp1 = 0x0444u; break; case 'A': cp1 = 0x0424u; break;
            case 's': cp1 = 0x044Bu; break; case 'S': cp1 = 0x042Bu; break;
            case 'd': cp1 = 0x0432u; break; case 'D': cp1 = 0x0412u; break;
            case 'f': cp1 = 0x0430u; break; case 'F': cp1 = 0x0410u; break;
            case 'g': cp1 = 0x043Fu; break; case 'G': cp1 = 0x041Fu; break;
            case 'h': cp1 = 0x0440u; break; case 'H': cp1 = 0x0420u; break;
            case 'j': cp1 = 0x043Eu; break; case 'J': cp1 = 0x041Eu; break;
            case 'k': cp1 = 0x043Bu; break; case 'K': cp1 = 0x041Bu; break;
            case 'l': cp1 = 0x0434u; break; case 'L': cp1 = 0x0414u; break;
            case ';': cp1 = 0x0436u; break; case ':': cp1 = 0x0416u; break;
            case '\'': cp1 = 0x044Du; break; case '"': cp1 = 0x042Du; break;
            case 'z': cp1 = 0x044Fu; break; case 'Z': cp1 = 0x042Fu; break;
            case 'x': cp1 = 0x0447u; break; case 'X': cp1 = 0x0427u; break;
            case 'c': cp1 = 0x0441u; break; case 'C': cp1 = 0x0421u; break;
            case 'v': cp1 = 0x043Cu; break; case 'V': cp1 = 0x041Cu; break;
            case 'b': cp1 = 0x0438u; break; case 'B': cp1 = 0x0418u; break;
            case 'n': cp1 = 0x0442u; break; case 'N': cp1 = 0x0422u; break;
            case 'm': cp1 = 0x044Cu; break; case 'M': cp1 = 0x042Cu; break;
            case ',': cp1 = 0x0431u; break; case '<': cp1 = 0x0411u; break;
            case '.': cp1 = 0x044Eu; break; case '>': cp1 = 0x042Eu; break;
            case '/': cp1 = '.';     break; case '?': cp1 = ',';     break;
            default:  cp1 = ch;      break;
        }
    }

    char tmp[5];
    int n = oct_utf8_encode(cp1, tmp);
    memcpy(out, tmp, (size_t)n);
    if (cp2 != 0) {
        int n2 = oct_utf8_encode(cp2, tmp);
        memcpy(out + n, tmp, (size_t)n2);
        n += n2;
    }
    out[n] = '\0';
    return n;
}

unsigned char oct_ed_cp_to_latin_key(uint32_t cp) {
    if (cp >= 0x20u && cp < 0x7Fu)
        return (unsigned char)cp;

    /* Persian (ISIRI-9147) + Arabic (101) digits */
    if (cp >= 0x06F0u && cp <= 0x06F9u) return (unsigned char)('0' + (cp - 0x06F0u));
    if (cp >= 0x0660u && cp <= 0x0669u) return (unsigned char)('0' + (cp - 0x0660u));

    switch (cp) {
        /* Persian (ISIRI-9147) & shared Arabic letters -> physical QWERTY key */
        case 0x0636u: return 'q'; /* ض */
        case 0x0635u: return 'w'; /* ص */
        case 0x062Bu: return 'e'; /* ث */
        case 0x0642u: return 'r'; /* ق */
        case 0x0641u: return 't'; /* ف */
        case 0x063Au: return 'y'; /* غ */
        case 0x0639u: return 'u'; /* ع */
        case 0x0647u: return 'i'; /* ه */
        case 0x062Eu: return 'o'; /* خ */
        case 0x062Du: return 'p'; /* ح */
        case 0x062Cu: return '['; /* ج */
        case 0x0686u: return ']'; /* چ */

        case 0x0634u: return 'a'; /* ش */
        case 0x0633u: return 's'; /* س */
        case 0x06CCu: return 'd'; /* ی (FA) */
        case 0x064Au: return 'd'; /* ي (AR / Shift+D FA) */
        case 0x0628u: return 'f'; /* ب */
        case 0x0644u: return 'g'; /* ل */
        case 0x0627u: return 'h'; /* ا */
        case 0x062Au: return 'j'; /* ت */
        case 0x0646u: return 'k'; /* ن */
        case 0x0645u: return 'l'; /* م */
        case 0x06A9u: return ';'; /* ک */
        case 0x06AFu: return '\''; /* گ */

        case 0x0638u: return 'z'; /* ظ */
        case 0x0637u: return 'x'; /* ط */
        case 0x0632u: return 'c'; /* ز */
        case 0x0631u: return 'v'; /* ر */
        case 0x0630u: return 'b'; /* ذ */
        case 0x062Fu: return 'n'; /* د */
        case 0x067Eu: return 'm'; /* پ */
        case 0x0648u: return ','; /* و */

        /* Additional Arabic-101 / Persian shifted forms */
        case 0x0643u: return 'Z'; /* ك */
        case 0x0698u: return 'C'; /* ژ */
        case 0x0622u: return 'H'; /* آ */
        case 0x0623u: return 'G'; /* أ */
        case 0x0625u: return 'F'; /* إ */
        case 0x0624u: return 'A'; /* ؤ */
        case 0x0626u: return 'S'; /* ئ */
        case 0x0629u: return 'm'; /* ة (AR m) */
        case 0x0649u: return 'n'; /* ى (AR n) */
        case 0x0621u: return 'M'; /* ء */
        case 0x061Fu: return '?'; /* ؟ */
        case 0x060Cu: return '&'; /* ، */
        case 0x061Bu: return '"'; /* ؛ */
        case 0x00D7u: return '^'; /* × */
        case 0x00F7u: return '~'; /* ÷ */

        /* Russian JCUKEN lowercase */
        case 0x0451u: return '`'; /* ё */
        case 0x0439u: return 'q'; /* й */
        case 0x0446u: return 'w'; /* ц */
        case 0x0443u: return 'e'; /* у */
        case 0x043Au: return 'r'; /* к */
        case 0x0435u: return 't'; /* е */
        case 0x043Du: return 'y'; /* н */
        case 0x0433u: return 'u'; /* г */
        case 0x0448u: return 'i'; /* ш */
        case 0x0449u: return 'o'; /* щ */
        case 0x0437u: return 'p'; /* з */
        case 0x0445u: return '['; /* х */
        case 0x044Au: return ']'; /* ъ */
        case 0x0444u: return 'a'; /* ф */
        case 0x044Bu: return 's'; /* ы */
        case 0x0432u: return 'd'; /* в */
        case 0x0430u: return 'f'; /* а */
        case 0x043Fu: return 'g'; /* п */
        case 0x0440u: return 'h'; /* р */
        case 0x043Eu: return 'j'; /* о */
        case 0x043Bu: return 'k'; /* л */
        case 0x0434u: return 'l'; /* д */
        case 0x0436u: return ';'; /* ж */
        case 0x044Du: return '\''; /* э */
        case 0x044Fu: return 'z'; /* я */
        case 0x0447u: return 'x'; /* ч */
        case 0x0441u: return 'c'; /* с */
        case 0x043Cu: return 'v'; /* м */
        case 0x0438u: return 'b'; /* и */
        case 0x0442u: return 'n'; /* т */
        case 0x044Cu: return 'm'; /* ь */
        case 0x0431u: return ','; /* б */
        case 0x044Eu: return '.'; /* ю */

        /* Russian JCUKEN uppercase */
        case 0x0401u: return '~'; /* Ё */
        case 0x0419u: return 'Q'; /* Й */
        case 0x0426u: return 'W'; /* Ц */
        case 0x0423u: return 'E'; /* У */
        case 0x041Au: return 'R'; /* К */
        case 0x0415u: return 'T'; /* Е */
        case 0x041Du: return 'Y'; /* Н */
        case 0x0413u: return 'U'; /* Г */
        case 0x0428u: return 'I'; /* Ш */
        case 0x0429u: return 'O'; /* Щ */
        case 0x0417u: return 'P'; /* З */
        case 0x0425u: return '{'; /* Х */
        case 0x042Au: return '}'; /* Ъ */
        case 0x0424u: return 'A'; /* Ф */
        case 0x042Bu: return 'S'; /* Ы */
        case 0x0412u: return 'D'; /* В */
        case 0x0410u: return 'F'; /* А */
        case 0x041Fu: return 'G'; /* П */
        case 0x0420u: return 'H'; /* Р */
        case 0x041Eu: return 'J'; /* О */
        case 0x041Bu: return 'K'; /* Л */
        case 0x0414u: return 'L'; /* Д */
        case 0x0416u: return ':'; /* Ж */
        case 0x042Du: return '"'; /* Э */
        case 0x042Fu: return 'Z'; /* Я */
        case 0x0427u: return 'X'; /* Ч */
        case 0x0421u: return 'C'; /* С */
        case 0x041Cu: return 'V'; /* М */
        case 0x0418u: return 'B'; /* И */
        case 0x0422u: return 'N'; /* Т */
        case 0x042Cu: return 'M'; /* Ь */
        case 0x0411u: return '<'; /* Б */
        case 0x042Eu: return '>'; /* Ю */

        default: return 0;
    }
}

unsigned char oct_ed_key_latin_char(const OctEdKey *k) {
    if (!k) return 0;
    if (k->kind == OCT_KEY_CTRL_CHAR || k->kind == OCT_KEY_ALT_CHAR)
        return k->ch;
    if (k->kind == OCT_KEY_UTF8 && k->utf8_len > 0) {
        size_t pos = 0;
        uint32_t cp = 0;
        if (oct_utf8_decode_next(k->utf8, (size_t)k->utf8_len, &pos, &cp) > 0)
            return oct_ed_cp_to_latin_key(cp);
    }
    return 0;
}


/* ---------------------------------------------------------------------------
 * Word Boundaries & OSC 52 Clipboard
 * --------------------------------------------------------------------------- */

static bool ed_is_word_sep(uint32_t cp) {
    if (cp <= 0x20u) return true;
    if (cp < 0x80u) return !(isalnum((int)cp) || cp == '_');
    if (cp == 0x060Cu || cp == 0x061Bu || cp == 0x061Fu || cp == 0x00ABu || cp == 0x00BBu)
        return true;
    return false;
}

size_t oct_ed_utf8_word_left(const char *s, size_t len, size_t off) {
    size_t p = off;
    while (p > 0) {
        size_t prev = oct_utf8_prev(s, p);
        size_t tmp = prev;
        uint32_t cp = 0;
        oct_utf8_decode_next(s, len, &tmp, &cp);
        if (!ed_is_word_sep(cp)) break;
        p = prev;
    }
    while (p > 0) {
        size_t prev = oct_utf8_prev(s, p);
        size_t tmp = prev;
        uint32_t cp = 0;
        oct_utf8_decode_next(s, len, &tmp, &cp);
        if (ed_is_word_sep(cp)) break;
        p = prev;
    }
    return p;
}

size_t oct_ed_utf8_word_right(const char *s, size_t len, size_t off) {
    size_t p = off;
    while (p < len) {
        size_t tmp = p;
        uint32_t cp = 0;
        oct_utf8_decode_next(s, len, &tmp, &cp);
        if (ed_is_word_sep(cp)) break;
        p = tmp;
    }
    while (p < len) {
        size_t tmp = p;
        uint32_t cp = 0;
        oct_utf8_decode_next(s, len, &tmp, &cp);
        if (!ed_is_word_sep(cp)) break;
        p = tmp;
    }
    return p;
}

void oct_ed_osc52_copy(const char *utf8, size_t len) {
#ifndef _WIN32
    if (!utf8 || len == 0 || len > 65536) return;
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    OctByteBuf out = {0};
    if (oct_buf_append(&out, "\x1b]52;c;", 7) != 0) return;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = ((uint32_t)(unsigned char)utf8[i]) << 16;
        if (i + 1 < len) v |= ((uint32_t)(unsigned char)utf8[i + 1]) << 8;
        if (i + 2 < len) v |= ((uint32_t)(unsigned char)utf8[i + 2]);
        char blk[4];
        blk[0] = B64[(v >> 18) & 63u];
        blk[1] = B64[(v >> 12) & 63u];
        blk[2] = (i + 1 < len) ? B64[(v >> 6) & 63u] : '=';
        blk[3] = (i + 2 < len) ? B64[v & 63u] : '=';
        if (oct_buf_append(&out, blk, 4) != 0) { oct_buf_free(&out); return; }
    }
    if (oct_buf_push_u8(&out, '\x07') == 0) {
        ssize_t ignored = write(STDOUT_FILENO, out.data, out.len);
        (void)ignored;
    }
    oct_buf_free(&out);
#else
    (void)utf8; (void)len;
#endif
}

/* ---------------------------------------------------------------------------
 * POSIX Raw Terminal & Input Event Decoder
 * --------------------------------------------------------------------------- */

#ifndef _WIN32
static struct termios g_ed_orig_termios;
static bool g_ed_raw_active = false;
static bool g_ed_kitty_kb = false;
static volatile sig_atomic_t g_ed_winch = 0;

static void ed_handle_winch(int sig) {
    (void)sig;
    g_ed_winch = 1;
}

static bool ed_term_supports_kitty_kb(void) {
    const char *tm = getenv("TERM");
    if (tm && (!strcmp(tm, "linux") || !strcmp(tm, "dumb") ||
               !strcmp(tm, "vt100") || !strcmp(tm, "vt220") ||
               !strcmp(tm, "fbterm")))
        return false;
    if (getenv("KITTY_WINDOW_ID") || getenv("GHOSTTY_RESOURCES_DIR") ||
        getenv("WEZTERM_PANE"))
        return true;
    if (tm && (strstr(tm, "kitty") || strstr(tm, "ghostty") ||
               strstr(tm, "wezterm") || strstr(tm, "foot") ||
               strstr(tm, "alacritty")))
        return true;
    return false;
}

void oct_ed_term_restore(void) {
    if (!g_ed_raw_active) return;
    if (g_ed_kitty_kb) {
        static const char KITTY_POP[] = "\x1b[<u";
        ssize_t ig = write(STDOUT_FILENO, KITTY_POP, sizeof(KITTY_POP) - 1);
        (void)ig;
        g_ed_kitty_kb = false;
    }
    static const char EXIT_SEQ[] =
        "\x1b[?2004l"
        "\x1b[?1006l"
        "\x1b[?1003l"
        "\x1b[?1002l"
        "\x1b[?1000l"
        "\x1b[0m"
        "\x1b[?25h"
        "\x1b[?1049l";
    ssize_t ignored = write(STDOUT_FILENO, EXIT_SEQ, sizeof(EXIT_SEQ) - 1);
    (void)ignored;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_ed_orig_termios);
    g_ed_raw_active = false;
}

static void ed_handle_fatal(int sig) {
    oct_ed_term_restore();
    _exit(128 + sig);
}

int oct_ed_term_enter_raw(void) {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) return -1;
    if (tcgetattr(STDIN_FILENO, &g_ed_orig_termios) != 0) return -1;

    struct termios raw = g_ed_orig_termios;
    raw.c_iflag &= (tcflag_t)~(BRKINT | ICRNL | INPCK | ISTRIP | IXON | IXOFF | IXANY);
    raw.c_cflag |= (tcflag_t)(CS8);
    raw.c_lflag &= (tcflag_t)~(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 1;

    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) return -1;
    g_ed_raw_active = true;
    atexit(oct_ed_term_restore);

    signal(SIGWINCH, ed_handle_winch);
    signal(SIGTERM, ed_handle_fatal);
    signal(SIGINT, ed_handle_fatal);

    static const char ENTER_SEQ[] =
        "\x1b[?1049h"
        "\x1b[2J"
        "\x1b[?25l"
        "\x1b[?1000h"
        "\x1b[?1002h"
        "\x1b[?1003h"
        "\x1b[?1006h"
        "\x1b[?2004h";
    ssize_t ignored = write(STDOUT_FILENO, ENTER_SEQ, sizeof(ENTER_SEQ) - 1);
    (void)ignored;
    if (ed_term_supports_kitty_kb()) {
        /* Enable Kitty disambiguate + report alternate base-layout keys (flags=1|4=5) */
        static const char KITTY_PUSH[] = "\x1b[>5u";
        ssize_t ig = write(STDOUT_FILENO, KITTY_PUSH, sizeof(KITTY_PUSH) - 1);
        (void)ig;
        g_ed_kitty_kb = true;
    }
    return 0;
}

void oct_ed_term_get_size(size_t *out_cols, size_t *out_rows) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col >= 10 && ws.ws_row >= 4) {
        if (out_cols) *out_cols = (size_t)ws.ws_col;
        if (out_rows) *out_rows = (size_t)ws.ws_row;
    } else {
        if (out_cols) *out_cols = 80;
        if (out_rows) *out_rows = 24;
    }
}

bool oct_ed_term_consume_winch(void) {
    if (g_ed_winch) {
        g_ed_winch = 0;
        return true;
    }
    return false;
}

static int ed_read_byte_timeout(unsigned char *out, int timeout_ms) {
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(STDIN_FILENO, &rfds);
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    int r = select(STDIN_FILENO + 1, &rfds, NULL, NULL, &tv);
    if (r <= 0) return r;
    ssize_t n = read(STDIN_FILENO, out, 1);
    return (n == 1) ? 1 : 0;
}
#else
int  oct_ed_term_enter_raw(void) { return -1; }
void oct_ed_term_restore(void) {}
void oct_ed_term_get_size(size_t *out_cols, size_t *out_rows) {
    if (out_cols) *out_cols = 80;
    if (out_rows) *out_rows = 24;
}
bool oct_ed_term_consume_winch(void) { return false; }
static int ed_read_byte_timeout(unsigned char *out, int timeout_ms) {
    (void)out; (void)timeout_ms; return 0;
}
#endif

static void ed_decode_modifiers(int mod, OctEdKey *k) {
    if (mod <= 1) return;
    int m = mod - 1;
    k->shift = (m & 1) != 0;
    k->alt   = (m & 2) != 0;
    k->ctrl  = (m & 4) != 0;
}

void oct_ed_parse_escape_seq(const char *seq, size_t len, OctEdKey *k) {
    if (!k) return;
    if (!seq || len == 0) { k->kind = OCT_KEY_ESC; return; }

    /* Double-ESC prefix (Alt + CSI/SS3 sequence on some terminals / tmux) */
    if (len >= 2 && (unsigned char)seq[0] == 0x1Bu) {
        oct_ed_parse_escape_seq(seq + 1, len - 1, k);
        k->alt = true;
        return;
    }

    if (len == 1 && seq[0] == '\t') {
        k->kind = OCT_KEY_TAB;
        k->alt = true;
        return;
    }

    if (len == 1 && (unsigned char)seq[0] >= 0x20 && (unsigned char)seq[0] < 0x7F) {
        if (seq[0] == ' ') { k->kind = OCT_KEY_ALT_SPACE; k->alt = true; return; }
        k->kind = OCT_KEY_ALT_CHAR;
        k->ch = (unsigned char)seq[0];
        k->alt = true;
        if (seq[0] >= 'A' && seq[0] <= 'Z') k->shift = true;
        return;
    }

    /* Alt + non-Latin UTF-8 character (e.g., Persian/Arabic/Russian OS layout) */
    if (len >= 2 && (unsigned char)seq[0] >= 0xC0u) {
        size_t pos = 0;
        uint32_t cp = 0;
        if (oct_utf8_decode_next(seq, len, &pos, &cp) > 0) {
            unsigned char lat = oct_ed_cp_to_latin_key(cp);
            if (lat >= 0x20 && lat < 0x7F) {
                k->kind = OCT_KEY_ALT_CHAR;
                k->ch = lat;
                k->alt = true;
                if (lat >= 'A' && lat <= 'Z') k->shift = true;
                return;
            }
        }
        k->kind = OCT_KEY_NONE;
        return;
    }

    /* SS3 sequences: ESC O P..S / H / F / A..D, plus optional modifier ESC O 1;m P..S */
    if (seq[0] == 'O' && len >= 2) {
        char fc = seq[len - 1];
        if (len > 2) {
            int o1 = 0, o2 = 0;
            if (sscanf(seq + 1, "%d;%d", &o1, &o2) == 2)
                ed_decode_modifiers(o2, k);
            else if (sscanf(seq + 1, "%d", &o1) == 1 && o1 > 1)
                ed_decode_modifiers(o1, k);
        }
        switch (fc) {
            case 'P': k->kind = OCT_KEY_F1; return;
            case 'Q': k->kind = OCT_KEY_F2; return;
            case 'R': k->kind = OCT_KEY_F3; return;
            case 'S': k->kind = OCT_KEY_F4; return;
            case 'H': k->kind = OCT_KEY_HOME; return;
            case 'F': k->kind = OCT_KEY_END; return;
            case 'A': k->kind = OCT_KEY_UP; return;
            case 'B': k->kind = OCT_KEY_DOWN; return;
            case 'C': k->kind = OCT_KEY_RIGHT; return;
            case 'D': k->kind = OCT_KEY_LEFT; return;
            default:  k->kind = OCT_KEY_NONE; return;
        }
    }

    if (seq[0] != '[') { k->kind = OCT_KEY_NONE; return; }

    /* Linux Virtual Console (/dev/tty1..6, TERM=linux) F1-F5: ESC [ [ A..E */
    if (len == 3 && seq[1] == '[') {
        switch (seq[2]) {
            case 'A': k->kind = OCT_KEY_F1; return;
            case 'B': k->kind = OCT_KEY_F2; return;
            case 'C': k->kind = OCT_KEY_F3; return;
            case 'D': k->kind = OCT_KEY_F4; return;
            case 'E': k->kind = OCT_KEY_F5; return;
            default:  k->kind = OCT_KEY_NONE; return;
        }
    }

    if (len >= 6 && seq[1] == '<') {
        int btn = 0, col = 0, row = 0;
        char term = seq[len - 1];
        if ((term == 'M' || term == 'm') &&
            sscanf(seq + 2, "%d;%d;%d", &btn, &col, &row) == 3) {
            k->kind = OCT_KEY_MOUSE;
            k->mouse_btn = btn;
            k->mouse_col = col;
            k->mouse_row = row;
            k->mouse_release = (term == 'm');
            k->mouse_motion = (btn & 32) != 0;
            k->shift = (btn & 4) != 0;
            k->alt   = (btn & 8) != 0;
            k->ctrl  = (btn & 16) != 0;
            return;
        }
    }

    char final_ch = seq[len - 1];

    /* Kitty / CSI-u protocol:
     *   CSI <cp>[:<shifted>[:<base>]] [; <mod>[:<event_type>]] u */
    if (final_ch == 'u' && len > 2) {
        int cp = 0, shifted_cp = 0, base_cp = 0;
        int mod = 1, ev_type = 1;
        const char *p = seq + 1;
        const char *end = seq + len - 1;
        const char *semi = (const char *)memchr(p, ';', (size_t)(end - p));
        const char *k_end = semi ? semi : end;

        /* Parse key field: cp[:shifted[:base]] */
        cp = atoi(p);
        const char *c1 = (const char *)memchr(p, ':', (size_t)(k_end - p));
        if (c1 && c1 + 1 < k_end) {
            if (isdigit((unsigned char)c1[1])) shifted_cp = atoi(c1 + 1);
            const char *c2 = (const char *)memchr(c1 + 1, ':', (size_t)(k_end - (c1 + 1)));
            if (c2 && c2 + 1 < k_end && isdigit((unsigned char)c2[1]))
                base_cp = atoi(c2 + 1);
        }
        (void)shifted_cp;
        /* Parse optional modifier field: mod[:event_type] */
        if (semi && semi + 1 < end) {
            mod = atoi(semi + 1);
            const char *mc = (const char *)memchr(semi + 1, ':', (size_t)(end - (semi + 1)));
            if (mc && mc + 1 < end)
                ev_type = atoi(mc + 1);
        }
        if (ev_type == 3) { /* key release event */
            k->kind = OCT_KEY_NONE;
            return;
        }
        ed_decode_modifiers(mod, k);
        if (cp == 32 && k->ctrl)  { k->kind = OCT_KEY_CTRL_SPACE; return; }
        if (cp == 32 && k->shift) { k->kind = OCT_KEY_SHIFT_SPACE; return; }
        if (cp == 32 && k->alt)   { k->kind = OCT_KEY_ALT_SPACE; return; }
        if (cp == 13)             { k->kind = OCT_KEY_ENTER; return; }
        if (cp == 9)              { k->kind = OCT_KEY_TAB; return; }
        if (cp == 27)             { k->kind = OCT_KEY_ESC; return; }
        if (cp == 127 || (cp == 8 && !k->ctrl)) { k->kind = OCT_KEY_BACKSPACE; return; }

        /* Resolve shortcut base key for Ctrl/Alt even under non-Latin OS layouts */
        unsigned char sc = 0;
        if (cp >= 32 && cp < 127) sc = (unsigned char)cp;
        else if (base_cp >= 32 && base_cp < 127) sc = (unsigned char)base_cp;
        else if (cp >= 128) sc = oct_ed_cp_to_latin_key((uint32_t)cp);

        if (k->ctrl && sc >= 32 && sc < 127) {
            k->kind = OCT_KEY_CTRL_CHAR;
            k->ch = (unsigned char)tolower(sc);
            return;
        }
        if (k->alt && sc >= 32 && sc < 127) {
            k->kind = OCT_KEY_ALT_CHAR;
            k->ch = k->shift ? (unsigned char)toupper(sc) : sc;
            return;
        }
        if (cp >= 32) {
            k->kind = OCT_KEY_UTF8;
            k->utf8_len = oct_utf8_encode((uint32_t)cp, k->utf8);
            return;
        }
        k->kind = OCT_KEY_NONE;
        return;
    }

    int p1 = 0, p2 = 0, p3 = 0;
    int nparams = (len > 2) ? sscanf(seq + 1, "%d;%d;%d", &p1, &p2, &p3) : 0;

    if (final_ch == '~' && nparams == 1 && p1 == 200) { k->kind = OCT_KEY_PASTE_START; return; }
    if (final_ch == '~' && nparams == 1 && p1 == 201) { k->kind = OCT_KEY_PASTE_END; return; }

    /* xterm modifyOtherKeys: CSI 27 ; <mod> ; <cp> ~ */
    if (final_ch == '~' && nparams == 3 && p1 == 27) {
        ed_decode_modifiers(p2, k);
        if (p3 == 32 && k->ctrl)  { k->kind = OCT_KEY_CTRL_SPACE; return; }
        if (p3 == 32 && k->shift) { k->kind = OCT_KEY_SHIFT_SPACE; return; }
        if (p3 == 32 && k->alt)   { k->kind = OCT_KEY_ALT_SPACE; return; }
        if (p3 == 9)  { k->kind = OCT_KEY_TAB; return; }
        if (p3 == 13) { k->kind = OCT_KEY_ENTER; return; }
        if (p3 == 27) { k->kind = OCT_KEY_ESC; return; }
        if (p3 == 127) { k->kind = OCT_KEY_BACKSPACE; return; }
        unsigned char sc = (p3 >= 32 && p3 < 127) ? (unsigned char)p3
                         : (p3 >= 128 ? oct_ed_cp_to_latin_key((uint32_t)p3) : 0);
        if (k->ctrl && sc >= 32 && sc < 127) {
            k->kind = OCT_KEY_CTRL_CHAR;
            k->ch = (unsigned char)tolower(sc);
            return;
        }
        if (k->alt && sc >= 32 && sc < 127) {
            k->kind = OCT_KEY_ALT_CHAR;
            k->ch = k->shift ? (unsigned char)toupper(sc) : sc;
            return;
        }
        if (p3 >= 32) {
            k->kind = OCT_KEY_UTF8;
            k->utf8_len = oct_utf8_encode((uint32_t)p3, k->utf8);
            return;
        }
    }

    if (nparams >= 2) ed_decode_modifiers(p2, k);
    switch (final_ch) {
        case 'A': k->kind = OCT_KEY_UP; return;
        case 'B': k->kind = OCT_KEY_DOWN; return;
        case 'C': k->kind = OCT_KEY_RIGHT; return;
        case 'D': k->kind = OCT_KEY_LEFT; return;
        case 'H': k->kind = OCT_KEY_HOME; return;
        case 'F': k->kind = OCT_KEY_END; return;
        case 'Z': k->kind = OCT_KEY_TAB; k->shift = true; return;
        case 'P': k->kind = OCT_KEY_F1; return;
        case 'Q': k->kind = OCT_KEY_F2; return;
        case 'R': k->kind = OCT_KEY_F3; return;
        case 'S': k->kind = OCT_KEY_F4; return;
        case '~':
            switch (p1) {
                case 1: case 7:  k->kind = OCT_KEY_HOME; return;
                case 3:          k->kind = OCT_KEY_DELETE; return;
                case 4: case 8:  k->kind = OCT_KEY_END; return;
                case 5:          k->kind = OCT_KEY_PGUP; return;
                case 6:          k->kind = OCT_KEY_PGDN; return;
                case 11:         k->kind = OCT_KEY_F1; return;
                case 12:         k->kind = OCT_KEY_F2; return;
                case 13:         k->kind = OCT_KEY_F3; return;
                case 14:         k->kind = OCT_KEY_F4; return;
                case 15:         k->kind = OCT_KEY_F5; return;
                case 17:         k->kind = OCT_KEY_F6; return;
                case 18:         k->kind = OCT_KEY_F7; return;
                case 19:         k->kind = OCT_KEY_F8; return;
                case 20:         k->kind = OCT_KEY_F9; return;
                case 21:         k->kind = OCT_KEY_F10; return;
                case 23:         k->kind = OCT_KEY_F11; return;
                case 24:         k->kind = OCT_KEY_F12; return;
                default: break;
            }
            break;
        default: break;
    }
    k->kind = OCT_KEY_NONE;
}

OctEdKey oct_ed_read_key(int wait_ms) {
    OctEdKey k;
    memset(&k, 0, sizeof(k));
    unsigned char b0 = 0;
    if (ed_read_byte_timeout(&b0, wait_ms) <= 0) return k;

    if (b0 == 0x00 || b0 == 0x1C) { k.kind = OCT_KEY_CTRL_SPACE; k.ctrl = true; return k; }
    if (b0 == '\r' || b0 == '\n') { k.kind = OCT_KEY_ENTER; return k; }
    if (b0 == '\t')               { k.kind = OCT_KEY_TAB; return k; }
    if (b0 == 0x7F || b0 == 0x08) { k.kind = OCT_KEY_BACKSPACE; return k; }
    if (b0 == 0x1D)               { k.kind = OCT_KEY_CTRL_CHAR; k.ch = ']'; k.ctrl = true; return k; }

    if (b0 == 0x1B) {
        char seq[64];
        size_t slen = 0;
        unsigned char nb = 0;
        if (ed_read_byte_timeout(&nb, 25) <= 0) {
            k.kind = OCT_KEY_ESC;
            return k;
        }
        seq[slen++] = (char)nb;
        if (nb == 0x1B) {
            /* Double-ESC prefix (e.g. Alt+Arrow in some terminals/tmux) */
            unsigned char b2 = 0;
            if (ed_read_byte_timeout(&b2, 15) > 0) {
                seq[slen++] = (char)b2;
                if (b2 == '[' || b2 == 'O') {
                    while (slen + 1 < sizeof(seq)) {
                        unsigned char c = 0;
                        if (ed_read_byte_timeout(&c, 15) <= 0) break;
                        seq[slen++] = (char)c;
                        if (b2 == 'O' && c >= 0x40 && c <= 0x7E) break;
                        if (b2 == '[' && slen == 3 && c == '[') continue;
                        if (c >= 0x40 && c <= 0x7E) break;
                    }
                }
            }
        } else if (nb == '[') {
            while (slen + 1 < sizeof(seq)) {
                unsigned char c = 0;
                if (ed_read_byte_timeout(&c, 15) <= 0) break;
                seq[slen++] = (char)c;
                /* Linux TTY F1-F5: ESC [ [ A..E -> keep reading after 2nd '[' */
                if (slen == 2 && c == '[') continue;
                if (c >= 0x40 && c <= 0x7E) break;
            }
        } else if (nb == 'O') {
            while (slen + 1 < sizeof(seq)) {
                unsigned char c = 0;
                if (ed_read_byte_timeout(&c, 15) <= 0) break;
                seq[slen++] = (char)c;
                if (c >= 0x40 && c <= 0x7E) break;
            }
        } else if (nb >= 0xC0u) {
            /* Alt + multi-byte UTF-8 (Persian/Arabic/Russian keyboard layout) */
            int need = 0;
            if ((nb & 0xE0u) == 0xC0u) need = 1;
            else if ((nb & 0xF0u) == 0xE0u) need = 2;
            else if ((nb & 0xF8u) == 0xF0u) need = 3;
            for (int i = 0; i < need && slen + 1 < sizeof(seq); i++) {
                unsigned char cb = 0;
                if (ed_read_byte_timeout(&cb, 20) <= 0) break;
                seq[slen++] = (char)cb;
            }
        }
        seq[slen] = '\0';
        oct_ed_parse_escape_seq(seq, slen, &k);
        return k;
    }

    if (b0 < 0x20) {
        k.kind = OCT_KEY_CTRL_CHAR;
        k.ch = (unsigned char)('a' + (b0 - 1));
        k.ctrl = true;
        return k;
    }

    k.kind = OCT_KEY_UTF8;
    k.utf8[0] = (char)b0;
    k.utf8_len = 1;
    int need = 0;
    if ((b0 & 0xE0u) == 0xC0u) need = 1;
    else if ((b0 & 0xF0u) == 0xE0u) need = 2;
    else if ((b0 & 0xF8u) == 0xF0u) need = 3;
    for (int i = 0; i < need; i++) {
        unsigned char cb = 0;
        if (ed_read_byte_timeout(&cb, 20) <= 0) break;
        k.utf8[k.utf8_len++] = (char)cb;
    }
    k.utf8[k.utf8_len] = '\0';
    return k;
}

/* ---------------------------------------------------------------------------
 * Headless Document Model (Paragraphs + Selection + Undo/Redo)
 * --------------------------------------------------------------------------- */

static int ed_pos_cmp(OctEdPos a, OctEdPos b) {
    if (a.para < b.para) return -1;
    if (a.para > b.para) return 1;
    if (a.off < b.off) return -1;
    if (a.off > b.off) return 1;
    return 0;
}

static void ed_opstack_clear(OctEdOpStack *st) {
    for (size_t i = 0; i < st->len; i++) free(st->ops[i].text);
    free(st->ops);
    st->ops = NULL;
    st->len = 0;
    st->cap = 0;
}

static int ed_opstack_push(OctEdOpStack *st, OctEdOp op) {
    const size_t MAX_HISTORY = 512;
    if (st->len >= MAX_HISTORY) {
        free(st->ops[0].text);
        memmove(st->ops, st->ops + 1, (st->len - 1) * sizeof(OctEdOp));
        st->len--;
    }
    if (st->len == st->cap) {
        size_t ncap = st->cap ? st->cap * 2 : 32;
        OctEdOp *p = (OctEdOp *)realloc(st->ops, ncap * sizeof(OctEdOp));
        if (!p) { free(op.text); return -1; }
        st->ops = p;
        st->cap = ncap;
    }
    st->ops[st->len++] = op;
    return 0;
}

static int ed_para_reserve(OctEdPara *p, size_t need) {
    if (need + 1 <= p->cap) return 0;
    size_t ncap = p->cap ? p->cap : 64;
    while (ncap < need + 1) ncap *= 2;
    char *nd = (char *)realloc(p->data, ncap);
    if (!nd) return -1;
    p->data = nd;
    p->cap = ncap;
    return 0;
}

static int ed_para_init(OctEdPara *p, const char *s, size_t n) {
    memset(p, 0, sizeof(*p));
    if (ed_para_reserve(p, n) != 0) return -1;
    if (n > 0) memcpy(p->data, s, n);
    p->data[n] = '\0';
    p->len = n;
    return 0;
}

static void ed_para_free(OctEdPara *p) {
    free(p->data);
    p->data = NULL;
    p->len = 0;
    p->cap = 0;
}

static int ed_doc_reserve_paras(OctEdDoc *d, size_t need) {
    if (need <= d->cap) return 0;
    size_t ncap = d->cap ? d->cap : 32;
    while (ncap < need) ncap *= 2;
    OctEdPara *np = (OctEdPara *)realloc(d->paras, ncap * sizeof(OctEdPara));
    if (!np) return -1;
    d->paras = np;
    d->cap = ncap;
    return 0;
}

static char *ed_strdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *p = (char *)malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

int oct_ed_doc_init(OctEdDoc *d) {
    if (!d) return -1;
    memset(d, 0, sizeof(*d));
    if (ed_doc_reserve_paras(d, 1) != 0) return -1;
    if (ed_para_init(&d->paras[0], "", 0) != 0) return -1;
    d->nparas = 1;
    return 0;
}

void oct_ed_doc_free(OctEdDoc *d) {
    if (!d) return;
    for (size_t i = 0; i < d->nparas; i++) ed_para_free(&d->paras[i]);
    free(d->paras);
    free(d->filename);
    free(d->clipboard);
    ed_opstack_clear(&d->undo);
    ed_opstack_clear(&d->redo);
    memset(d, 0, sizeof(*d));
}

bool oct_ed_doc_get_sel_range(const OctEdDoc *d, OctEdPos *out_a, OctEdPos *out_b) {
    if (!d || !d->has_sel) return false;
    int c = ed_pos_cmp(d->sel_anchor, d->cur);
    if (c == 0) return false;
    if (c < 0) { *out_a = d->sel_anchor; *out_b = d->cur; }
    else       { *out_a = d->cur; *out_b = d->sel_anchor; }
    return true;
}

char *oct_ed_doc_extract_range(const OctEdDoc *d, OctEdPos a, OctEdPos b, size_t *out_len) {
    if (!d || d->nparas == 0) return NULL;
    OctByteBuf buf = {0};
    if (a.para == b.para) {
        size_t n = (b.off > a.off) ? (b.off - a.off) : 0;
        if (oct_buf_append(&buf, d->paras[a.para].data + a.off, n) != 0) {
            oct_buf_free(&buf); return NULL;
        }
    } else {
        size_t first_n = d->paras[a.para].len - a.off;
        if (oct_buf_append(&buf, d->paras[a.para].data + a.off, first_n) != 0 ||
            oct_buf_push_u8(&buf, '\n') != 0) {
            oct_buf_free(&buf); return NULL;
        }
        for (size_t p = a.para + 1; p < b.para; p++) {
            if (oct_buf_append(&buf, d->paras[p].data, d->paras[p].len) != 0 ||
                oct_buf_push_u8(&buf, '\n') != 0) {
                oct_buf_free(&buf); return NULL;
            }
        }
        if (oct_buf_append(&buf, d->paras[b.para].data, b.off) != 0) {
            oct_buf_free(&buf); return NULL;
        }
    }
    if (out_len) *out_len = buf.len;
    if (oct_buf_push_u8(&buf, '\0') != 0) { oct_buf_free(&buf); return NULL; }
    return (char *)buf.data;
}

char *oct_ed_doc_get_text(const OctEdDoc *d, size_t *out_len) {
    if (!d || d->nparas == 0) return NULL;
    OctEdPos a = {0, 0};
    OctEdPos b = {d->nparas - 1, d->paras[d->nparas - 1].len};
    return oct_ed_doc_extract_range(d, a, b, out_len);
}

static int ed_doc_insert_raw(OctEdDoc *d, OctEdPos pos, const char *text, size_t len, OctEdPos *out_end) {
    if (pos.para >= d->nparas) pos.para = d->nparas - 1;
    if (pos.off > d->paras[pos.para].len) pos.off = d->paras[pos.para].len;

    OctEdPos cur = pos;
    size_t i = 0;
    while (i < len) {
        size_t seg = i;
        while (seg < len && text[seg] != '\n' && text[seg] != '\r') seg++;
        size_t slen = seg - i;
        if (slen > 0) {
            OctEdPara *p = &d->paras[cur.para];
            if (ed_para_reserve(p, p->len + slen) != 0) return -1;
            memmove(p->data + cur.off + slen, p->data + cur.off, p->len - cur.off + 1);
            memcpy(p->data + cur.off, text + i, slen);
            p->len += slen;
            cur.off += slen;
        }
        if (seg < len) {
            if (ed_doc_reserve_paras(d, d->nparas + 1) != 0) return -1;
            OctEdPara *p = &d->paras[cur.para];
            size_t tail_len = p->len - cur.off;
            OctEdPara next_p;
            if (ed_para_init(&next_p, p->data + cur.off, tail_len) != 0) return -1;
            p->len = cur.off;
            p->data[p->len] = '\0';
            memmove(&d->paras[cur.para + 2], &d->paras[cur.para + 1],
                    (d->nparas - cur.para - 1) * sizeof(OctEdPara));
            d->paras[cur.para + 1] = next_p;
            d->nparas++;
            cur.para++;
            cur.off = 0;
            if (text[seg] == '\r' && seg + 1 < len && text[seg + 1] == '\n') seg += 2;
            else seg += 1;
        }
        i = seg;
    }

    if (out_end) *out_end = cur;
    d->dirty = true;
    return 0;
}

static int ed_doc_delete_raw(OctEdDoc *d, OctEdPos a, OctEdPos b) {
    if (ed_pos_cmp(a, b) >= 0) return 0;
    if (a.para == b.para) {
        OctEdPara *p = &d->paras[a.para];
        memmove(p->data + a.off, p->data + b.off, p->len - b.off + 1);
        p->len -= (b.off - a.off);
    } else {
        OctEdPara *pa = &d->paras[a.para];
        OctEdPara *pb = &d->paras[b.para];
        size_t tail_len = pb->len - b.off;
        if (ed_para_reserve(pa, a.off + tail_len) != 0) return -1;
        memcpy(pa->data + a.off, pb->data + b.off, tail_len + 1);
        pa->len = a.off + tail_len;
        for (size_t k = a.para + 1; k <= b.para; k++) ed_para_free(&d->paras[k]);
        size_t removed = b.para - a.para;
        memmove(&d->paras[a.para + 1], &d->paras[b.para + 1],
                (d->nparas - b.para - 1) * sizeof(OctEdPara));
        d->nparas -= removed;
    }
    d->dirty = true;
    return 0;
}

int oct_ed_doc_set_text(OctEdDoc *d, const char *utf8_text, size_t len) {
    if (!d) return -1;
    for (size_t i = 0; i < d->nparas; i++) ed_para_free(&d->paras[i]);
    d->nparas = 0;
    ed_opstack_clear(&d->undo);
    ed_opstack_clear(&d->redo);
    if (ed_doc_reserve_paras(d, 1) != 0 || ed_para_init(&d->paras[0], "", 0) != 0) return -1;
    d->nparas = 1;
    d->cur.para = 0;
    d->cur.off = 0;
    d->has_sel = false;
    if (utf8_text && len > 0) {
        OctEdPos end_p;
        if (ed_doc_insert_raw(d, d->cur, utf8_text, len, &end_p) != 0) return -1;
        d->cur = end_p;
    }
    d->dirty = false;
    return 0;
}

int oct_ed_doc_delete_range(OctEdDoc *d, OctEdPos a, OctEdPos b, bool record_undo) {
    if (!d || ed_pos_cmp(a, b) >= 0) return 0;
    OctEdPos before = d->cur;
    char *deleted = NULL;
    size_t dlen = 0;
    if (record_undo) deleted = oct_ed_doc_extract_range(d, a, b, &dlen);
    if (ed_doc_delete_raw(d, a, b) != 0) { free(deleted); return -1; }
    d->cur = a;
    d->has_sel = false;
    if (record_undo && deleted) {
        OctEdOp op = { OCT_ED_OP_DELETE, a, deleted, dlen, before, d->cur };
        ed_opstack_push(&d->undo, op);
        ed_opstack_clear(&d->redo);
    } else {
        free(deleted);
    }
    return 0;
}

int oct_ed_doc_insert(OctEdDoc *d, const char *text, size_t len, bool record_undo) {
    if (!d) return -1;
    OctEdPos a, b;
    if (oct_ed_doc_get_sel_range(d, &a, &b)) {
        if (oct_ed_doc_delete_range(d, a, b, record_undo) != 0) return -1;
    }
    if (!text || len == 0) return 0;
    OctEdPos before = d->cur;
    OctEdPos end_pos = d->cur;
    if (ed_doc_insert_raw(d, d->cur, text, len, &end_pos) != 0) return -1;
    d->cur = end_pos;
    d->has_sel = false;
    if (record_undo) {
        size_t slen = 0;
        char *snap = oct_ed_doc_extract_range(d, before, end_pos, &slen);
        if (snap) {
            OctEdOp op = { OCT_ED_OP_INSERT, before, snap, slen, before, end_pos };
            ed_opstack_push(&d->undo, op);
            ed_opstack_clear(&d->redo);
        }
    }
    return 0;
}

bool oct_ed_doc_undo(OctEdDoc *d) {
    if (!d || d->undo.len == 0) return false;
    OctEdOp op = d->undo.ops[--d->undo.len];
    if (op.kind == OCT_ED_OP_INSERT) {
        ed_doc_delete_raw(d, op.pos, op.cur_after);
    } else {
        OctEdPos dummy;
        ed_doc_insert_raw(d, op.pos, op.text, op.len, &dummy);
    }
    d->cur = op.cur_before;
    d->has_sel = false;
    ed_opstack_push(&d->redo, op);
    return true;
}

bool oct_ed_doc_redo(OctEdDoc *d) {
    if (!d || d->redo.len == 0) return false;
    OctEdOp op = d->redo.ops[--d->redo.len];
    if (op.kind == OCT_ED_OP_INSERT) {
        OctEdPos dummy;
        ed_doc_insert_raw(d, op.pos, op.text, op.len, &dummy);
    } else {
        OctEdPos end_p = op.pos;
        for (size_t i = 0; i < op.len; i++) {
            if (op.text[i] == '\n') { end_p.para++; end_p.off = 0; }
            else end_p.off++;
        }
        ed_doc_delete_raw(d, op.pos, end_p);
    }
    d->cur = op.cur_after;
    d->has_sel = false;
    ed_opstack_push(&d->undo, op);
    return true;
}

int oct_ed_doc_load_file(OctEdDoc *d, const char *path) {
    if (!d || !path) return -1;
    FILE *f = fopen(path, "rb");
    if (!f) {
        if (errno == ENOENT) {
            free(d->filename);
            d->filename = ed_strdup(path);
            d->dirty = false;
            return 0;
        }
        return -1;
    }
    OctByteBuf raw = {0};
    uint8_t chunk[8192];
    for (;;) {
        size_t n = fread(chunk, 1, sizeof(chunk), f);
        if (n > 0 && oct_buf_append(&raw, chunk, n) != 0) {
            fclose(f); oct_buf_free(&raw); return -1;
        }
        if (n < sizeof(chunk)) break;
    }
    fclose(f);

    size_t start = 0;
    if (raw.len >= 3 && raw.data[0] == 0xEF && raw.data[1] == 0xBB && raw.data[2] == 0xBF)
        start = 3;

    int rc = oct_ed_doc_set_text(d, raw.data ? (const char *)(raw.data + start) : "", raw.len - start);
    oct_buf_free(&raw);
    if (rc != 0) return -1;

    free(d->filename);
    d->filename = ed_strdup(path);
    d->cur.para = 0;
    d->cur.off = 0;
    d->has_sel = false;
    d->dirty = false;
    return 0;
}

int oct_ed_doc_save_file(OctEdDoc *d, const char *path) {
    if (!d) return -1;
    const char *target = path ? path : d->filename;
    if (!target || !target[0]) return -1;
    FILE *f = fopen(target, "wb");
    if (!f) return -1;
    for (size_t i = 0; i < d->nparas; i++) {
        if (d->paras[i].len > 0) {
            if (fwrite(d->paras[i].data, 1, d->paras[i].len, f) != d->paras[i].len) {
                fclose(f); return -1;
            }
        }
        if (i + 1 < d->nparas) {
            if (fputc('\n', f) == EOF) { fclose(f); return -1; }
        }
    }
    if (fclose(f) != 0) return -1;
    if (path && (!d->filename || strcmp(d->filename, path) != 0)) {
        free(d->filename);
        d->filename = ed_strdup(path);
    }
    d->dirty = false;
    return 0;
}

/* ---------------------------------------------------------------------------
 * Embeddable Editor Widget (Native Terminal Grid + Optional Octant TTF)
 * --------------------------------------------------------------------------- */

static void ed_vis_layout_clear(OctEdVisLayout *vl) {
    free(vl->items);
    vl->items = NULL;
    vl->count = 0;
    vl->cap = 0;
}

static void ed_w_status(OctEditWidget *w, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(w->status_msg, sizeof(w->status_msg), fmt, ap);
    va_end(ap);
}

int oct_ed_widget_init(OctEditWidget *w, bool single_line) {
    if (!w) return -1;
    memset(w, 0, sizeof(*w));
    if (oct_ed_doc_init(&w->doc) != 0) return -1;
    w->layout = OCT_ED_LAYOUT_EN;
    w->single_line = single_line;
    w->focused = true;
    w->dir_mode = OCT_DIR_AUTO;
    w->align = OCT_ALIGN_LEFT;
    w->align_explicit = false;
    w->wrap_mode = single_line ? OCT_WRAP_NONE : OCT_WRAP_COLS;
    w->font_size = OCTANT_DEFAULT_FONT_SIZE;
    w->fg[0] = 255; w->fg[1] = 241; w->fg[2] = 204;
    w->bg[0] = 7;   w->bg[1] = 59;  w->bg[2] = 99;
    w->sel_bg[0] = 36; w->sel_bg[1] = 114; w->sel_bg[2] = 180;
    w->caret_fg[0] = 255; w->caret_fg[1] = 196; w->caret_fg[2] = 0;
    return 0;
}

void oct_ed_widget_free(OctEditWidget *w) {
    if (!w) return;
    ed_vis_layout_clear(&w->vlayout);
    oct_ed_doc_free(&w->doc);
    memset(w, 0, sizeof(*w));
}

void oct_ed_widget_copy_selection(OctEditWidget *w, bool cut) {
    if (!w) return;
    OctEdPos a, b;
    if (!oct_ed_doc_get_sel_range(&w->doc, &a, &b)) return;
    size_t len = 0;
    char *txt = oct_ed_doc_extract_range(&w->doc, a, b, &len);
    if (!txt) return;
    free(w->doc.clipboard);
    w->doc.clipboard = txt;
    w->doc.clip_len = len;
    oct_ed_osc52_copy(txt, len);
    if (cut && !w->read_only) {
        oct_ed_doc_delete_range(&w->doc, a, b, true);
        ed_w_status(w, "Cut %zu bytes", len);
    } else {
        ed_w_status(w, "Copied %zu bytes", len);
    }
}

bool oct_ed_widget_find_next(OctEditWidget *w, const char *needle) {
    if (!w || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    OctEdDoc *d = &w->doc;
    for (size_t pass = 0; pass < 2; pass++) {
        size_t start_p = (pass == 0) ? d->cur.para : 0;
        size_t end_p   = (pass == 0) ? d->nparas : (d->cur.para + 1);
        for (size_t pi = start_p; pi < end_p; pi++) {
            const OctEdPara *p = &d->paras[pi];
            size_t from = (pass == 0 && pi == d->cur.para)
                            ? oct_utf8_next(p->data, p->len, d->cur.off) : 0;
            if (from > p->len) continue;
            const char *hit = strstr(p->data + from, needle);
            if (hit) {
                size_t off = (size_t)(hit - p->data);
                d->sel_anchor.para = pi;
                d->sel_anchor.off = off;
                d->cur.para = pi;
                d->cur.off = off + nlen;
                d->has_sel = true;
                ed_w_status(w, "Found at Ln %zu", pi + 1);
                return true;
            }
        }
    }
    ed_w_status(w, "Not found: %s", needle);
    return false;
}

static void ed_w_update_sel(OctEditWidget *w, bool extend) {
    if (extend) {
        if (!w->doc.has_sel) {
            w->doc.has_sel = true;
            w->doc.sel_anchor = w->doc.cur;
        }
    } else {
        w->doc.has_sel = false;
    }
}

static void ed_w_move_logical(OctEditWidget *w, int dir, bool word, bool extend) {
    ed_w_update_sel(w, extend);
    w->has_preferred_x = false;
    OctEdDoc *d = &w->doc;
    OctEdPara *p = &d->paras[d->cur.para];
    if (dir < 0) {
        if (d->cur.off > 0) {
            d->cur.off = word ? oct_ed_utf8_word_left(p->data, p->len, d->cur.off)
                              : oct_utf8_prev(p->data, d->cur.off);
        } else if (d->cur.para > 0) {
            d->cur.para--;
            d->cur.off = d->paras[d->cur.para].len;
        }
    } else {
        if (d->cur.off < p->len) {
            d->cur.off = word ? oct_ed_utf8_word_right(p->data, p->len, d->cur.off)
                              : oct_utf8_next(p->data, p->len, d->cur.off);
        } else if (d->cur.para + 1 < d->nparas) {
            d->cur.para++;
            d->cur.off = 0;
        }
    }
}

static void ed_w_move_para_vertical(OctEditWidget *w, int delta, bool extend) {
    ed_w_update_sel(w, extend);
    OctEdDoc *d = &w->doc;
    size_t col_cp = oct_utf8_codepoint_col(d->paras[d->cur.para].data, d->cur.off);
    ptrdiff_t target = (ptrdiff_t)d->cur.para + delta;
    if (target < 0) target = 0;
    if ((size_t)target >= d->nparas) target = (ptrdiff_t)d->nparas - 1;
    d->cur.para = (size_t)target;
    const OctEdPara *p = &d->paras[d->cur.para];
    size_t off = 0, c = 0;
    while (off < p->len && c < col_cp) {
        off = oct_utf8_next(p->data, p->len, off);
        c++;
    }
    d->cur.off = off;
}

bool oct_ed_widget_handle_key(OctEditWidget *w, const OctEdKey *k) {
    if (!w || !k || k->kind == OCT_KEY_NONE) return false;
    if (k->kind == OCT_KEY_PASTE_START) { w->in_paste = true; return true; }
    if (k->kind == OCT_KEY_PASTE_END)   { w->in_paste = false; return true; }

    w->status_msg[0] = '\0';

    switch (k->kind) {
        case OCT_KEY_CTRL_SPACE:
        case OCT_KEY_F2:
            w->layout = (OctEdLayout)((w->layout + 1) % OCT_ED_LAYOUT_COUNT);
            ed_w_status(w, "Keyboard: %s", oct_ed_layout_name(w->layout));
            return true;

        case OCT_KEY_SHIFT_SPACE:
        case OCT_KEY_ALT_SPACE:
            if (!w->read_only) {
                oct_ed_doc_insert(&w->doc, "\xE2\x80\x8C", 3, true);
                w->has_preferred_x = false;
                ed_w_status(w, "ZWNJ (U+200C)");
            }
            return true;

        case OCT_KEY_LEFT: {
            OctTextDir pdir = oct_text_detect_dir(w->doc.paras[w->doc.cur.para].data,
                                                  w->doc.paras[w->doc.cur.para].len,
                                                  w->dir_mode);
            int ldir = (pdir == OCT_DIR_RTL) ? +1 : -1;
            ed_w_move_logical(w, ldir, k->ctrl, k->shift);
            return true;
        }
        case OCT_KEY_RIGHT: {
            OctTextDir pdir = oct_text_detect_dir(w->doc.paras[w->doc.cur.para].data,
                                                  w->doc.paras[w->doc.cur.para].len,
                                                  w->dir_mode);
            int ldir = (pdir == OCT_DIR_RTL) ? -1 : +1;
            ed_w_move_logical(w, ldir, k->ctrl, k->shift);
            return true;
        }
        case OCT_KEY_UP:
            if (w->single_line) return false;
            ed_w_move_para_vertical(w, -1, k->shift);
            return true;
        case OCT_KEY_DOWN:
            if (w->single_line) return false;
            ed_w_move_para_vertical(w, +1, k->shift);
            return true;
        case OCT_KEY_PGUP:
            if (w->single_line) return false;
            ed_w_move_para_vertical(w, -8, k->shift);
            return true;
        case OCT_KEY_PGDN:
            if (w->single_line) return false;
            ed_w_move_para_vertical(w, +8, k->shift);
            return true;
        case OCT_KEY_HOME:
            ed_w_update_sel(w, k->shift);
            if (k->ctrl) { w->doc.cur.para = 0; w->doc.cur.off = 0; }
            else { w->doc.cur.off = 0; }
            return true;
        case OCT_KEY_END:
            ed_w_update_sel(w, k->shift);
            if (k->ctrl) {
                w->doc.cur.para = w->doc.nparas - 1;
                w->doc.cur.off = w->doc.paras[w->doc.cur.para].len;
            } else {
                w->doc.cur.off = w->doc.paras[w->doc.cur.para].len;
            }
            return true;

        case OCT_KEY_ENTER:
            if (w->single_line) {
                w->submitted = true;
                return true;
            }
            if (!w->read_only) {
                oct_ed_doc_insert(&w->doc, "\n", 1, true);
                w->has_preferred_x = false;
            }
            return true;

        case OCT_KEY_TAB:
            if (w->single_line) return false; /* let host cycle focus */
            if (!w->read_only) {
                oct_ed_doc_insert(&w->doc, "    ", 4, true);
                w->has_preferred_x = false;
            }
            return true;

        case OCT_KEY_BACKSPACE:
            if (w->read_only) return true;
            {
                OctEdPos a, b;
                if (oct_ed_doc_get_sel_range(&w->doc, &a, &b)) {
                    oct_ed_doc_delete_range(&w->doc, a, b, true);
                } else if (w->doc.cur.off > 0) {
                    OctEdPara *p = &w->doc.paras[w->doc.cur.para];
                    size_t prev = oct_utf8_prev(p->data, w->doc.cur.off);
                    oct_ed_doc_delete_range(&w->doc, (OctEdPos){w->doc.cur.para, prev}, w->doc.cur, true);
                } else if (w->doc.cur.para > 0) {
                    size_t prev_p = w->doc.cur.para - 1;
                    OctEdPos sp = { prev_p, w->doc.paras[prev_p].len };
                    oct_ed_doc_delete_range(&w->doc, sp, w->doc.cur, true);
                }
                w->has_preferred_x = false;
            }
            return true;

        case OCT_KEY_DELETE:
            if (w->read_only) return true;
            {
                OctEdPos a, b;
                if (oct_ed_doc_get_sel_range(&w->doc, &a, &b)) {
                    oct_ed_doc_delete_range(&w->doc, a, b, true);
                } else {
                    OctEdPara *p = &w->doc.paras[w->doc.cur.para];
                    if (w->doc.cur.off < p->len) {
                        size_t nxt = oct_utf8_next(p->data, p->len, w->doc.cur.off);
                        oct_ed_doc_delete_range(&w->doc, w->doc.cur, (OctEdPos){w->doc.cur.para, nxt}, true);
                    } else if (w->doc.cur.para + 1 < w->doc.nparas) {
                        oct_ed_doc_delete_range(&w->doc, w->doc.cur, (OctEdPos){w->doc.cur.para + 1, 0}, true);
                    }
                }
                w->has_preferred_x = false;
            }
            return true;

        case OCT_KEY_CTRL_CHAR:
            switch (k->ch) {
                case 'a':
                    w->doc.sel_anchor.para = 0;
                    w->doc.sel_anchor.off = 0;
                    w->doc.cur.para = w->doc.nparas - 1;
                    w->doc.cur.off = w->doc.paras[w->doc.cur.para].len;
                    w->doc.has_sel = true;
                    return true;
                case 'c': oct_ed_widget_copy_selection(w, false); return true;
                case 'x': oct_ed_widget_copy_selection(w, true); return true;
                case 'v':
                    if (!w->read_only && w->doc.clipboard && w->doc.clip_len > 0) {
                        if (w->single_line) {
                            /* Strip newlines when pasting into single-line field */
                            OctByteBuf clean = {0};
                            for (size_t i = 0; i < w->doc.clip_len; i++) {
                                char c = w->doc.clipboard[i];
                                if (c == '\n' || c == '\r') c = ' ';
                                oct_buf_push_u8(&clean, (uint8_t)c);
                            }
                            oct_ed_doc_insert(&w->doc, (const char *)clean.data, clean.len, true);
                            oct_buf_free(&clean);
                        } else {
                            oct_ed_doc_insert(&w->doc, w->doc.clipboard, w->doc.clip_len, true);
                        }
                    }
                    return true;
                case 'z':
                    if (!w->read_only && oct_ed_doc_undo(&w->doc)) ed_w_status(w, "Undo");
                    return true;
                case 'y':
                    if (!w->read_only && oct_ed_doc_redo(&w->doc)) ed_w_status(w, "Redo");
                    return true;
                case 'n':
                    if (!w->read_only) {
                        oct_ed_doc_insert(&w->doc, "\xE2\x80\x8C", 3, true);
                        ed_w_status(w, "ZWNJ (U+200C)");
                    }
                    return true;
                default:
                    return false;
            }

        case OCT_KEY_UTF8:
            if (w->read_only) return true;
            {
                char mapped[16];
                int mlen = 0;
                if (!w->in_paste && k->utf8_len == 1 && (unsigned char)k->utf8[0] < 0x80u) {
                    mlen = oct_ed_map_ascii_to_layout(w->layout, (unsigned char)k->utf8[0], mapped);
                } else {
                    memcpy(mapped, k->utf8, (size_t)k->utf8_len);
                    mlen = k->utf8_len;
                }
                oct_ed_doc_insert(&w->doc, mapped, (size_t)mlen, true);
                w->has_preferred_x = false;
            }
            return true;

        default:
            return false;
    }
}

/* Native terminal-font renderer for OctEditWidget into any sub-rectangle of OctCellGrid */
void oct_ed_widget_render_native_grid(
    OctEditWidget *w,
    OctCellGrid *grid,
    int dst_col, int dst_row,
    int box_cols, int box_rows
) {
    if (!w || !grid || !grid->cells || box_cols <= 0 || box_rows <= 0) return;

    oct_grid_fill_rect(grid, dst_col, dst_row, box_cols, box_rows, ' ', w->fg, w->bg, 0);

    uint8_t style_flags = 0;
    if (w->bold)      style_flags |= OCT_CELL_BOLD;
    if (w->italic)    style_flags |= OCT_CELL_ITALIC;
    if (w->underline) style_flags |= OCT_CELL_UNDERLINE;
    if (w->strike)    style_flags |= OCT_CELL_STRIKE;

    /* Adjust vertical scroll to keep active paragraph visible */
    if (w->doc.cur.para < w->scroll_row) w->scroll_row = w->doc.cur.para;
    if (w->doc.cur.para >= w->scroll_row + (size_t)box_rows) {
        w->scroll_row = w->doc.cur.para - (size_t)box_rows + 1;
    }

    OctEdPos sel_a = {0, 0}, sel_b = {0, 0};
    bool has_sel = oct_ed_doc_get_sel_range(&w->doc, &sel_a, &sel_b);

    for (int r = 0; r < box_rows; r++) {
        size_t pi = w->scroll_row + (size_t)r;
        if (pi >= w->doc.nparas) break;
        const OctEdPara *p = &w->doc.paras[pi];

        /* Horizontal scroll for active line if needed */
        size_t hscroll = 0;
        if (pi == w->doc.cur.para) {
            size_t cur_col = oct_text_measure_cells(p->data, w->doc.cur.off);
            if (cur_col < w->scroll_col) w->scroll_col = cur_col;
            if (cur_col >= w->scroll_col + (size_t)box_cols) {
                w->scroll_col = cur_col - (size_t)box_cols + 1;
            }
            hscroll = w->scroll_col;
        }

        /* Skip hscroll display columns */
        size_t pos = 0, skipped = 0;
        while (pos < p->len && skipped < hscroll) {
            size_t nxt = oct_utf8_next(p->data, p->len, pos);
            skipped += oct_text_measure_cells(p->data + pos, nxt - pos);
            pos = nxt;
        }

        const char *slice = p->data + pos;
        OctByteBuf shaped = {0};
        const char *draw_str = slice;
        if (w->shape_for_dumb_term && oct_text_has_arabic_script(slice)) {
            if (oct_text_reshape_arabic_utf8(slice, false, true, &shaped) == 0 && shaped.data) {
                draw_str = (const char *)shaped.data;
            }
        }

        oct_grid_draw_native_text(grid, dst_col, dst_row + r, box_cols,
                                  draw_str, w->fg, w->bg, style_flags);
        oct_buf_free(&shaped);

        /* Highlight selection cells on this row */
        if (has_sel && pi >= sel_a.para && pi <= sel_b.para) {
            size_t s0 = (pi == sel_a.para) ? sel_a.off : 0;
            size_t s1 = (pi == sel_b.para) ? sel_b.off : p->len;
            size_t c0 = oct_text_measure_cells(p->data, s0);
            size_t c1 = oct_text_measure_cells(p->data, s1);
            for (int c = 0; c < box_cols; c++) {
                size_t vc = hscroll + (size_t)c;
                if (vc >= c0 && vc < c1) {
                    int gc = dst_col + c, gr = dst_row + r;
                    if (gc >= 0 && (size_t)gc < grid->cols && gr >= 0 && (size_t)gr < grid->rows) {
                        OctCell *cell = &grid->cells[(size_t)gr * grid->cols + (size_t)gc];
                        memcpy(cell->bg, w->sel_bg, 3);
                        cell->flags |= OCT_CELL_HAS_BG;
                    }
                }
            }
        }

        /* Highlight caret cell when focused */
        if (w->focused && pi == w->doc.cur.para) {
            size_t cur_col = oct_text_measure_cells(p->data, w->doc.cur.off);
            if (cur_col >= hscroll && cur_col < hscroll + (size_t)box_cols) {
                int gc = dst_col + (int)(cur_col - hscroll);
                int gr = dst_row + r;
                if (gc >= 0 && (size_t)gc < grid->cols && gr >= 0 && (size_t)gr < grid->rows) {
                    OctCell *cell = &grid->cells[(size_t)gr * grid->cols + (size_t)gc];
                    memcpy(cell->bg, w->caret_fg, 3);
                    cell->fg[0] = 0; cell->fg[1] = 0; cell->fg[2] = 0;
                    cell->flags |= OCT_CELL_HAS_FG | OCT_CELL_HAS_BG;
                }
            }
        }
    }
}

#ifndef OCTANT_NO_TTF
/* ---------------------------------------------------------------------------
 * Proportional TTF Octant Rendering for OctEditWidget (FreeType+HarfBuzz+FriBidi)
 * --------------------------------------------------------------------------- */

static int ed_clamp_int(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}


typedef struct {
    size_t bs, be;
    int level;
    bool arabic;
} OctEdBidiRun;
typedef struct {
    size_t bs;       /* inclusive byte offset within visual line */
    size_t be;       /* exclusive byte offset within visual line */
    double x0;       /* visual left px relative to line_x */
    double x1;       /* visual right px relative to line_x */
    bool is_rtl;
} EdCluster;





static void ed_vis_layout_free(OctEdVisLayout *vl) {
    free(vl->items);
    vl->items = NULL;
    vl->count = 0;
    vl->cap = 0;
}

static int ed_vis_layout_push(OctEdVisLayout *vl, OctEdVisLine v) {
    if (vl->count == vl->cap) {
        size_t ncap = vl->cap ? vl->cap * 2 : 64;
        OctEdVisLine *p = (OctEdVisLine *)realloc(vl->items, ncap * sizeof(OctEdVisLine));
        if (!p) return -1;
        vl->items = p;
        vl->cap = ncap;
    }
    vl->items[vl->count++] = v;
    return 0;
}

static OctTextDir ed_resolve_para_dir(const char *s, size_t len, OctTextDir mode) {
    if (mode == OCT_DIR_RTL) return OCT_DIR_RTL;
    if (mode == OCT_DIR_LTR) return OCT_DIR_LTR;
    if (!s || len == 0) return OCT_DIR_LTR;
    FriBidiChar *u32 = (FriBidiChar *)malloc((len + 1) * sizeof(FriBidiChar));
    FriBidiCharType *types = (FriBidiCharType *)malloc((len + 1) * sizeof(FriBidiCharType));
    if (!u32 || !types) { free(u32); free(types); return OCT_DIR_LTR; }
    size_t n = 0, p = 0;
    while (p < len) {
        uint32_t cp = 0;
        if (oct_utf8_decode_next(s, len, &p, &cp) <= 0) break;
        u32[n++] = cp;
    }
    OctTextDir res = OCT_DIR_LTR;
    if (n > 0) {
        fribidi_get_bidi_types(u32, (FriBidiStrIndex)n, types);
        FriBidiParType pt = fribidi_get_par_direction(types, (FriBidiStrIndex)n);
        if (FRIBIDI_IS_RTL(pt)) res = OCT_DIR_RTL;
    }
    free(u32);
    free(types);
    return res;
}

/* Shapes one visual line identically to oct_font_shape() and emits per-cluster
 * visual bounds [x0, x1] in pixels relative to line_x. */
static int ed_shape_clusters(
    OctTTFFont *font,
    const char *text,
    size_t len,
    int font_size,
    OctTextDir dir_mode,
    EdCluster **out_clusters,
    size_t *out_count,
    double *out_total_w
) {
    *out_clusters = NULL;
    *out_count = 0;
    if (out_total_w) *out_total_w = 0.0;
    if (!font || !font->initialized || !text || len == 0) return 0;

    oct_font_set_size(font, font_size);
    font->text_dir = dir_mode;

    FriBidiChar *u32 = (FriBidiChar *)malloc((len + 1) * sizeof(FriBidiChar));
    size_t *boff = (size_t *)malloc((len + 2) * sizeof(size_t));
    FriBidiCharType *types = (FriBidiCharType *)malloc((len + 1) * sizeof(FriBidiCharType));
    FriBidiLevel *levels = (FriBidiLevel *)malloc((len + 1) * sizeof(FriBidiLevel));
    OctEdBidiRun *runs = (OctEdBidiRun *)malloc((len + 1) * sizeof(OctEdBidiRun));
    EdCluster *clusters = NULL;
    size_t ccnt = 0, ccap = 0;
    int rc = -1;

    if (!u32 || !boff || !types || !levels || !runs) goto cleanup;

    size_t n = 0, p = 0;
    while (p < len) {
        uint32_t cp = 0;
        size_t st = p;
        if (oct_utf8_decode_next(text, len, &p, &cp) <= 0) break;
        boff[n] = st;
        u32[n++] = cp;
    }
    boff[n] = len;
    if (n == 0) { rc = 0; goto cleanup; }

    fribidi_get_bidi_types(u32, (FriBidiStrIndex)n, types);
    FriBidiParType ptype = (dir_mode == OCT_DIR_RTL) ? FRIBIDI_PAR_RTL
                         : (dir_mode == OCT_DIR_LTR) ? FRIBIDI_PAR_LTR
                         : fribidi_get_par_direction(types, (FriBidiStrIndex)n);
    if (!fribidi_get_par_embedding_levels(types, (FriBidiStrIndex)n, &ptype, levels))
        memset(levels, 0, n * sizeof(*levels));

    size_t nr = 0;
    for (size_t i = 0; i < n; ) {
        size_t j = i;
        bool ar = false;
        while (j < n && levels[j] == levels[i]) {
            if (oct_cp_is_arabic_script(u32[j])) ar = true;
            j++;
        }
        runs[nr].bs = boff[i];
        runs[nr].be = boff[j];
        runs[nr].level = (int)levels[i];
        runs[nr].arabic = ar;
        nr++;
        i = j;
    }

    /* UAX #9 L2 visual run reorder */
    int max_l = 0, min_odd = 1000;
    for (size_t i = 0; i < nr; i++) {
        if (runs[i].level > max_l) max_l = runs[i].level;
        if ((runs[i].level & 1) && runs[i].level < min_odd) min_odd = runs[i].level;
    }
    for (int lvl = max_l; min_odd <= max_l && lvl >= min_odd; lvl--) {
        for (size_t i = 0; i < nr; ) {
            if (runs[i].level >= lvl) {
                size_t j = i;
                while (j + 1 < nr && runs[j + 1].level >= lvl) j++;
                for (size_t a = i, b = j; a < b; a++, b--) {
                    OctEdBidiRun tmp = runs[a]; runs[a] = runs[b]; runs[b] = tmp;
                }
                i = j + 1;
            } else {
                i++;
            }
        }
    }

    double pen_x = 0.0;
    for (size_t ri = 0; ri < nr; ri++) {
        const OctEdBidiRun *run = &runs[ri];
        bool is_rtl = (run->level & 1) != 0;
        hb_buffer_t *buf = hb_buffer_create();
        if (!buf) goto cleanup;

        hb_buffer_add_utf8(buf, text, (int)len, (unsigned int)run->bs, (int)(run->be - run->bs));
        hb_buffer_set_direction(buf, is_rtl ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
        hb_buffer_set_cluster_level(buf, HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES);
        if (run->arabic) {
            hb_buffer_set_script(buf, HB_SCRIPT_ARABIC);
            hb_buffer_set_language(buf, hb_language_from_string("fa", -1));
        } else {
            hb_buffer_set_script(buf, HB_SCRIPT_LATIN);
        }
        hb_shape(font->hb_font, buf, NULL, 0);

        unsigned int gcnt = 0, pcnt = 0;
        const hb_glyph_info_t *gi = hb_buffer_get_glyph_infos(buf, &gcnt);
        const hb_glyph_position_t *gp = hb_buffer_get_glyph_positions(buf, &pcnt);

        if (gcnt > 0 && gcnt == pcnt) {
            size_t run_c_start = ccnt;
            unsigned int idx = 0;
            while (idx < gcnt) {
                uint32_t cl = gi[idx].cluster;
                double cx0 = pen_x;
                while (idx < gcnt && gi[idx].cluster == cl) {
                    pen_x += (double)gp[idx].x_advance / 64.0;
                    idx++;
                }
                double cx1 = pen_x;
                if (ccnt == ccap) {
                    size_t ncap = ccap ? ccap * 2 : 64;
                    EdCluster *nc = (EdCluster *)realloc(clusters, ncap * sizeof(EdCluster));
                    if (!nc) { hb_buffer_destroy(buf); goto cleanup; }
                    clusters = nc;
                    ccap = ncap;
                }
                clusters[ccnt].bs = (size_t)cl;
                clusters[ccnt].be = run->be; /* refined below */
                clusters[ccnt].x0 = cx0;
                clusters[ccnt].x1 = cx1;
                clusters[ccnt].is_rtl = is_rtl;
                ccnt++;
            }

            /* Assign accurate cluster_end byte offsets inside this run.
             * In LTR runs, bs increases from run_c_start..ccnt-1.
             * In RTL runs, bs decreases from run_c_start..ccnt-1. */
            if (!is_rtl) {
                for (size_t k = run_c_start; k < ccnt; k++) {
                    clusters[k].be = (k + 1 < ccnt) ? clusters[k + 1].bs : run->be;
                    if (clusters[k].be < clusters[k].bs) clusters[k].be = run->be;
                }
            } else {
                for (size_t k = run_c_start; k < ccnt; k++) {
                    clusters[k].be = (k > run_c_start) ? clusters[k - 1].bs : run->be;
                    if (clusters[k].be < clusters[k].bs) clusters[k].be = run->be;
                }
            }
        }
        hb_buffer_destroy(buf);
    }

    if (out_total_w) *out_total_w = pen_x;
    rc = 0;

cleanup:
    free(u32); free(boff); free(types); free(levels); free(runs);
    if (rc != 0) { free(clusters); return -1; }
    *out_clusters = clusters;
    *out_count = ccnt;
    return 0;
}

/* Computes exact pixel X for caret at byte offset `rel` within a visual line. */
static double ed_caret_x_from_clusters(
    const EdCluster *clusters,
    size_t nclusters,
    size_t line_len,
    size_t rel,
    double line_x
) {
    if (nclusters == 0 || line_len == 0) return line_x;

    if (rel >= line_len) {
        /* End of visual line: find the cluster with largest `be` (logical end) */
        size_t best = 0;
        for (size_t i = 1; i < nclusters; i++) {
            if (clusters[i].be >= clusters[best].be) best = i;
        }
        return line_x + (clusters[best].is_rtl ? clusters[best].x0 : clusters[best].x1);
    }

    for (size_t i = 0; i < nclusters; i++) {
        if (rel >= clusters[i].bs && rel < clusters[i].be) {
            size_t span = clusters[i].be - clusters[i].bs;
            double frac = (span > 0) ? ((double)(rel - clusters[i].bs) / (double)span) : 0.0;
            if (clusters[i].is_rtl) {
                return line_x + clusters[i].x1 - frac * (clusters[i].x1 - clusters[i].x0);
            } else {
                return line_x + clusters[i].x0 + frac * (clusters[i].x1 - clusters[i].x0);
            }
        }
    }

    /* Fallback: nearest preceding cluster */
    size_t best = 0;
    for (size_t i = 0; i < nclusters; i++) {
        if (clusters[i].bs <= rel && clusters[i].bs >= clusters[best].bs) best = i;
    }
    return line_x + (clusters[best].is_rtl ? clusters[best].x0 : clusters[best].x1);
}

/* Maps a visual click pixel X (canvas coordinate) to byte offset within the visual line. */
static __attribute__((unused)) size_t ed_hit_test_clusters(
    const EdCluster *clusters,
    size_t nclusters,
    size_t line_len,
    double line_x,
    double click_x
) {
    if (nclusters == 0 || line_len == 0) return 0;
    double rx = click_x - line_x;

    if (rx <= clusters[0].x0) {
        return clusters[0].is_rtl ? clusters[0].be : clusters[0].bs;
    }
    if (rx >= clusters[nclusters - 1].x1) {
        return clusters[nclusters - 1].is_rtl ? clusters[nclusters - 1].bs : clusters[nclusters - 1].be;
    }

    for (size_t i = 0; i < nclusters; i++) {
        if (rx >= clusters[i].x0 && rx <= clusters[i].x1) {
            double mid = 0.5 * (clusters[i].x0 + clusters[i].x1);
            if (clusters[i].is_rtl) {
                return (rx >= mid) ? clusters[i].bs : clusters[i].be;
            } else {
                return (rx <= mid) ? clusters[i].bs : clusters[i].be;
            }
        }
    }
    return line_len;
}

/* Measure a slice [s, s+n) with exact engine parameters */
static int ed_measure_slice(
    OctTTFFont *font, const char *s, size_t n, int font_size,
    OctTextDir dir_mode, bool bold, bool italic, bool underline, bool strike
) {
    if (n == 0) return 0;
    char stack_buf[256];
    char *tmp = (n < sizeof(stack_buf)) ? stack_buf : (char *)malloc(n + 1);
    if (!tmp) return 0;
    memcpy(tmp, s, n);
    tmp[n] = '\0';
    font->text_dir = dir_mode;
    int w = oct_get_text_width(font, tmp, font_size, bold, italic, underline, strike);
    if (tmp != stack_buf) free(tmp);
    return w;
}

/* Byte-offset-preserving proportional wrapper:
 * Every byte in [0, para.len] belongs to a visual line without eating spaces! */
static int ed_build_visual_layout(
    const OctEdDoc *doc,
    OctTTFFont *font,
    int font_size,
    OctWrapMode wrap_mode,
    int wrap_px,
    OctAlign align,
    bool align_explicit,
    OctTextDir dir_mode,
    bool bold, bool italic, bool underline, bool strike,
    double start_x,
    int canvas_px_w,
    OctEdVisLayout *out_layout
) {
    memset(out_layout, 0, sizeof(*out_layout));
    bool enable_wrap = (wrap_mode != OCT_WRAP_NONE);
    int max_w = 0;
    if (wrap_mode == OCT_WRAP_COLS) {
        max_w = canvas_px_w - (int)start_x - 4;
        if (max_w < 16) max_w = canvas_px_w;
    } else if (wrap_mode == OCT_WRAP_PX) {
        max_w = (wrap_px > 0) ? wrap_px : (canvas_px_w - (int)start_x - 4);
    }
    int align_box_w = (wrap_mode == OCT_WRAP_PX && wrap_px > 0)
                        ? wrap_px : (canvas_px_w - (int)start_x - 4);
    if (align_box_w < 0) align_box_w = 0;

    for (size_t pi = 0; pi < doc->nparas; pi++) {
        const OctEdPara *para = &doc->paras[pi];
        OctTextDir pdir = ed_resolve_para_dir(para->data, para->len, dir_mode);
        OctAlign eff_align = align_explicit ? align
                           : ((pdir == OCT_DIR_RTL) ? OCT_ALIGN_RIGHT : OCT_ALIGN_LEFT);

        if (para->len == 0 || !enable_wrap || max_w <= 0) {
            int lw = ed_measure_slice(font, para->data, para->len, font_size, pdir,
                                      bold, italic, underline, strike);
            double lx = start_x;
            if (eff_align == OCT_ALIGN_RIGHT) lx = start_x + (double)(align_box_w - lw);
            else if (eff_align == OCT_ALIGN_CENTER) lx = start_x + (double)(align_box_w - lw) * 0.5;
            if (lx < 0.0) lx = 0.0;
            OctEdVisLine vl = { pi, 0, para->len, lx, lw, pdir };
            if (ed_vis_layout_push(out_layout, vl) != 0) { ed_vis_layout_free(out_layout); return -1; }
            continue;
        }

        size_t pos = 0;
        while (pos < para->len) {
            /* Binary/progressive fit preserving word boundaries when possible */
            size_t end = pos;
            size_t last_break = pos;
            int fitted_w = 0;

            while (end < para->len) {
                size_t cl = oct_cluster_len(para->data + end, para->len - end);
                size_t cand = end + cl;
                int cw = ed_measure_slice(font, para->data + pos, cand - pos, font_size, pdir,
                                          bold, italic, underline, strike);
                if (cw > max_w && end > pos) {
                    if (last_break > pos) {
                        end = last_break;
                        fitted_w = ed_measure_slice(font, para->data + pos, end - pos, font_size, pdir,
                                                    bold, italic, underline, strike);
                    }
                    break;
                }
                end = cand;
                fitted_w = cw;
                if (para->data[end - 1] == ' ' || para->data[end - 1] == '\t') {
                    last_break = end;
                }
            }

            if (end == pos) {
                /* Safety: always advance at least one cluster */
                end = pos + oct_cluster_len(para->data + pos, para->len - pos);
                fitted_w = ed_measure_slice(font, para->data + pos, end - pos, font_size, pdir,
                                            bold, italic, underline, strike);
            }

            double lx = start_x;
            if (eff_align == OCT_ALIGN_RIGHT) lx = start_x + (double)(align_box_w - fitted_w);
            else if (eff_align == OCT_ALIGN_CENTER) lx = start_x + (double)(align_box_w - fitted_w) * 0.5;
            if (canvas_px_w > 0 && fitted_w > 0) {
                double max_lx = (double)canvas_px_w - (double)fitted_w - 2.0;
                if (max_lx < 0.0) max_lx = 0.0;
                if (lx > max_lx) lx = max_lx;
            }
            if (lx < 0.0) lx = 0.0;

            OctEdVisLine vl = { pi, pos, end, lx, fitted_w, pdir };
            if (ed_vis_layout_push(out_layout, vl) != 0) { ed_vis_layout_free(out_layout); return -1; }
            pos = end;
        }
    }
    return 0;
}

static size_t ed_find_cursor_vis_line(const OctEdVisLayout *vl, OctEdPos cur) {
    size_t fallback = 0;
    for (size_t i = 0; i < vl->count; i++) {
        if (vl->items[i].para_idx != cur.para) continue;
        fallback = i;
        bool is_last_of_para = (i + 1 >= vl->count || vl->items[i + 1].para_idx != cur.para);
        if (cur.off >= vl->items[i].byte_start &&
            (cur.off < vl->items[i].byte_end || (is_last_of_para && cur.off <= vl->items[i].byte_end))) {
            return i;
        }
    }
    return fallback;
}


static void ed_draw_caret_on_canvas(const OctEditWidget *w, OctantCanvas *canvas,
                                    double cx, double cy, int line_h, bool rtl_flag) {
    int ix = (int)floor(cx + 0.5);
    int iy0 = (int)floor(cy);
    int iy1 = iy0 + line_h - 1;
    if (ix < 0) ix = 0;
    if ((size_t)ix >= canvas->px_w) ix = (int)canvas->px_w - 1;

    int thick = (w->font_size >= 18) ? 2 : 1;
    for (int y = iy0; y <= iy1; y++) {
        for (int t = 0; t < thick; t++) {
            oct_canvas_set_pixel(canvas, ix + t, y, w->caret_fg);
        }
    }
    int dir = rtl_flag ? -1 : 1;
    oct_canvas_set_pixel(canvas, ix + dir, iy0, w->caret_fg);
    oct_canvas_set_pixel(canvas, ix + dir * 2, iy0, w->caret_fg);
    oct_canvas_set_pixel(canvas, ix + dir, iy0 + 1, w->caret_fg);
}

void oct_ed_widget_render_canvas(OctEditWidget *w, OctTTFFont *font, OctantCanvas *canvas) {
    if (!w || !font || !font->initialized || !canvas || !canvas->bits) return;

    ed_vis_layout_free(&w->vlayout);
    ed_build_visual_layout(
        &w->doc, font, w->font_size,
        w->wrap_mode, w->wrap_px,
        w->align, w->align_explicit, w->dir_mode,
        w->bold, w->italic, w->underline, w->strike,
        2.0, (int)canvas->px_w,
        &w->vlayout
    );

    int line_h = oct_get_text_height(font, "A", w->font_size,
                                     w->bold, w->italic, w->underline, w->strike);
    if (line_h <= 0) line_h = w->font_size + 2;

    size_t vis_cap = (canvas->px_h > 4) ? ((canvas->px_h - 4) / (size_t)line_h) : 1;
    if (vis_cap < 1) vis_cap = 1;
    size_t cur_vl = ed_find_cursor_vis_line(&w->vlayout, w->doc.cur);
    if (cur_vl < w->scroll_row) w->scroll_row = cur_vl;
    else if (cur_vl >= w->scroll_row + vis_cap) w->scroll_row = cur_vl - vis_cap + 1;

    oct_canvas_clear(canvas, w->fg, w->bg);

    OctEdPos sel_a = {0, 0}, sel_b = {0, 0};
    bool has_sel = oct_ed_doc_get_sel_range(&w->doc, &sel_a, &sel_b);

    double y = 2.0;
    for (size_t vi = w->scroll_row; vi < w->vlayout.count; vi++) {
        if (y >= (double)canvas->px_h) break;
        const OctEdVisLine *vl = &w->vlayout.items[vi];
        const OctEdPara *para = &w->doc.paras[vl->para_idx];
        size_t slen = vl->byte_end - vl->byte_start;

        char stack_s[512];
        char *line_str = (slen < sizeof(stack_s)) ? stack_s : (char *)malloc(slen + 1);
        if (!line_str) break;
        if (slen > 0) memcpy(line_str, para->data + vl->byte_start, slen);
        line_str[slen] = '\0';

        EdCluster *clusters = NULL;
        size_t nclusters = 0;
        if (((vi == cur_vl) || has_sel) && slen > 0) {
            ed_shape_clusters(font, line_str, slen, w->font_size, vl->resolved_dir,
                              &clusters, &nclusters, NULL);
        }

        if (has_sel && vl->para_idx >= sel_a.para && vl->para_idx <= sel_b.para) {
            size_t s0 = (vl->para_idx == sel_a.para) ? sel_a.off : 0;
            size_t s1 = (vl->para_idx == sel_b.para) ? sel_b.off : para->len;
            if (s0 < vl->byte_start) s0 = vl->byte_start;
            if (s1 > vl->byte_end) s1 = vl->byte_end;
            if (s1 > s0 && nclusters > 0) {
                size_t rel0 = s0 - vl->byte_start;
                size_t rel1 = s1 - vl->byte_start;
                int cy0 = ed_clamp_int((int)y / 4, 0, (int)canvas->rows);
                int cy1 = ed_clamp_int(((int)y + line_h + 3) / 4, 0, (int)canvas->rows);
                for (size_t ci = 0; ci < nclusters; ci++) {
                    if (clusters[ci].be > rel0 && clusters[ci].bs < rel1) {
                        int cx0 = ed_clamp_int((int)floor(vl->line_x + clusters[ci].x0) / 2, 0, (int)canvas->cols);
                        int cx1 = ed_clamp_int((int)ceil(vl->line_x + clusters[ci].x1 + 1.0) / 2, 0, (int)canvas->cols);
                        for (int r = cy0; r < cy1; r++)
                            for (int c = cx0; c < cx1; c++)
                                oct_canvas_set_cell_bg(canvas, (size_t)c, (size_t)r, w->sel_bg);
                    }
                }
            }
        }

        if (slen > 0) {
            font->text_dir = vl->resolved_dir;
            oct_draw_single_line_on_octant(
                canvas, font, line_str,
                vl->line_x, y, w->font_size,
                w->bold, w->italic, w->underline, w->strike,
                w->fg, NULL
            );
        }

        if (w->focused && vi == cur_vl) {
            size_t rel = (w->doc.cur.off >= vl->byte_start) ? (w->doc.cur.off - vl->byte_start) : 0;
            if (rel > slen) rel = slen;
            double cx = ed_caret_x_from_clusters(clusters, nclusters, slen, rel, vl->line_x);
            bool rtl_flag = oct_ed_layout_is_rtl(w->layout) ||
                            (w->dir_mode == OCT_DIR_RTL) ||
                            (w->dir_mode == OCT_DIR_AUTO && vl->resolved_dir == OCT_DIR_RTL);
            ed_draw_caret_on_canvas(w, canvas, cx, y, line_h, rtl_flag);
        }

        free(clusters);
        if (line_str != stack_s) free(line_str);
        y += (double)line_h;
    }
}

void oct_ed_widget_render_octant_grid(
    OctEditWidget *w,
    OctTTFFont *font,
    OctCellGrid *grid,
    int dst_col, int dst_row,
    int box_cols, int box_rows
) {
    if (!w || !font || !grid || box_cols <= 0 || box_rows <= 0) return;
    OctantCanvas canvas;
    if (oct_canvas_init(&canvas, (size_t)box_cols, (size_t)box_rows) != 0) return;
    oct_ed_widget_render_canvas(w, font, &canvas);
    oct_canvas_blit_to_grid(&canvas, grid, dst_col, dst_row);
    oct_canvas_free(&canvas);
}
#endif /* !OCTANT_NO_TTF */
