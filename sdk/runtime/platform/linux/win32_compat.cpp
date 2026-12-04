// breakdown-recomp patch (native Linux build): the Win32 stand-ins of platform/linux/include/windows.h that need code
#include <windows.h>

#include <SDL3/SDL.h>

#include <string>

namespace win32compat {

// wchar_t is UTF-32 on Linux
std::string Utf8(const wchar_t* w) {
    std::string s;
    if (!w) return s;
    for (; *w; w++) {
        uint32_t c = uint32_t(*w);
        if (c < 0x80) {
            s += char(c);
        } else if (c < 0x800) {
            s += char(0xC0 | (c >> 6));
            s += char(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            s += char(0xE0 | (c >> 12));
            s += char(0x80 | ((c >> 6) & 0x3F));
            s += char(0x80 | (c & 0x3F));
        } else {
            s += char(0xF0 | (c >> 18));
            s += char(0x80 | ((c >> 12) & 0x3F));
            s += char(0x80 | ((c >> 6) & 0x3F));
            s += char(0x80 | (c & 0x3F));
        }
    }
    return s;
}

std::wstring Wide(const char* s) {
    std::wstring w;
    if (!s) return w;
    const unsigned char* p = reinterpret_cast<const unsigned char*>(s);
    while (*p) {
        uint32_t c = *p++;
        int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (more) c &= 0x3F >> more;
        for (; more && (*p & 0xC0) == 0x80; more--) c = (c << 6) | (*p++ & 0x3F);
        w += wchar_t(c);
    }
    return w;
}

int MessageBox(void* window, const std::string& text, const std::string& caption, unsigned flags) {
    SDL_MessageBoxButtonData yes_no[2] = {
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, IDYES, "Yes"},
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, IDNO, "No"},
    };
    SDL_MessageBoxButtonData ok_cancel[2] = {
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, IDOK, "OK"},
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, IDCANCEL, "Cancel"},
    };
    SDL_MessageBoxButtonData ok[1] = {
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, IDOK, "OK"},
    };
    unsigned kind = flags & 0xF;
    if (flags & MB_DEFBUTTON2) {  // the second button takes Return
        yes_no[0].flags = 0;
        yes_no[1].flags |= SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT;
        ok_cancel[0].flags = 0;
        ok_cancel[1].flags |= SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT;
    }
    SDL_MessageBoxData data{};
    unsigned icon = flags & 0xF0;
    data.flags = icon == MB_ICONERROR ? SDL_MESSAGEBOX_ERROR
                 : icon == MB_ICONWARNING ? SDL_MESSAGEBOX_WARNING
                                          : SDL_MESSAGEBOX_INFORMATION;
    data.window = static_cast<SDL_Window*>(window);
    data.title = caption.c_str();
    data.message = text.c_str();
    if (kind == MB_YESNO || kind == MB_YESNOCANCEL) {
        data.buttons = yes_no;
        data.numbuttons = 2;
    } else if (kind == MB_OKCANCEL) {
        data.buttons = ok_cancel;
        data.numbuttons = 2;
    } else {
        data.buttons = ok;
        data.numbuttons = 1;
    }
    int pressed = 0;
    if (!SDL_ShowMessageBox(&data, &pressed)) {
        std::fprintf(stderr, "%s: %s\n", caption.c_str(), text.c_str());
        return kind == MB_YESNO ? IDNO : IDOK;
    }
    return pressed < 0 ? (kind == MB_YESNO ? IDNO : IDCANCEL) : pressed;
}

namespace {
SDL_Scancode Scancode(int vk) {
    if (vk >= 'A' && vk <= 'Z') return SDL_Scancode(SDL_SCANCODE_A + (vk - 'A'));
    if (vk >= '1' && vk <= '9') return SDL_Scancode(SDL_SCANCODE_1 + (vk - '1'));
    if (vk == '0') return SDL_SCANCODE_0;
    if (vk >= VK_F1 && vk <= VK_F12) return SDL_Scancode(SDL_SCANCODE_F1 + (vk - VK_F1));
    if (vk >= VK_NUMPAD0 + 1 && vk <= VK_NUMPAD0 + 9) return SDL_Scancode(SDL_SCANCODE_KP_1 + (vk - VK_NUMPAD0 - 1));
    switch (vk) {
        case VK_BACK: return SDL_SCANCODE_BACKSPACE;
        case VK_TAB: return SDL_SCANCODE_TAB;
        case VK_RETURN: return SDL_SCANCODE_RETURN;
        case VK_PAUSE: return SDL_SCANCODE_PAUSE;
        case VK_CAPITAL: return SDL_SCANCODE_CAPSLOCK;
        case VK_ESCAPE: return SDL_SCANCODE_ESCAPE;
        case VK_SPACE: return SDL_SCANCODE_SPACE;
        case VK_PRIOR: return SDL_SCANCODE_PAGEUP;
        case VK_NEXT: return SDL_SCANCODE_PAGEDOWN;
        case VK_END: return SDL_SCANCODE_END;
        case VK_HOME: return SDL_SCANCODE_HOME;
        case VK_LEFT: return SDL_SCANCODE_LEFT;
        case VK_UP: return SDL_SCANCODE_UP;
        case VK_RIGHT: return SDL_SCANCODE_RIGHT;
        case VK_DOWN: return SDL_SCANCODE_DOWN;
        case VK_INSERT: return SDL_SCANCODE_INSERT;
        case VK_DELETE: return SDL_SCANCODE_DELETE;
        case VK_LWIN: return SDL_SCANCODE_LGUI;
        case VK_RWIN: return SDL_SCANCODE_RGUI;
        case VK_NUMPAD0: return SDL_SCANCODE_KP_0;
        case VK_MULTIPLY: return SDL_SCANCODE_KP_MULTIPLY;
        case VK_ADD: return SDL_SCANCODE_KP_PLUS;
        case VK_SUBTRACT: return SDL_SCANCODE_KP_MINUS;
        case VK_DECIMAL: return SDL_SCANCODE_KP_PERIOD;
        case VK_DIVIDE: return SDL_SCANCODE_KP_DIVIDE;
        case VK_LSHIFT: return SDL_SCANCODE_LSHIFT;
        case VK_RSHIFT: return SDL_SCANCODE_RSHIFT;
        case VK_LCONTROL: return SDL_SCANCODE_LCTRL;
        case VK_RCONTROL: return SDL_SCANCODE_RCTRL;
        case VK_LMENU: return SDL_SCANCODE_LALT;
        case VK_RMENU: return SDL_SCANCODE_RALT;
        case VK_OEM_1: return SDL_SCANCODE_SEMICOLON;
        case VK_OEM_PLUS: return SDL_SCANCODE_EQUALS;
        case VK_OEM_COMMA: return SDL_SCANCODE_COMMA;
        case VK_OEM_MINUS: return SDL_SCANCODE_MINUS;
        case VK_OEM_PERIOD: return SDL_SCANCODE_PERIOD;
        case VK_OEM_2: return SDL_SCANCODE_SLASH;
        case VK_OEM_3: return SDL_SCANCODE_GRAVE;
        case VK_OEM_4: return SDL_SCANCODE_LEFTBRACKET;
        case VK_OEM_5: return SDL_SCANCODE_BACKSLASH;
        case VK_OEM_6: return SDL_SCANCODE_RIGHTBRACKET;
        case VK_OEM_7: return SDL_SCANCODE_APOSTROPHE;
        default: return SDL_SCANCODE_UNKNOWN;
    }
}
}  // namespace

bool KeyDown(int vk) {
    if (!SDL_WasInit(SDL_INIT_VIDEO)) return false;
    switch (vk) {
        case VK_LBUTTON: return SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK;
        case VK_RBUTTON: return SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_RMASK;
        case VK_MBUTTON: return SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_MMASK;
        case VK_XBUTTON1: return SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_X1MASK;
        case VK_XBUTTON2: return SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_X2MASK;
        case VK_SHIFT: return KeyDown(VK_LSHIFT) || KeyDown(VK_RSHIFT);
        case VK_CONTROL: return KeyDown(VK_LCONTROL) || KeyDown(VK_RCONTROL);
        case VK_MENU: return KeyDown(VK_LMENU) || KeyDown(VK_RMENU);
        default: break;
    }
    SDL_Scancode sc = Scancode(vk);
    if (sc == SDL_SCANCODE_UNKNOWN) return false;
    int n = 0;
    const bool* keys = SDL_GetKeyboardState(&n);
    return keys && int(sc) < n && keys[sc];
}

void Close(void*) {
    SDL_Event e{};
    e.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&e);
}

}  // namespace win32compat
