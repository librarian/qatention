#pragma once
#include <QString>
#include <Qt>

namespace aten {
// Semantic US-keyboard fallback. Physical layout support is deliberately
// isolated here.
inline quint32 usageFor(int key)
{
    if (key >= Qt::Key_A && key <= Qt::Key_Z) {
        return quint32(4 + key - Qt::Key_A);
    }
    if (key >= Qt::Key_1 && key <= Qt::Key_9) {
        return quint32(0x1e + key - Qt::Key_1);
    }
    if (key >= Qt::Key_F1 && key <= Qt::Key_F12) {
        return quint32(0x3a + key - Qt::Key_F1);
    }
    switch (key) {
        case Qt::Key_0:
        case Qt::Key_ParenRight:
            return 0x27;
        case Qt::Key_Exclam:
            return 0x1e;
        case Qt::Key_At:
            return 0x1f;
        case Qt::Key_NumberSign:
            return 0x20;
        case Qt::Key_Dollar:
            return 0x21;
        case Qt::Key_Percent:
            return 0x22;
        case Qt::Key_AsciiCircum:
            return 0x23;
        case Qt::Key_Ampersand:
            return 0x24;
        case Qt::Key_Asterisk:
            return 0x25;
        case Qt::Key_ParenLeft:
            return 0x26;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            return 0x28;
        case Qt::Key_Escape:
            return 0x29;
        case Qt::Key_Backspace:
            return 0x2a;
        case Qt::Key_Tab:
        case Qt::Key_Backtab:
            return 0x2b;
        case Qt::Key_Space:
            return 0x2c;
        case Qt::Key_Minus:
        case Qt::Key_Underscore:
            return 0x2d;
        case Qt::Key_Equal:
        case Qt::Key_Plus:
            return 0x2e;
        case Qt::Key_BracketLeft:
        case Qt::Key_BraceLeft:
            return 0x2f;
        case Qt::Key_BracketRight:
        case Qt::Key_BraceRight:
            return 0x30;
        case Qt::Key_Backslash:
        case Qt::Key_Bar:
            return 0x31;
        case Qt::Key_Semicolon:
        case Qt::Key_Colon:
            return 0x33;
        case Qt::Key_Apostrophe:
        case Qt::Key_QuoteDbl:
            return 0x34;
        case Qt::Key_QuoteLeft:
        case Qt::Key_AsciiTilde:
            return 0x35;
        case Qt::Key_Comma:
        case Qt::Key_Less:
            return 0x36;
        case Qt::Key_Period:
        case Qt::Key_Greater:
            return 0x37;
        case Qt::Key_Slash:
        case Qt::Key_Question:
            return 0x38;
        case Qt::Key_CapsLock:
            return 0x39;
        case Qt::Key_ScrollLock:
            return 0x47;
        case Qt::Key_NumLock:
            return 0x53;
        case Qt::Key_Print:
            return 0x46;
        case Qt::Key_Pause:
            return 0x48;
        case Qt::Key_Insert:
            return 0x49;
        case Qt::Key_Home:
            return 0x4a;
        case Qt::Key_PageUp:
            return 0x4b;
        case Qt::Key_Delete:
            return 0x4c;
        case Qt::Key_End:
            return 0x4d;
        case Qt::Key_PageDown:
            return 0x4e;
        case Qt::Key_Right:
            return 0x4f;
        case Qt::Key_Left:
            return 0x50;
        case Qt::Key_Down:
            return 0x51;
        case Qt::Key_Up:
            return 0x52;
        case Qt::Key_Control:
            return 0xe0;
        case Qt::Key_Shift:
            return 0xe1;
        case Qt::Key_Alt:
            return 0xe2;
        case Qt::Key_Meta:
            return 0xe3;
        case Qt::Key_AltGr:
            return 0xe6;
        default:
            return 0;
    }
}

inline quint32 characterUsage(QChar c, bool& shift)
{
    shift = false;
    if (c >= 'a' && c <= 'z') {
        return 4 + c.unicode() - 'a';
    }
    if (c >= 'A' && c <= 'Z') {
        shift = true;
        return 4 + c.unicode() - 'A';
    }
    if (c >= '1' && c <= '9') {
        return 0x1e + c.unicode() - '1';
    }
    if (c == '0') {
        return 0x27;
    }
    if (c == ' ') {
        return 0x2c;
    }
    if (c == '\t') {
        return 0x2b;
    }
    if (c == '\n') {
        return 0x28;
    }
    const QString normal =
                      QStringLiteral("1234567890-=[]\\;'") + QChar(96) + ",./",
                  upper = "!@#$%^&*()_+{}|:\"~<>?";
    const quint32 usages[] = {0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23, 0x24,
                              0x25, 0x26, 0x27, 0x2d, 0x2e, 0x2f, 0x30,
                              0x31, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38};
    int i = normal.indexOf(c);
    if (i >= 0) {
        return usages[i];
    }
    i = upper.indexOf(c);
    if (i >= 0) {
        shift = true;
        return usages[i];
    }
    return 0;
}
}   // namespace aten
