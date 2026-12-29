#include <chrono>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include <linux/input-event-codes.h>

#include <src/Compositor.hpp>
#include <src/desktop/state/FocusState.hpp>
#include <src/desktop/state/WindowState.hpp>
#include <src/desktop/view/window/Window.hpp>
#include <src/event/EventBus.hpp>
#include <src/managers/input/InputManager.hpp>
#include <src/plugins/PluginAPI.hpp>
#include <src/render/decorations/DecorationPositioner.hpp>

#include "csd.hpp"
#include "theme.hpp"
#include "titlebar.hpp"
#include "window_ops.hpp"

inline HANDLE PHANDLE = nullptr;

namespace {
    struct SWindowDecoEntry {
        PHLWINDOWREF                       win;
        WP<HyprTitlebar::CTitlebarDecoration> deco;
    };

    std::unordered_map<Desktop::View::CWindow*, SWindowDecoEntry> g_decos;

    CHyprSignalListener g_evCreate;
    CHyprSignalListener g_evDestroy;
    CHyprSignalListener g_evOpen;
    CHyprSignalListener g_evTitle;
    CHyprSignalListener g_evClass;
    CHyprSignalListener g_evFullscreen;
    CHyprSignalListener g_evActive;
    CHyprSignalListener g_evMinimize;
    CHyprSignalListener g_evConfigReloaded;
    CHyprSignalListener g_evMouseMove;
    CHyprSignalListener g_evMouseButton;

    wl_event_source*                      g_animTimer = nullptr;
    wl_event_source*                      g_csdDragTimer = nullptr;
    std::chrono::steady_clock::time_point g_lastAnimTick{};
    bool                                  g_animActive = false;

    constexpr double CSD_DRAG_THRESHOLD = 8.0;

    void attachDecoration(const PHLWINDOW& win) {
        if (!win)
            return;

        HyprTitlebar::CSD::attachWindow(win);

        if (!win->mapped())
            return;

        if (auto it = g_decos.find(win.get()); it != g_decos.end()) {
            if (!it->second.deco.expired())
                return;
            g_decos.erase(it);
        }

        auto deco = makeShared<HyprTitlebar::CTitlebarDecoration>(win);
        WP<HyprTitlebar::CTitlebarDecoration> weakDeco = deco;
        if (HyprlandAPI::addWindowDecoration(PHANDLE, win, std::move(deco))) {
            g_decos[win.get()] = SWindowDecoEntry{win, weakDeco};
            if (auto locked = weakDeco.lock()) {
                if (g_pDecorationPositioner)
                    g_pDecorationPositioner->onWindowUpdate(win);
                locked->damageEntire();
            }
        }
    }

    void detachDecoration(Desktop::View::CWindow* raw) {
        HyprTitlebar::CSD::detachWindow(raw);
        auto it = g_decos.find(raw);
        if (it == g_decos.end())
            return;
        if (auto deco = it->second.deco.lock())
            HyprlandAPI::removeWindowDecoration(PHANDLE, deco.get());
        g_decos.erase(it);
    }

    void refreshWindowDeco(const PHLWINDOW& win) {
        if (!win)
            return;
        auto it = g_decos.find(win.get());
        if (it == g_decos.end())
            return;
        if (auto deco = it->second.deco.lock())
            deco->updateWindow(win);
    }

    int animTimerCallback(void* /*data*/) {
        const auto   now = std::chrono::steady_clock::now();
        const double dt  = std::chrono::duration<double>(now - g_lastAnimTick).count();
        g_lastAnimTick   = now;

        bool more = false;
        for (auto it = g_decos.begin(); it != g_decos.end();) {
            if (it->second.win.expired()) {
                it = g_decos.erase(it);
                continue;
            }
            if (auto deco = it->second.deco.lock()) {
                if (deco->tickHoverAnimation(dt))
                    more = true;
            }
            ++it;
        }

        if (more && g_animTimer) {
            wl_event_source_timer_update(g_animTimer, 16);
        } else {
            g_animActive = false;
        }
        return 0;
    }

    // Drag-to-restore for CSD windows (replicates titlebar.lua lines 522-549)
    int csdDragTimerCallback(void* /*data*/) {
        if (g_csdDragTimer)
            wl_event_source_timer_update(g_csdDragTimer, 30);

        if (!Desktop::focusState() || !g_pInputManager)
            return 0;

        const auto win = Desktop::focusState()->window();
        if (!win || !win->isFloating() || HyprTitlebar::isWindowTrueFullscreen(win))
            return 0;

        // Only for CSD windows (those whose titlebar decoration is hidden)
        auto it = g_decos.find(win.get());
        if (it != g_decos.end()) {
            if (auto deco = it->second.deco.lock(); deco && deco->isVisible())
                return 0;
        }

        std::string statePath;
        auto        s = HyprTitlebar::readMaximizeState(HyprTitlebar::windowAddrHex(win), &statePath);
        if (!s.has_value() || !s->hasMaxBox || !s->hasBar || s->bar != 0.0 || !HyprTitlebar::isAtMaximizedSize(win, s))
            return 0;

        const Vector2D pos = win->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        if (std::abs(pos.x - s->mx) < CSD_DRAG_THRESHOLD && std::abs(pos.y - s->my) < CSD_DRAG_THRESHOLD)
            return 0;

        const Vector2D sz     = win->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const Vector2D cursor = g_pInputManager->getMouseCoordsInternal();
        if (cursor.x < pos.x - 4.0 || cursor.x > pos.x + sz.x + 4.0)
            return 0;
        if (cursor.y < pos.y - 4.0 || cursor.y > pos.y + 44.0)
            return 0;

        HyprTitlebar::restoreDraggedWindow(win, *s, statePath, 0.0);
        return 0;
    }

    void reloadThemeAndRedraw() {
        HyprTitlebar::setTheme(HyprTitlebar::loadTheme(HyprTitlebar::currentTheme().revision));
        for (const auto& [raw, entry] : g_decos) {
            if (auto deco = entry.deco.lock())
                deco->onThemeChanged();
        }
    }
} // namespace

namespace HyprTitlebar {
    void requestAnimationPump() {
        if (!g_animTimer || g_animActive)
            return;
        g_animActive   = true;
        g_lastAnimTick = std::chrono::steady_clock::now();
        wl_event_source_timer_update(g_animTimer, 16);
    }
} // namespace HyprTitlebar

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    const auto hash       = __hyprland_api_get_hash();
    const auto clientHash = __hyprland_api_get_client_hash();
    if (std::string{hash} != std::string{clientHash})
        throw std::runtime_error("hypr-titlebar: Hyprland header/ABI hash mismatch");

    HyprTitlebar::setTheme(HyprTitlebar::loadTheme());

    // Merged csd-minimize + xdg_decoration mode tracking hooks
    HyprTitlebar::CSD::install(handle, [](PHLWINDOW win) { refreshWindowDeco(win); });

    if (g_pCompositor && g_pCompositor->m_wlEventLoop) {
        g_animTimer    = wl_event_loop_add_timer(g_pCompositor->m_wlEventLoop, animTimerCallback, nullptr);
        g_csdDragTimer = wl_event_loop_add_timer(g_pCompositor->m_wlEventLoop, csdDragTimerCallback, nullptr);
        if (g_csdDragTimer)
            wl_event_source_timer_update(g_csdDragTimer, 30);
    }

    // Attach to already-open windows
    if (Desktop::windowState()) {
        for (const auto& w : Desktop::windowState()->windows())
            attachDecoration(w);
    }

    auto& ev = Event::bus()->m_events;

    g_evCreate = ev.window.create.listen([](PHLWINDOW w) { HyprTitlebar::CSD::attachWindow(w); });
    g_evOpen   = ev.window.open.listen([](PHLWINDOW w) {
        attachDecoration(w);
        refreshWindowDeco(w);
    });
    g_evDestroy = ev.window.destroy.listen([](PHLWINDOWREF w) {
        if (auto* raw = w.get())
            detachDecoration(raw);
        HyprTitlebar::CSD::pruneStaleModes();
    });
    g_evTitle = ev.window.title.listen([](PHLWINDOW w) {
        if (auto it = g_decos.find(w.get()); it != g_decos.end()) {
            if (auto deco = it->second.deco.lock())
                deco->damageEntire();
        }
    });
    g_evClass = ev.window.class_.listen([](PHLWINDOW w) { refreshWindowDeco(w); });
    g_evFullscreen = ev.window.fullscreen.listen([](PHLWINDOW w) {
        refreshWindowDeco(w);
        if (!w || !Fullscreen::controller())
            return;

        // Turn client-requested maximize (state 1) into our custom maximize. F11 fullscreen (state 2) is left alone.
        const auto modes = Fullscreen::controller()->getFullscreenModes(w);
        if (modes.internal == Fullscreen::FSMODE_MAXIMIZED) {
            bool hasTitlebar = false;
            if (auto it = g_decos.find(w.get()); it != g_decos.end()) {
                if (auto deco = it->second.deco.lock())
                    hasTitlebar = deco->isVisible();
            }
            const int barH = hasTitlebar ? HyprTitlebar::currentTheme().barHeight : 0;
            Fullscreen::controller()->setFullscreenMode(w, Fullscreen::FSMODE_NONE);
            HyprTitlebar::toggleMaximizeScript(w, barH);
        }

        if (auto it = g_decos.find(w.get()); it != g_decos.end()) {
            if (auto deco = it->second.deco.lock())
                deco->scheduleMaximizedSync();
        }
    });
    g_evActive = ev.window.active.listen([](PHLWINDOW w, Desktop::eFocusReason) {
        if (!w)
            return;
        if (auto it = g_decos.find(w.get()); it != g_decos.end()) {
            if (auto deco = it->second.deco.lock())
                deco->syncMaximizedState();
        }
    });
    // Merged csd-minimize handler: route minimize requests through toggle-minimize.sh
    g_evMinimize = ev.window.minimize.listen([](PHLWINDOW w, bool minimized) {
        HyprTitlebar::toggleMinimizeScript(w, minimized);
    });
    g_evConfigReloaded = ev.config.reloaded.listen([]() { reloadThemeAndRedraw(); });

    // Hover tracking + maximized titlebar drag-to-restore
    g_evMouseMove = ev.input.mouse.move.listen([](Vector2D, Event::SCallbackInfo&) {
        if (!g_pInputManager || !Desktop::windowState())
            return;
        const Vector2D pos = g_pInputManager->getMouseCoordsInternal();

        // Only hover the topmost visible titlebar under the cursor
        const auto& wins = Desktop::windowState()->windows();
        Desktop::View::CWindow* topHit = nullptr;
        for (auto wit = wins.rbegin(); wit != wins.rend(); ++wit) {
            const auto& win = *wit;
            if (!win || !win->mapped() || win->isHidden())
                continue;
            auto it = g_decos.find(win.get());
            if (it == g_decos.end())
                continue;
            if (auto deco = it->second.deco.lock(); deco && deco->isVisible() && deco->barBoxGlobal().containsPoint(pos)) {
                topHit = win.get();
                break;
            }
        }

        const Vector2D offscreen{-1e9, -1e9};
        for (const auto& [raw, entry] : g_decos) {
            if (auto deco = entry.deco.lock()) {
                deco->updateHover(raw == topHit ? pos : offscreen);
                deco->handlePendingRestoreMove(pos);
            }
        }
    });
    g_evMouseButton = ev.input.mouse.button.listen([](IPointer::SButtonEvent evBtn, Event::SCallbackInfo&) {
        if (evBtn.button == BTN_LEFT && evBtn.state == WL_POINTER_BUTTON_STATE_RELEASED) {
            for (const auto& [raw, entry] : g_decos) {
                if (auto deco = entry.deco.lock())
                    deco->clearPendingRestore();
            }
        }
    });

    HyprlandAPI::addDispatcherV2(handle, "hypr-titlebar:reload", [](std::string) -> SDispatchResult {
        reloadThemeAndRedraw();
        return {};
    });

    return {
        .name        = "hypr-titlebar",
        .description = "DMS-themed custom SSD titlebar with integrated CSD minimize capability and maximize/drag-to-restore support",
        .author      = "bsr",
        .version     = "0.1.0",
    };
}

APICALL EXPORT void PLUGIN_EXIT() {
    g_evCreate.reset();
    g_evOpen.reset();
    g_evDestroy.reset();
    g_evTitle.reset();
    g_evClass.reset();
    g_evFullscreen.reset();
    g_evActive.reset();
    g_evMinimize.reset();
    g_evConfigReloaded.reset();
    g_evMouseMove.reset();
    g_evMouseButton.reset();

    if (g_animTimer) {
        wl_event_source_remove(g_animTimer);
        g_animTimer = nullptr;
    }
    if (g_csdDragTimer) {
        wl_event_source_remove(g_csdDragTimer);
        g_csdDragTimer = nullptr;
    }
    g_animActive = false;

    for (auto& [raw, entry] : g_decos) {
        if (auto deco = entry.deco.lock())
            HyprlandAPI::removeWindowDecoration(PHANDLE, deco.get());
    }
    g_decos.clear();

    HyprTitlebar::CSD::uninstall();
    HyprlandAPI::removeDispatcher(PHANDLE, "hypr-titlebar:reload");
}
