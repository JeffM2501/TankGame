// The browser's side of client/Browser.h.

#include "client/Browser.h"

#include <emscripten.h>

#include <cstdlib>

// clang-format off

// The first call returns once the game has drawn: tools/web/shell.html then takes its front page away.
EM_ASYNC_JS(void, BrowserNextFrame, (), {
    await new Promise((done) => requestAnimationFrame(done));
    if (Module["onFirstFrame"]) {
        Module["onFirstFrame"]();
        Module["onFirstFrame"] = null;
    }
});

// SDL asks too, but from the game's loop its request waits for the next click
// or key. A click counts for some seconds, so the browser takes this one at once.
EM_JS(void, BrowserAskForMouse, (), {
    const canvas = Module["canvas"];
    if (document.pointerLockElement !== canvas) {
        const asked = canvas.requestPointerLock();
        if (asked) {
            asked.catch(() => {}); // Game::CheckBrowser sees that it wasn't given
        }
    }
});

EM_JS(bool, BrowserHasMouse, (), {
    return document.pointerLockElement === Module["canvas"];
});

EM_JS(void, BrowserSetFullscreen, (bool on), {
    const change = on ? document.documentElement.requestFullscreen()
                 : document.fullscreenElement ? document.exitFullscreen() : null;
    if (change) {
        change.catch((why) => console.warn("full screen: " + why.message));
    }
});

EM_JS(bool, BrowserIsFullscreen, (), {
    return document.fullscreenElement !== null;
});

EM_JS(char*, BrowserPageOrigin, (), {
    return stringToNewUTF8(location.origin);
});
EM_JS_DEPS(browser, "$stringToNewUTF8");

// clang-format on

namespace tg::client::browser
{

void WaitForNextFrame()
{
    BrowserNextFrame();
}

std::string PageOrigin()
{
    char* text = BrowserPageOrigin();
    std::string out = text;
    std::free(text);
    return out;
}

void AskForMouse()
{
    BrowserAskForMouse();
}

bool HasMouse()
{
    return BrowserHasMouse();
}

void SetFullscreen(bool on)
{
    BrowserSetFullscreen(on);
}

bool IsFullscreen()
{
    return BrowserIsFullscreen();
}

} // namespace tg::client::browser
