#include "keyboard.h"

#include "input.h"

#include <QMap>

namespace aten {
namespace {
// Direct characters from xkeyboard-config 2.49 pc105 default layouts().
// Rows represent base, Shift, AltGr and Shift+AltGr. Spaces mark unmapped
// keys (including dead keys). Each column corresponds to a USB HID usage.
constexpr quint32 usages[] = {
    0x35, 0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2d,
    0x2e, 0x14, 0x1a, 0x08, 0x15, 0x17, 0x1c, 0x18, 0x0c, 0x12, 0x13, 0x2f,
    0x30, 0x31, 4,    0x16, 7,    9,    10,   11,   13,   14,   15,   0x33,
    0x34, 0x64, 0x1d, 0x1b, 6,    0x19, 5,    0x11, 0x10, 0x36, 0x37, 0x38};

const QMap<QString, QStringList>& layouts()
{
    static const QMap<QString, QStringList> table{
        {"gb",
         {QStringLiteral("`1234567890-=qwertyuiop[]#asdfghjkl;'\\zxcvbnm,./"),
          QStringLiteral("¬!\"£$%^&*()_+QWERTYUIOP{}~ASDFGHJKL:@|ZXCVBNM<>?"),
          QStringLiteral("    €                             ł"),
          QStringLiteral("                                  Ł")}},
        {"de",
         {QStringLiteral(" 1234567890ß qwertzuiopü+#asdfghjklöä<yxcvbnm,.-"),
          QStringLiteral("°!\"§$%&/()=? QWERTZUIOPÜ*'ASDFGHJKLÖÄ>YXCVBNM;:_"),
          QStringLiteral("       {[]}\\ @ €        ~         ł  |"),
          QStringLiteral("   £                              Ł")}},
        {"fr",
         {QStringLiteral("²&é\"'(-è_çà)=azertyuiop $*qsdfghjklmù<wxcvbn,;:!"),
          QStringLiteral("~1234567890°+AZERTYUIOP £µQSDFGHJKLM%>WXCVBN?./§"),
          QStringLiteral("   #{[|`\\^@]}  €          @       ł  |ł"),
          QStringLiteral("                                  Ł   Ł")}},
        {"ru",
         {QStringLiteral("ё1234567890-=йцукенгшщзхъ\\фывапролджэ/ячсмитьбю."),
          QStringLiteral("Ё!\"№;%:?*()_+ЙЦУКЕНГШЩЗХЪ/ФЫВАПРОЛДЖЭ|ЯЧСМИТЬБЮ,"),
          QStringLiteral(""),
          QStringLiteral("")}},
        {"ua",
         {QStringLiteral("'1234567890-=йцукенгшщзхїґфівапролджє/ячсмитьбю."),
          QStringLiteral("ʼ!\"№;%:?*()_+ЙЦУКЕНГШЩЗХЇҐФІВАПРОЛДЖЄ|ЯЧСМИТЬБЮ,"),
          QStringLiteral("    $ <> []              \\"),
          QStringLiteral("~   €    {}")}},
        {"nl",
         {QStringLiteral("@1234567890/°qwertyuiop *<asdfghjkl+ ]zxcvbnm,.-"),
          QStringLiteral("§!\"#$%&_()'? QWERTYUIOP |>ASDFGHJKL± [ZXCVBNM;:="),
          QStringLiteral("       £{} \\   €       ~          ł"),
          QStringLiteral("                       ^          Ł `")}},
        {"es",
         {QStringLiteral("º1234567890'¡qwertyuiop +çasdfghjklñ <zxcvbnm,.-"),
          QStringLiteral("ª!\"·$%&/()=?¿QWERTYUIOP *ÇASDFGHJKLÑ >ZXCVBNM;:_"),
          QStringLiteral("\\|@#~  {[]}\\ @ €       []}        ł {|"),
          QStringLiteral("   £                              Ł")}},
        {"it",
         {QStringLiteral("\\1234567890'ìqwertyuiopè+ùasdfghjklòà<zxcvbnm,.-"),
          QStringLiteral("|!\"£$%&/()=?^QWERTYUIOPé*§ASDFGHJKLç°>ZXCVBNM;:_"),
          QStringLiteral("       {[]}`~@ €       []         ł@#"),
          QStringLiteral("                                  Ł")}},
        {"pl",
         {QStringLiteral("`1234567890-=qwertyuiop[]\\asdfghjkl;'<zxcvbnm,./"),
          QStringLiteral("~!@#$%^&*()_+QWERTYUIOP{}|ASDFGHJKL:\">ZXCVBNM<>?"),
          QStringLiteral("     €         ę     ó    ąś      ł   żźć  ń"),
          QStringLiteral("   £           Ę     Ó    ĄŚ      Ł   ŻŹĆ  Ń")}},
    };
    return table;
}
}   // namespace

QStringList keyboardLayouts()
{
    auto names = layouts().keys();
    names.prepend("us");
    return names;
}

QList<quint32> characterKeys(QChar character, const QString& layout)
{
    if (layout == "us" || character == ' ' || character == '\n' ||
        character == '\t')
    {
        bool shift = false;
        const auto key = characterUsage(character, shift);
        if (!key) {
            return {};
        }
        return shift ? QList<quint32>{0xe1, key} : QList<quint32>{key};
    }
    const auto it = layouts().constFind(layout);
    if (it == layouts().cend()) {
        return {};
    }
    unsigned level = 0;
    for (const auto& row: it.value()) {
        const auto index = row.indexOf(character);
        if (index >= 0 && index < qsizetype(std::size(usages))) {
            QList<quint32> keys;
            if (level & 1u) {
                keys.append(0xe1);
            }
            if (level & 2u) {
                keys.append(0xe6);
            }
            keys.append(usages[index]);
            return keys;
        }
        ++level;
    }
    return {};
}
}   // namespace aten
