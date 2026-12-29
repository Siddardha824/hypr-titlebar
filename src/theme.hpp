#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <typeinfo>

#include <src/config/ConfigManager.hpp>
#include <src/helpers/Color.hpp>

namespace HyprTitlebar {

    struct SRGB {
        double r = 0.0;
        double g = 0.0;
        double b = 0.0;
        double a = 1.0;
    };

    inline SRGB hexToSRGB(const std::string& hex, double alpha = 1.0) {
        if (hex.size() < 6)
            return {0.118, 0.118, 0.180, alpha};
        try {
            const uint32_t v = static_cast<uint32_t>(std::stoul(hex.substr(0, 6), nullptr, 16));
            return {
                static_cast<double>((v >> 16) & 0xFF) / 255.0,
                static_cast<double>((v >> 8) & 0xFF) / 255.0,
                static_cast<double>(v & 0xFF) / 255.0,
                alpha,
            };
        } catch (...) {
            return {0.118, 0.118, 0.180, alpha};
        }
    }

    inline bool isDark(const SRGB& c) {
        const double luma = 0.299 * (c.r * 255.0) + 0.587 * (c.g * 255.0) + 0.114 * (c.b * 255.0);
        return luma < 140.0;
    }

    inline SRGB mixColor(const SRGB& a, const SRGB& b, double t, double alpha = -1.0) {
        t = std::clamp(t, 0.0, 1.0);
        return {
            a.r + (b.r - a.r) * t,
            a.g + (b.g - a.g) * t,
            a.b + (b.b - a.b) * t,
            alpha >= 0.0 ? alpha : (a.a + (b.a - a.a) * t),
        };
    }

    inline std::string readFileText(const std::string& path) {
        std::ifstream f(path);
        if (!f.is_open())
            return {};
        std::ostringstream ss;
        ss << f.rdbuf();
        return ss.str();
    }

    inline std::optional<std::string> grabLuaHex(const std::string& src, const std::string& key) {
        if (src.empty())
            return std::nullopt;
        // Match exact key (not a suffix like inactive_border matching active_border)
        const std::regex re("(^|[^a-zA-Z0-9_])" + key + R"(\s*=\s*"rgba?\(([0-9a-fA-F]{6}))");
        std::smatch      m;
        if (std::regex_search(src, m, re) && m.size() >= 3)
            return m[2].str();
        return std::nullopt;
    }

    inline std::optional<std::string> grabGtkHeaderbarHex(const std::string& src) {
        if (src.empty())
            return std::nullopt;
        const std::regex re(R"(@define-color\s+headerbar_bg_color\s+#([0-9a-fA-F]{6}))");
        std::smatch      m;
        if (std::regex_search(src, m, re) && m.size() >= 2)
            return m[1].str();
        return std::nullopt;
    }

    struct STheme {
        int         barHeight            = 28;
        int         cornerRadius         = 5;
        int         btnSize              = 22;
        int         btnGap               = 6;
        int         btnRightPad          = 6;
        int         btnRounding          = 7;
        int         iconSize             = 10;
        double      barAlpha             = static_cast<double>(0xCC) / 255.0;
        std::string fontFamily           = "ShureTechMono Nerd Font";
        double      fontSizePt           = 10.0;

        bool        blurEnabled          = true;
        bool        resizeOnBorder       = true;
        int         borderSize           = 1;
        int         extendBorderGrabArea = 5;

        SRGB        barBg;
        SRGB        text;
        SRGB        icon;
        SRGB        btnIdle;
        SRGB        btnHover;
        SRGB        closeIdle;
        SRGB        closeHover;
        uint64_t    revision = 0;

        int         btnRowWidth() const {
            return btnSize * 3 + btnGap * 2;
        }
        int btnStripWidth() const {
            return btnRowWidth() + btnRightPad;
        }
    };

    inline int readHyprInt(const std::string& key, int fallback) {
        if (!Config::mgr())
            return fallback;
        const auto reply = Config::mgr()->getConfigValue(key);
        if (!reply.dataptr || !*reply.dataptr)
            return fallback;
        if (reply.type && *reply.type == typeid(int64_t)) {
            const auto* val = *reinterpret_cast<const int64_t* const*>(reply.dataptr);
            return val ? static_cast<int>(*val) : fallback;
        }
        if (reply.type && *reply.type == typeid(int)) {
            const auto* val = *reinterpret_cast<const int* const*>(reply.dataptr);
            return val ? *val : fallback;
        }
        if (reply.type && *reply.type == typeid(double)) {
            const auto* val = *reinterpret_cast<const double* const*>(reply.dataptr);
            return val ? static_cast<int>(std::lround(*val)) : fallback;
        }
        return fallback;
    }

    inline bool readHyprBool(const std::string& key, bool fallback) {
        if (!Config::mgr())
            return fallback;
        const auto reply = Config::mgr()->getConfigValue(key);
        if (!reply.dataptr || !*reply.dataptr)
            return fallback;
        if (reply.type && *reply.type == typeid(bool)) {
            const auto* val = *reinterpret_cast<const bool* const*>(reply.dataptr);
            return val ? *val : fallback;
        }
        if (reply.type && *reply.type == typeid(int64_t)) {
            const auto* val = *reinterpret_cast<const int64_t* const*>(reply.dataptr);
            return val ? (*val != 0) : fallback;
        }
        if (reply.type && *reply.type == typeid(int)) {
            const auto* val = *reinterpret_cast<const int* const*>(reply.dataptr);
            return val ? (*val != 0) : fallback;
        }
        return fallback;
    }

    inline STheme loadTheme(uint64_t prevRevision = 0) {
        STheme t;
        t.revision             = prevRevision + 1;
        t.cornerRadius         = std::max(0, readHyprInt("decoration:rounding", 5));
        t.blurEnabled          = readHyprBool("decoration:blur:enabled", true);
        t.resizeOnBorder       = readHyprBool("general:resize_on_border", false);
        t.borderSize           = std::max(0, readHyprInt("general:border_size", 1));
        t.extendBorderGrabArea = std::max(0, readHyprInt("general:extend_border_grab_area", 5));

        const char*       homeEnv = std::getenv("HOME");
        const std::string home    = homeEnv ? homeEnv : "";

        const std::string dmsColors = readFileText(home + "/.config/hypr/dms/colors.lua");
        const std::string gtkColors = readFileText(home + "/.config/gtk-4.0/dank-colors.css");

        const std::string primaryHex = grabLuaHex(dmsColors, "active_border").value_or("cba6f7");
        const std::string neutralHex = grabLuaHex(dmsColors, "inactive_border").value_or("1e1e2e");
        const std::string errorHex   = grabLuaHex(dmsColors, "border_locked_active").value_or("f38ba8");
        const std::string barBgHex   = grabGtkHeaderbarHex(gtkColors).value_or(neutralHex);

        const SRGB primary = hexToSRGB(primaryHex, 1.0);
        const SRGB neutral = hexToSRGB(neutralHex, 1.0);
        const SRGB err     = hexToSRGB(errorHex, 1.0);
        const SRGB ink     = isDark(neutral) ? SRGB{1, 1, 1, 1} : SRGB{0, 0, 0, 1};

        t.barBg      = hexToSRGB(barBgHex, t.barAlpha);
        t.text       = mixColor(neutral, ink, 0.85, 1.0);
        t.icon       = t.text;
        t.btnIdle    = mixColor(neutral, primary, 0.14, 0.65);
        t.btnHover   = mixColor(neutral, primary, 0.34, 0.90);
        t.closeIdle  = mixColor(neutral, err, 0.18, 0.65);
        t.closeHover = mixColor(neutral, err, 0.78, 0.92);
        return t;
    }

} // namespace HyprTitlebar
