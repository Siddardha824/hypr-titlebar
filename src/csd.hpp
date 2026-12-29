#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include <wayland-util.h>

#include <src/desktop/view/window/Window.hpp>
#include <src/desktop/view/window/WindowBackend.hpp>
#include <src/desktop/view/window/WindowMetadata.hpp>
#include <src/event/EventBus.hpp>
#include <src/plugins/PluginAPI.hpp>
#include <src/protocols/XDGDecoration.hpp>
#include <src/protocols/XDGShell.hpp>
#include <xdg-decoration-unstable-v1.hpp>
#include <xdg-shell.hpp>

#include "window_ops.hpp"

namespace HyprTitlebar::CSD {

    enum class eDecoMode : uint8_t {
        UNKNOWN = 0,
        CLIENT_SIDE,
        SERVER_SIDE,
    };

    namespace detail {
        inline HANDLE                                             g_handle = nullptr;
        inline CFunctionHook*                                     g_wmCapabilitiesHook = nullptr;
        inline CFunctionHook*                                     g_xdgModeRequestHook = nullptr;
        inline CFunctionHook*                                     g_xdgModeReleaseHook = nullptr;
        inline std::vector<std::pair<WP<CXDGToplevelResource>, eDecoMode>> g_xdgModes;
        inline std::unordered_map<Desktop::View::CWindow*, CHyprSignalListener> g_stateListeners;

        using PFN_sendWmCapabilities = void (*)(CXdgToplevel* self, wl_array* capabilities);
        using PFN_xdgModeOnRequest   = zxdgToplevelDecorationV1Mode (*)(CXDGDecoration* self, uint32_t mode);
        using PFN_xdgModeOnRelease   = zxdgToplevelDecorationV1Mode (*)(CXDGDecoration* self);

        // Merged from csd-minimize: advertise XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE to all CSD apps
        inline void hkSendWmCapabilities(CXdgToplevel* self, wl_array* capabilities) {
            wl_array patched;
            wl_array_init(&patched);

            bool hasMinimize = false;
            if (capabilities && capabilities->data && capabilities->size > 0) {
                const auto* begin = static_cast<const uint32_t*>(capabilities->data);
                const auto* end   = begin + (capabilities->size / sizeof(uint32_t));
                for (const auto* it = begin; it != end; ++it) {
                    if (*it == XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE)
                        hasMinimize = true;
                    if (auto* dst = static_cast<uint32_t*>(wl_array_add(&patched, sizeof(uint32_t))))
                        *dst = *it;
                }
            }

            if (!hasMinimize) {
                if (auto* dst = static_cast<uint32_t*>(wl_array_add(&patched, sizeof(uint32_t))))
                    *dst = XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE;
            }

            reinterpret_cast<PFN_sendWmCapabilities>(g_wmCapabilitiesHook->m_original)(self, &patched);
            wl_array_release(&patched);
        }

        inline std::function<void(PHLWINDOW)> g_onModeChanged;

        inline void pruneExpiredModes() {
            std::erase_if(g_xdgModes, [](const auto& kv) { return kv.first.expired(); });
        }

        inline void notifyToplevelMode(CXDGDecoration* self, eDecoMode mode) {
            if (!self)
                return;
            wl_resource* res = self->toplevelResource();
            if (!res)
                return;

            pruneExpiredModes();
            auto toplevel = CXDGToplevelResource::fromResource(res);
            if (!toplevel)
                return;

            bool updated = false;
            for (auto& [wp, m] : g_xdgModes) {
                if (wp.lock() == toplevel) {
                    m       = mode;
                    updated = true;
                    break;
                }
            }
            if (!updated)
                g_xdgModes.emplace_back(toplevel, mode);

            if (g_onModeChanged) {
                if (auto win = toplevel->m_window.lock())
                    g_onModeChanged(win);
            }
        }

        inline zxdgToplevelDecorationV1Mode hkXdgModeOnRequest(CXDGDecoration* self, uint32_t mode) {
            auto result = reinterpret_cast<PFN_xdgModeOnRequest>(g_xdgModeRequestHook->m_original)(self, mode);
            if (mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE)
                notifyToplevelMode(self, eDecoMode::SERVER_SIDE);
            else if (mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE)
                notifyToplevelMode(self, eDecoMode::CLIENT_SIDE);
            return result;
        }

        inline zxdgToplevelDecorationV1Mode hkXdgModeOnRelease(CXDGDecoration* self) {
            WP<CXDGToplevelResource> released;
            if (self && self->toplevelResource())
                released = CXDGToplevelResource::fromResource(self->toplevelResource());

            auto result = reinterpret_cast<PFN_xdgModeOnRelease>(g_xdgModeReleaseHook->m_original)(self);
            if (!released.expired()) {
                std::erase_if(g_xdgModes, [&](const auto& kv) {
                    auto locked = kv.first.lock();
                    return !locked || locked == released.lock();
                });
            }
            return result;
        }

        inline CFunctionHook* hookByName(const std::string& fnName, void* detour) {
            const auto matches = HyprlandAPI::findFunctionsByName(g_handle, fnName);
            for (const auto& match : matches) {
                if (match.demangled == fnName || match.demangled.starts_with(fnName + "(")) {
                    auto* hook = HyprlandAPI::createFunctionHook(g_handle, match.address, detour);
                    if (hook && !hook->hook()) {
                        HyprlandAPI::removeFunctionHook(g_handle, hook);
                        return nullptr;
                    }
                    return hook;
                }
            }
            return nullptr;
        }
    } // namespace detail

    inline void install(HANDLE handle, std::function<void(PHLWINDOW)> onModeChanged = {}) {
        detail::g_handle             = handle;
        detail::g_onModeChanged      = std::move(onModeChanged);
        detail::g_wmCapabilitiesHook = detail::hookByName("CXdgToplevel::sendWmCapabilities", reinterpret_cast<void*>(&detail::hkSendWmCapabilities));
        detail::g_xdgModeRequestHook = detail::hookByName("CXDGDecoration::xdgModeOnRequestCSD", reinterpret_cast<void*>(&detail::hkXdgModeOnRequest));
        detail::g_xdgModeReleaseHook = detail::hookByName("CXDGDecoration::xdgModeOnReleaseCSD", reinterpret_cast<void*>(&detail::hkXdgModeOnRelease));
    }

    inline void uninstall() {
        detail::g_stateListeners.clear();
        detail::g_xdgModes.clear();
        detail::g_onModeChanged = {};

        auto removeHook = [](CFunctionHook*& h) {
            if (h) {
                HyprlandAPI::removeFunctionHook(detail::g_handle, h);
                h = nullptr;
            }
        };
        removeHook(detail::g_wmCapabilitiesHook);
        removeHook(detail::g_xdgModeRequestHook);
        removeHook(detail::g_xdgModeReleaseHook);
    }

    // Merged from csd-minimize: forward backend minimize requests to Event::bus()
    inline void attachWindow(const PHLWINDOW& window) {
        if (!window)
            return;
        PHLWINDOWREF weak = window;
        detail::g_stateListeners[window.get()] = window->backend().m_events.stateRequest.listen(
            [weak](Desktop::View::SBackendStateRequest req) {
                if (!req.minimized.has_value())
                    return;
                if (auto win = weak.lock())
                    Event::bus()->m_events.window.minimize.emit(win, *req.minimized);
            });
    }

    inline void detachWindow(Desktop::View::CWindow* raw) {
        detail::g_stateListeners.erase(raw);
    }

    inline void pruneStaleModes() {
        detail::pruneExpiredModes();
    }

    // Determine if a window should display our custom SSD titlebar
    inline bool shouldShowTitlebar(const PHLWINDOW& win) {
        if (!win || !win->mapped())
            return false;

        if (isWindowTrueFullscreen(win))
            return false;

        const std::string appID = lowerAscii(win->metadata().appID());
        const std::string initID = lowerAscii(win->metadata().initialAppID());

        // Kitty sets hide_window_decorations=yes and negotiates CSD without drawing a titlebar
        if (appID == "kitty" || initID == "kitty")
            return true;

        // Explicit CSD overrides matching hyprbars-csd.lua
        auto isKnownCSD = [](const std::string& id) {
            return id == "firefox" || id == "com.microsoft.vscode";
        };
        if (isKnownCSD(appID) || isKnownCSD(initID))
            return false;

        if (win->backend().isX11())
            return !win->backend().traits().suggestsNoBorder;

        // Wayland: check recorded xdg_decoration negotiation
        detail::pruneExpiredModes();
        for (const auto& [wp, mode] : detail::g_xdgModes) {
            if (auto toplevel = wp.lock()) {
                if (toplevel->m_window.lock() == win) {
                    if (mode == eDecoMode::SERVER_SIDE)
                        return true;
                    if (mode == eDecoMode::CLIENT_SIDE)
                        return false;
                }
            }
        }

        // Wayland clients without xdg_decoration default to CSD
        return false;
    }

} // namespace HyprTitlebar::CSD
