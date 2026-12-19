#include "system/input/WinInputBackend.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include <QHash>
#include <QMetaObject>
#include <QPoint>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

#ifdef Q_OS_WIN
// Maps Linux EV_KEY codes (matching proto/KeyMap.cc) to Windows virtual key codes.
WORD vkFromEvKey(int code) {
    static const QHash<int, WORD> map = [] {
        QHash<int, WORD> m;
        m.insert(1 /* KEY_ESC */, VK_ESCAPE);
        m.insert(2 /* KEY_1 */, '1');
        m.insert(3 /* KEY_2 */, '2');
        m.insert(4 /* KEY_3 */, '3');
        m.insert(5 /* KEY_4 */, '4');
        m.insert(6 /* KEY_5 */, '5');
        m.insert(7 /* KEY_6 */, '6');
        m.insert(8 /* KEY_7 */, '7');
        m.insert(9 /* KEY_8 */, '8');
        m.insert(10 /* KEY_9 */, '9');
        m.insert(11 /* KEY_0 */, '0');
        m.insert(12 /* KEY_MINUS */, VK_OEM_MINUS);
        m.insert(13 /* KEY_EQUAL */, VK_OEM_PLUS);
        m.insert(14 /* KEY_BACKSPACE */, VK_BACK);
        m.insert(15 /* KEY_TAB */, VK_TAB);
        m.insert(16 /* KEY_Q */, 'Q');
        m.insert(17 /* KEY_W */, 'W');
        m.insert(18 /* KEY_E */, 'E');
        m.insert(19 /* KEY_R */, 'R');
        m.insert(20 /* KEY_T */, 'T');
        m.insert(21 /* KEY_Y */, 'Y');
        m.insert(22 /* KEY_U */, 'U');
        m.insert(23 /* KEY_I */, 'I');
        m.insert(24 /* KEY_O */, 'O');
        m.insert(25 /* KEY_P */, 'P');
        m.insert(26 /* KEY_LEFTBRACE */, VK_OEM_4);
        m.insert(27 /* KEY_RIGHTBRACE */, VK_OEM_6);
        m.insert(28 /* KEY_ENTER */, VK_RETURN);
        m.insert(29 /* KEY_LEFTCTRL */, VK_LCONTROL);
        m.insert(30 /* KEY_A */, 'A');
        m.insert(31 /* KEY_S */, 'S');
        m.insert(32 /* KEY_D */, 'D');
        m.insert(33 /* KEY_F */, 'F');
        m.insert(34 /* KEY_G */, 'G');
        m.insert(35 /* KEY_H */, 'H');
        m.insert(36 /* KEY_J */, 'J');
        m.insert(37 /* KEY_K */, 'K');
        m.insert(38 /* KEY_L */, 'L');
        m.insert(39 /* KEY_SEMICOLON */, VK_OEM_1);
        m.insert(40 /* KEY_APOSTROPHE */, VK_OEM_7);
        m.insert(41 /* KEY_GRAVE */, VK_OEM_3);
        m.insert(42 /* KEY_LEFTSHIFT */, VK_LSHIFT);
        m.insert(43 /* KEY_BACKSLASH */, VK_OEM_5);
        m.insert(44 /* KEY_Z */, 'Z');
        m.insert(45 /* KEY_X */, 'X');
        m.insert(46 /* KEY_C */, 'C');
        m.insert(47 /* KEY_V */, 'V');
        m.insert(48 /* KEY_B */, 'B');
        m.insert(49 /* KEY_N */, 'N');
        m.insert(50 /* KEY_M */, 'M');
        m.insert(51 /* KEY_COMMA */, VK_OEM_COMMA);
        m.insert(52 /* KEY_DOT */, VK_OEM_PERIOD);
        m.insert(53 /* KEY_SLASH */, VK_OEM_2);
        m.insert(54 /* KEY_RIGHTSHIFT */, VK_RSHIFT);
        m.insert(56 /* KEY_LEFTALT */, VK_LMENU);
        m.insert(57 /* KEY_SPACE */, VK_SPACE);
        m.insert(58 /* KEY_CAPSLOCK */, VK_CAPITAL);
        for (int n = 0; n < 10; ++n) m.insert(59 + n, WORD(VK_F1 + n));
        m.insert(69 /* KEY_NUMLOCK */, VK_NUMLOCK);
        m.insert(70 /* KEY_SCROLLLOCK */, VK_SCROLL);
        m.insert(87 /* KEY_F11 */, VK_F11);
        m.insert(88 /* KEY_F12 */, VK_F12);
        m.insert(97 /* KEY_RIGHTCTRL */, VK_RCONTROL);
        m.insert(99 /* KEY_SYSRQ */, VK_SNAPSHOT);
        m.insert(100 /* KEY_RIGHTALT */, VK_RMENU);
        m.insert(102 /* KEY_HOME */, VK_HOME);
        m.insert(103 /* KEY_UP */, VK_UP);
        m.insert(104 /* KEY_PAGEUP */, VK_PRIOR);
        m.insert(105 /* KEY_LEFT */, VK_LEFT);
        m.insert(106 /* KEY_RIGHT */, VK_RIGHT);
        m.insert(107 /* KEY_END */, VK_END);
        m.insert(108 /* KEY_DOWN */, VK_DOWN);
        m.insert(109 /* KEY_PAGEDOWN */, VK_NEXT);
        m.insert(110 /* KEY_INSERT */, VK_INSERT);
        m.insert(111 /* KEY_DELETE */, VK_DELETE);
        m.insert(119 /* KEY_PAUSE */, VK_PAUSE);
        m.insert(125 /* KEY_LEFTMETA */, VK_LWIN);
        m.insert(126 /* KEY_RIGHTMETA */, VK_RWIN);
        m.insert(127 /* KEY_COMPOSE */, VK_APPS);
        for (int n = 0; n < 12; ++n) m.insert(183 + n, WORD(VK_F13 + n));
        return m;
    }();
    return map.value(code, 0);
}

bool isExtendedKey(WORD vk) {
    switch (vk) {
    case VK_RCONTROL:
    case VK_RMENU:
    case VK_INSERT:
    case VK_DELETE:
    case VK_HOME:
    case VK_END:
    case VK_PRIOR:
    case VK_NEXT:
    case VK_LEFT:
    case VK_RIGHT:
    case VK_UP:
    case VK_DOWN:
    case VK_LWIN:
    case VK_RWIN:
    case VK_APPS:
    case VK_SNAPSHOT:
        return true;
    default:
        return false;
    }
}
#endif

} // namespace

WinInputBackend::WinInputBackend(QObject *parent) : IInputBackend(parent) {}

QString WinInputBackend::name() const {
    return u"Windows SendInput"_s;
}

QString WinInputBackend::reach() const {
    return u"all visible desktop windows"_s;
}

void WinInputBackend::typeText(const QString &text, Done done) {
#ifdef Q_OS_WIN
    if (text.isEmpty()) {
        done(QString());
        return;
    }
    const std::u16string utf16 = text.toStdU16String();
    std::vector<INPUT> inputs;
    inputs.reserve(utf16.size() * 2);
    for (const char16_t ch : utf16) {
        if (ch == u'\r') continue;
        if (ch == u'\n') {
            INPUT down{};
            down.type = INPUT_KEYBOARD;
            down.ki.wVk = VK_RETURN;
            INPUT up = down;
            up.ki.dwFlags = KEYEVENTF_KEYUP;
            inputs.push_back(down);
            inputs.push_back(up);
            continue;
        }
        INPUT down{};
        down.type = INPUT_KEYBOARD;
        down.ki.wScan = WORD(ch);
        down.ki.dwFlags = KEYEVENTF_UNICODE;
        INPUT up = down;
        up.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        inputs.push_back(down);
        inputs.push_back(up);
    }
    if (!inputs.empty()) SendInput(UINT(inputs.size()), inputs.data(), sizeof(INPUT));
    done(QString());
#else
    Q_UNUSED(text);
    done(Error{ErrorCode::NotSupported, u"WinInputBackend is only available on Windows."_s});
#endif
}

void WinInputBackend::pressKeys(const QList<int> &keyCodes, Done done) {
#ifdef Q_OS_WIN
    std::vector<WORD> vks;
    vks.reserve(size_t(keyCodes.size()));
    for (const int code : keyCodes) {
        const WORD vk = vkFromEvKey(code);
        if (vk != 0) vks.push_back(vk);
    }
    if (vks.empty()) {
        done(Error{ErrorCode::InvalidArgument, u"No supported Windows virtual keys in chord."_s});
        return;
    }
    std::vector<INPUT> inputs;
    inputs.reserve(vks.size() * 2);
    for (const WORD vk : vks) {
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wVk = vk;
        in.ki.dwFlags = isExtendedKey(vk) ? KEYEVENTF_EXTENDEDKEY : 0;
        inputs.push_back(in);
    }
    for (auto it = vks.rbegin(); it != vks.rend(); ++it) {
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wVk = *it;
        in.ki.dwFlags = KEYEVENTF_KEYUP | (isExtendedKey(*it) ? KEYEVENTF_EXTENDEDKEY : 0);
        inputs.push_back(in);
    }
    SendInput(UINT(inputs.size()), inputs.data(), sizeof(INPUT));
    done(QString());
#else
    Q_UNUSED(keyCodes);
    done(Error{ErrorCode::NotSupported, u"WinInputBackend is only available on Windows."_s});
#endif
}

void WinInputBackend::mouseMove(int dx, int dy, Done done) {
#ifdef Q_OS_WIN
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = dx;
    in.mi.dy = dy;
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    SendInput(1, &in, sizeof(INPUT));
    done(QString());
#else
    Q_UNUSED(dx);
    Q_UNUSED(dy);
    done(Error{ErrorCode::NotSupported, u"WinInputBackend is only available on Windows."_s});
#endif
}

void WinInputBackend::mouseMoveAbs(int x, int y, int screenWidth, int screenHeight, Done done) {
#ifdef Q_OS_WIN
    const int w = std::max(1, screenWidth > 0 ? screenWidth : GetSystemMetrics(SM_CXSCREEN));
    const int h = std::max(1, screenHeight > 0 ? screenHeight : GetSystemMetrics(SM_CYSCREEN));
    const int cx = std::clamp(x, 0, std::max(0, w - 1));
    const int cy = std::clamp(y, 0, std::max(0, h - 1));
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = LONG(std::lround((double(cx) * 65535.0) / double(std::max(1, w - 1))));
    in.mi.dy = LONG(std::lround((double(cy) * 65535.0) / double(std::max(1, h - 1))));
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
    SendInput(1, &in, sizeof(INPUT));
    done(QString());
#else
    Q_UNUSED(x);
    Q_UNUSED(y);
    Q_UNUSED(screenWidth);
    Q_UNUSED(screenHeight);
    done(Error{ErrorCode::NotSupported, u"WinInputBackend is only available on Windows."_s});
#endif
}

void WinInputBackend::mouseClick(int button, int count, Done done) {
#ifdef Q_OS_WIN
    DWORD downFlag = MOUSEEVENTF_LEFTDOWN;
    DWORD upFlag = MOUSEEVENTF_LEFTUP;
    if (button == 2) {
        downFlag = MOUSEEVENTF_RIGHTDOWN;
        upFlag = MOUSEEVENTF_RIGHTUP;
    } else if (button == 3) {
        downFlag = MOUSEEVENTF_MIDDLEDOWN;
        upFlag = MOUSEEVENTF_MIDDLEUP;
    }
    const int clicks = std::clamp(count, 1, 3);
    const auto sendOne = [downFlag, upFlag]() {
        INPUT pair[2]{};
        pair[0].type = INPUT_MOUSE;
        pair[0].mi.dwFlags = downFlag;
        pair[1].type = INPUT_MOUSE;
        pair[1].mi.dwFlags = upFlag;
        SendInput(2, pair, sizeof(INPUT));
    };
    if (clicks == 1) {
        sendOne();
        done(QString());
        return;
    }
    // Space double/triple clicks slightly so Chromium, Electron, and Win32 controls never coalesce them.
    auto donePtr = std::make_shared<Done>(std::move(done));
    const QPointer<WinInputBackend> self(this);
    auto nextClick = std::make_shared<std::function<void(int)>>();
    const std::weak_ptr<std::function<void(int)>> weakNext(nextClick);
    *nextClick = [self, sendOne, clicks, donePtr, weakNext](int idx) {
        if (!self) {
            if (*donePtr) (*donePtr)(Error{ErrorCode::Cancelled, u"Input backend closed during click."_s});
            return;
        }
        sendOne();
        if (idx + 1 >= clicks) {
            if (*donePtr) (*donePtr)(QString());
            return;
        }
        auto keep = weakNext.lock();
        QTimer::singleShot(35, self.data(), [next = idx + 1, keep = std::move(keep)] {
            if (keep && *keep) (*keep)(next);
        });
    };
    (*nextClick)(0);
#else
    Q_UNUSED(button);
    Q_UNUSED(count);
    done(Error{ErrorCode::NotSupported, u"WinInputBackend is only available on Windows."_s});
#endif
}

void WinInputBackend::mouseScroll(int dx, int dy, Done done) {
#ifdef Q_OS_WIN
    std::vector<INPUT> inputs;
    if (dy != 0) {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_WHEEL;
        in.mi.mouseData = DWORD(-dy * WHEEL_DELTA);
        inputs.push_back(in);
    }
    if (dx != 0) {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_HWHEEL;
        in.mi.mouseData = DWORD(dx * WHEEL_DELTA);
        inputs.push_back(in);
    }
    if (!inputs.empty()) SendInput(UINT(inputs.size()), inputs.data(), sizeof(INPUT));
    done(QString());
#else
    Q_UNUSED(dx);
    Q_UNUSED(dy);
    done(Error{ErrorCode::NotSupported, u"WinInputBackend is only available on Windows."_s});
#endif
}

void WinInputBackend::mouseDrag(int fromX, int fromY, int toX, int toY, int screenWidth, int screenHeight, int button,
                                Done done) {
#ifdef Q_OS_WIN
    // Primary-monitor absolute coordinates matching mouseMoveAbs and ScreenStream (QGuiApplication::primaryScreen()).
    const int w = std::max(1, screenWidth > 0 ? screenWidth : GetSystemMetrics(SM_CXSCREEN));
    const int h = std::max(1, screenHeight > 0 ? screenHeight : GetSystemMetrics(SM_CYSCREEN));
    const auto toAbsX = [w](int x) {
        const int clamped = std::clamp(x, 0, std::max(0, w - 1));
        return LONG(std::lround((double(clamped) * 65535.0) / double(std::max(1, w - 1))));
    };
    const auto toAbsY = [h](int y) {
        const int clamped = std::clamp(y, 0, std::max(0, h - 1));
        return LONG(std::lround((double(clamped) * 65535.0) / double(std::max(1, h - 1))));
    };

    DWORD downFlag = MOUSEEVENTF_LEFTDOWN;
    DWORD upFlag = MOUSEEVENTF_LEFTUP;
    if (button == 2) {
        downFlag = MOUSEEVENTF_RIGHTDOWN;
        upFlag = MOUSEEVENTF_RIGHTUP;
    } else if (button == 3) {
        downFlag = MOUSEEVENTF_MIDDLEDOWN;
        upFlag = MOUSEEVENTF_MIDDLEUP;
    }

    struct DragState {
        QList<QPoint> points;
        DWORD downFlag{MOUSEEVENTF_LEFTDOWN};
        DWORD upFlag{MOUSEEVENTF_LEFTUP};
        Done done;
    };
    auto state = std::make_shared<DragState>();
    state->downFlag = downFlag;
    state->upFlag = upFlag;
    state->done = std::move(done);

    constexpr int kSteps = 6;
    const int steps = (fromX == toX && fromY == toY) ? 1 : kSteps;
    state->points.reserve(steps);
    for (int i = 1; i <= steps; ++i) {
        state->points.append(QPoint(fromX + (toX - fromX) * i / steps, fromY + (toY - fromY) * i / steps));
    }

    // 1. Move to drag start immediately.
    INPUT startMove{};
    startMove.type = INPUT_MOUSE;
    startMove.mi.dx = toAbsX(fromX);
    startMove.mi.dy = toAbsY(fromY);
    startMove.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
    SendInput(1, &startMove, sizeof(INPUT));

    // 2. Pace button down, interpolated motion, and release across short ticks so Electron, Chrome,
    //    Explorer, and canvas apps reliably process the drag gesture (matching Linux behavior).
    const QPointer<WinInputBackend> self(this);
    auto stepMove = std::make_shared<std::function<void(qsizetype)>>();
    const std::weak_ptr<std::function<void(qsizetype)>> weakStep(stepMove);
    *stepMove = [self, state, toAbsX, toAbsY, weakStep](qsizetype idx) {
        if (!self) {
            INPUT rel{};
            rel.type = INPUT_MOUSE;
            rel.mi.dwFlags = state->upFlag;
            SendInput(1, &rel, sizeof(INPUT));
            if (state->done) state->done(Error{ErrorCode::Cancelled, u"Input backend closed during drag."_s});
            return;
        }
        if (idx >= state->points.size()) {
            INPUT rel{};
            rel.type = INPUT_MOUSE;
            rel.mi.dwFlags = state->upFlag;
            SendInput(1, &rel, sizeof(INPUT));
            if (state->done) state->done(QString());
            return;
        }
        const QPoint pt = state->points.at(idx);
        INPUT mv{};
        mv.type = INPUT_MOUSE;
        mv.mi.dx = toAbsX(pt.x());
        mv.mi.dy = toAbsY(pt.y());
        mv.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
        SendInput(1, &mv, sizeof(INPUT));

        auto keep = weakStep.lock();
        QTimer::singleShot(16, self.data(), [next = idx + 1, keep = std::move(keep)] {
            if (keep && *keep) (*keep)(next);
        });
    };

    QTimer::singleShot(25, this, [self, state, stepMove] {
        if (!self) {
            if (state->done) state->done(Error{ErrorCode::Cancelled, u"Input backend closed during drag."_s});
            return;
        }
        INPUT press{};
        press.type = INPUT_MOUSE;
        press.mi.dwFlags = state->downFlag;
        SendInput(1, &press, sizeof(INPUT));
        QTimer::singleShot(16, self.data(), [stepMove] {
            if (stepMove && *stepMove) (*stepMove)(0);
        });
    });
#else
    Q_UNUSED(fromX);
    Q_UNUSED(fromY);
    Q_UNUSED(toX);
    Q_UNUSED(toY);
    Q_UNUSED(screenWidth);
    Q_UNUSED(screenHeight);
    Q_UNUSED(button);
    done(Error{ErrorCode::NotSupported, u"WinInputBackend is only available on Windows."_s});
#endif
}

} // namespace nexa
