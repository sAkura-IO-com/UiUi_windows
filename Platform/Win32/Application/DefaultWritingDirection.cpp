//
//  Created by ktiays on 2026/12/25.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

#include "Source/Application/Internal/DefaultWritingDirection.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace uiui::detail {
// The reading layout of the user's default locale: 0 is left-to-right and 1 is right-to-left
// (LOCALE_IREADINGLAYOUT).
bool defaultWritingDirectionIsRightToLeft() {
    DWORD layout = 0;
    const int written = GetLocaleInfoEx(
        LOCALE_NAME_USER_DEFAULT,
        LOCALE_IREADINGLAYOUT | LOCALE_RETURN_NUMBER,
        reinterpret_cast<LPWSTR>(&layout),
        static_cast<int>(sizeof(layout) / sizeof(wchar_t))
    );
    if (written == 0) {
        return false;
    }
    return layout == 1;
}
} // namespace uiui::detail
