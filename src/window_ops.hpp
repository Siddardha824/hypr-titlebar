#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include <src/desktop/state/FocusState.hpp>
#include <src/desktop/state/WindowState.hpp>
#include <src/desktop/view/window/Window.hpp>
#include <src/layout/LayoutManager.hpp>
#include <src/managers/fullscreen/FullscreenController.hpp>
#include <src/managers/input/InputManager.hpp>

namespace HyprTitlebar {

    struct SMaximizeState {
        bool   hasWasFloating = false;
        bool   wasFloating    = true;
        bool   hasSize        = false;
        double x = 0, y = 0, w = 0, h = 0;
        bool   hasMaxBox = false;
        double mx = 0, my = 0, mw = 0, mh = 0;
        bool   hasBar = false;
        double bar    = 0;
    };

    inline std::string homeDir() {
        const char* h = std::getenv("HOME");
        return h ? std::string{h} : std::string{};
    }

    inline std::string maximizeStateDir() {
        const char* xdg = std::getenv("XDG_RUNTIME_DIR");
        return std::string{xdg && *xdg ? xdg : "/tmp"} + "/hypr-maximize";
    }

    inline std::string windowAddrHex(const PHLWINDOW& win) {
        if (!win)
            return {};
        return std::format("0x{:x}", reinterpret_cast<uintptr_t>(win.get()));
    }

    inline std::string lowerAscii(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }

    inline void spawnDetached(const std::vector<std::string>& args) {
        if (args.empty())
            return;

        pid_t pid = fork();
        if (pid < 0)
            return;

        if (pid == 0) {
            setsid();
            pid_t pid2 = fork();
            if (pid2 < 0)
                _exit(127);
            if (pid2 > 0)
                _exit(0);

            const int devnull = open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                dup2(devnull, STDIN_FILENO);
                dup2(devnull, STDOUT_FILENO);
                dup2(devnull, STDERR_FILENO);
                if (devnull > STDERR_FILENO)
                    close(devnull);
            }

            std::vector<char*> argv;
            argv.reserve(args.size() + 1);
            for (const auto& a : args)
                argv.push_back(const_cast<char*>(a.c_str()));
            argv.push_back(nullptr);

            execvp(argv[0], argv.data());
            _exit(127);
        }

        int status = 0;
        waitpid(pid, &status, 0);
    }

    inline std::optional<SMaximizeState> readMaximizeState(const std::string& addr, std::string* outPath = nullptr) {
        if (addr.empty())
            return std::nullopt;

        std::string norm = addr;
        if (!norm.starts_with("0x"))
            norm = "0x" + norm;

        const std::string path = maximizeStateDir() + "/" + norm;
        std::ifstream     f(path);
        if (!f.is_open())
            return std::nullopt;

        SMaximizeState s;
        bool           hasX = false, hasY = false, hasW = false, hasH = false;
        bool           hasMX = false, hasMY = false, hasMW = false, hasMH = false;

        std::string line;
        while (std::getline(f, line)) {
            const auto eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string k = line.substr(0, eq);
            const std::string v = line.substr(eq + 1);
            try {
                if (k == "was_floating") {
                    s.hasWasFloating = true;
                    s.wasFloating    = (v == "true" || v == "1");
                } else if (k == "x") {
                    s.x  = std::stod(v);
                    hasX = true;
                } else if (k == "y") {
                    s.y  = std::stod(v);
                    hasY = true;
                } else if (k == "w") {
                    s.w  = std::stod(v);
                    hasW = true;
                } else if (k == "h") {
                    s.h  = std::stod(v);
                    hasH = true;
                } else if (k == "mx") {
                    s.mx  = std::stod(v);
                    hasMX = true;
                } else if (k == "my") {
                    s.my  = std::stod(v);
                    hasMY = true;
                } else if (k == "mw") {
                    s.mw  = std::stod(v);
                    hasMW = true;
                } else if (k == "mh") {
                    s.mh  = std::stod(v);
                    hasMH = true;
                } else if (k == "bar") {
                    s.bar    = std::stod(v);
                    s.hasBar = true;
                }
            } catch (...) {
                // Ignore malformed fields
            }
        }

        s.hasSize   = hasX && hasY && hasW && hasH;
        s.hasMaxBox = hasMX && hasMY && hasMW && hasMH;

        if (outPath)
            *outPath = path;
        return s;
    }

    inline bool isAtMaximizedSize(const PHLWINDOW& win, const std::optional<SMaximizeState>& s) {
        if (!win || !s.has_value() || !s->hasMaxBox || !s->hasSize)
            return false;
        const Vector2D sz = win->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        return std::abs(sz.x - s->mw) <= 2.0 && std::abs(sz.y - s->mh) <= 2.0;
    }

    inline bool isWindowTrueFullscreen(const PHLWINDOW& win) {
        if (!win || !Fullscreen::controller())
            return false;
        return Fullscreen::controller()->getFullscreenModes(win).internal == Fullscreen::FSMODE_FULLSCREEN;
    }

    inline bool isWindowMaximized(const PHLWINDOW& win) {
        if (!win)
            return false;
        if (Fullscreen::controller() && Fullscreen::controller()->getFullscreenModes(win).internal == Fullscreen::FSMODE_MAXIMIZED)
            return true;
        return isAtMaximizedSize(win, readMaximizeState(windowAddrHex(win)));
    }

    inline void toggleMinimizeScript(const PHLWINDOW& win, std::optional<bool> requestedMinimized = std::nullopt) {
        if (!win)
            return;
        const std::string script = homeDir() + "/.config/hypr/scripts/toggle-minimize.sh";
        const std::string addr   = windowAddrHex(win);
        if (requestedMinimized.has_value() && !*requestedMinimized)
            spawnDetached({script, addr, "unminimize"});
        else
            spawnDetached({script, addr});
    }

    inline void toggleMaximizeScript(const PHLWINDOW& win, int barHeight) {
        if (!win)
            return;
        const std::string script = homeDir() + "/.config/hypr/scripts/toggle-maximize.sh";
        const std::string addr   = windowAddrHex(win);
        spawnDetached({script, std::to_string(barHeight), addr});
    }

    inline void fixClientMaximizeScript(int barHeight, const std::string& noBarRegex = {}) {
        const std::string script = homeDir() + "/.config/hypr/scripts/fix-client-maximize.sh";
        if (noBarRegex.empty())
            spawnDetached({script, std::to_string(barHeight)});
        else
            spawnDetached({script, std::to_string(barHeight), noBarRegex});
    }

    inline void restoreDraggedWindow(const PHLWINDOW& win, const SMaximizeState& s, const std::string& statePath, double barH) {
        if (!win)
            return;

        if (!statePath.empty()) {
            std::error_code ec;
            std::filesystem::remove(statePath, ec);
        }

        if ((s.hasWasFloating && !s.wasFloating) || !s.hasSize || s.w <= 0.0 || s.h <= 0.0) {
            if (win->isFloating() && g_layoutManager)
                g_layoutManager->changeFloatingMode(win->layoutTarget());
            return;
        }

        const Vector2D cursor = g_pInputManager ? g_pInputManager->getMouseCoordsInternal() : Vector2D{0, 0};
        const Vector2D pos    = win->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const double   mw     = s.mw > 1.0 ? s.mw : win->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x;
        double         ratio  = mw > 1.0 ? ((cursor.x - pos.x) / mw) : 0.5;
        ratio                 = std::clamp(ratio, 0.05, 0.95);

        const double targetX = std::floor(cursor.x - ratio * s.w + 0.5);
        const double targetY = barH > 0.0 ? std::floor(cursor.y + (barH * 0.5) + 0.5) : std::floor(cursor.y - 16.0 + 0.5);

        if (g_layoutManager)
            g_layoutManager->setTargetGeom(CBox{targetX, targetY, s.w, s.h}, win->layoutTarget());
        else {
            win->resize({s.w, s.h});
            win->move({targetX, targetY});
        }
    }

    inline void focusAndRaiseWindow(const PHLWINDOW& win) {
        if (!win)
            return;
        if (Desktop::focusState())
            Desktop::focusState()->fullWindowFocus(win, Desktop::FOCUS_REASON_CLICK_DOWN);
        if (Desktop::windowState())
            Desktop::windowState()->raise(win);
    }

} // namespace HyprTitlebar
