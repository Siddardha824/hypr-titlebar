#include "titlebar.hpp"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

#include <src/Compositor.hpp>
#include <src/desktop/view/window/Window.hpp>
#include <src/desktop/view/window/WindowMetadata.hpp>
#include <src/layout/LayoutManager.hpp>
#include <src/render/Renderer.hpp>
#include <src/render/decorations/DecorationPositioner.hpp>
#include <src/render/pass/TexPassElement.hpp>

#include "csd.hpp"

namespace HyprTitlebar {

    namespace {
        constexpr double DRAG_THRESHOLD  = 8.0;
        constexpr auto   DOUBLE_CLICK_MS = std::chrono::milliseconds(300);
        constexpr double HOVER_SPEED     = 9.0; // ~110ms fade (matches ht.Animation.fast)

        STheme g_theme;

        void roundedRectPath(cairo_t* cr, double x, double y, double w, double h, double tl, double tr, double br, double bl) {
            constexpr double pi = 3.14159265358979323846;
            const double     maxR = std::min(w, h) * 0.5;
            tl                    = std::clamp(tl, 0.0, maxR);
            tr                    = std::clamp(tr, 0.0, maxR);
            br                    = std::clamp(br, 0.0, maxR);
            bl                    = std::clamp(bl, 0.0, maxR);

            cairo_new_sub_path(cr);
            cairo_arc(cr, x + w - tr, y + tr, tr, -pi / 2.0, 0.0);
            cairo_arc(cr, x + w - br, y + h - br, br, 0.0, pi / 2.0);
            cairo_arc(cr, x + bl, y + h - bl, bl, pi / 2.0, pi);
            cairo_arc(cr, x + tl, y + tl, tl, pi, 3.0 * pi / 2.0);
            cairo_close_path(cr);
        }

        void setCairoColor(cairo_t* cr, const SRGB& c) {
            cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
        }

        struct SSyncTimerData {
            WP<IHyprWindowDecoration> deco;
            int                       remaining = 0;
        };

        int syncTimerCallback(void* data) {
            auto* info = static_cast<SSyncTimerData*>(data);
            if (auto base = info->deco.lock()) {
                if (auto* tb = dynamic_cast<CTitlebarDecoration*>(base.get()))
                    tb->syncMaximizedState();
            }
            delete info;
            return 0;
        }
    } // namespace

    const STheme& currentTheme() {
        return g_theme;
    }

    void setTheme(STheme theme) {
        g_theme = std::move(theme);
    }

    CTitlebarDecoration::CTitlebarDecoration(PHLWINDOW window) : IHyprWindowDecoration(window) {
        m_visible   = CSD::shouldShowTitlebar(window);
        m_maximized = isWindowMaximized(window);
    }

    CTitlebarDecoration::~CTitlebarDecoration() {
        invalidateTexture();
    }

    SDecorationPositioningInfo CTitlebarDecoration::getPositioningInfo() {
        SDecorationPositioningInfo info;
        info.policy   = DECORATION_POSITION_STICKY;
        info.edges    = DECORATION_EDGE_TOP;
        info.priority = 10001;
        info.reserved = m_visible;
        if (m_visible)
            info.desiredExtents = {{0.0, static_cast<double>(g_theme.barHeight)}, {0.0, 0.0}};
        else
            info.desiredExtents = {{0.0, 0.0}, {0.0, 0.0}};
        return info;
    }

    void CTitlebarDecoration::onPositioningReply(const SDecorationPositioningReply& reply) {
        m_assignedGeometry = reply.assignedGeometry;
        if (!reply.ephemeral)
            syncMaximizedState();
    }

    eDecorationType CTitlebarDecoration::getDecorationType() {
        return DECORATION_CUSTOM;
    }

    eDecorationLayer CTitlebarDecoration::getDecorationLayer() {
        return DECORATION_LAYER_OVER;
    }

    uint64_t CTitlebarDecoration::getDecorationFlags() {
        if (!m_visible)
            return DECORATION_NON_SOLID;
        return DECORATION_ALLOWS_MOUSE_INPUT | DECORATION_PART_OF_MAIN_WINDOW;
    }

    std::string CTitlebarDecoration::getDisplayName() {
        return "hypr-titlebar";
    }

    CBox CTitlebarDecoration::barBoxGlobal() const {
        const auto win = owningWindow();
        if (!win || !m_visible || !g_pDecorationPositioner)
            return {};
        CBox box = g_pDecorationPositioner->getWindowDecorationBox(const_cast<CTitlebarDecoration*>(this));
        if (box.w <= 0.0 || box.h <= 0.0) {
            const Vector2D pos = win->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            const Vector2D sz  = win->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            box                = CBox{pos.x, pos.y - g_theme.barHeight, sz.x, static_cast<double>(g_theme.barHeight)};
        }
        return box;
    }

    CBox CTitlebarDecoration::outerBoxGlobal() const {
        const auto win = owningWindow();
        if (!win)
            return {};
        const Vector2D pos = win->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const Vector2D sz  = win->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        if (!m_visible)
            return CBox{pos.x, pos.y, sz.x, sz.y};

        const CBox bar = barBoxGlobal();
        const double top = std::min(pos.y, bar.y);
        const double left = std::min(pos.x, bar.x);
        const double right = std::max(pos.x + sz.x, bar.x + bar.w);
        const double bottom = pos.y + sz.y;
        return CBox{left, top, right - left, bottom - top};
    }

    std::optional<Layout::eRectCorner> CTitlebarDecoration::hitTestResizeEdge(const Vector2D& globalMouse) const {
        const auto win = owningWindow();
        if (!win || !m_visible || !g_theme.resizeOnBorder || isWindowTrueFullscreen(win) || isWindowMaximized(win))
            return std::nullopt;

        const CBox   bar    = barBoxGlobal();
        const CBox   outer  = outerBoxGlobal();
        const double outPad = static_cast<double>(g_theme.borderSize + g_theme.extendBorderGrabArea);
        // Keep inside grab tight so button hits (starting 3px from top, 6px from right) never resize
        const double inPad  = std::max(1.5, static_cast<double>(g_theme.borderSize));

        if (globalMouse.x < outer.x - outPad || globalMouse.x > outer.x + outer.w + outPad)
            return std::nullopt;
        if (globalMouse.y < outer.y - outPad || globalMouse.y > bar.y + bar.h)
            return std::nullopt;

        const bool   nearTop    = globalMouse.y <= outer.y + inPad;
        const bool   nearLeft   = globalMouse.x <= outer.x + inPad;
        const bool   nearRight  = globalMouse.x >= outer.x + outer.w - inPad;
        const double cornerZone = std::max(outPad, 12.0);

        if ((nearTop || nearLeft) && globalMouse.x <= outer.x + cornerZone && globalMouse.y <= outer.y + cornerZone)
            return Layout::CORNER_TOPLEFT;
        if ((nearTop || nearRight) && globalMouse.x >= outer.x + outer.w - cornerZone && globalMouse.y <= outer.y + cornerZone)
            return Layout::CORNER_TOPRIGHT;
        if (nearTop)
            return Layout::CORNER_TOP;
        if (nearLeft)
            return Layout::CORNER_LEFT;
        if (nearRight)
            return Layout::CORNER_RIGHT;

        return std::nullopt;
    }

    bool CTitlebarDecoration::isInTitlebarSeam(const Vector2D& globalMouse) const {
        const auto win = owningWindow();
        if (!win || !m_visible || !g_theme.resizeOnBorder)
            return false;

        const CBox   bar    = barBoxGlobal();
        const double outPad = static_cast<double>(g_theme.borderSize + g_theme.extendBorderGrabArea);
        const double inPad  = std::max(1.5, static_cast<double>(g_theme.borderSize));
        const double seamY  = bar.y + bar.h;

        return globalMouse.y >= seamY - outPad && globalMouse.y <= seamY + outPad &&
               globalMouse.x > bar.x + inPad && globalMouse.x < bar.x + bar.w - inPad;
    }

    bool CTitlebarDecoration::beginEdgeResizeIfHit(const Vector2D& globalMouse) {
        const auto corner = hitTestResizeEdge(globalMouse);
        if (!corner.has_value())
            return false;
        const auto win = owningWindow();
        if (!win || !g_layoutManager)
            return false;

        clearPendingRestore();
        focusAndRaiseWindow(win);
        g_layoutManager->beginDragTarget(win->layoutTarget(), MBIND_RESIZE, *corner);
        return true;
    }

    void CTitlebarDecoration::invalidateTexture() {
        m_texture.reset();
        m_texDirty = true;
    }

    void CTitlebarDecoration::onThemeChanged() {
        m_texDirty = true;
        damageEntire();
    }

    void CTitlebarDecoration::setVisible(bool visible) {
        if (m_visible == visible)
            return;
        m_visible = visible;
        invalidateTexture();
        if (!m_visible) {
            m_hovered = eHoverButton::NONE;
            m_hoverAnim[0] = m_hoverAnim[1] = m_hoverAnim[2] = 0.f;
            clearPendingRestore();
        }
        if (g_pDecorationPositioner) {
            if (auto win = owningWindow())
                g_pDecorationPositioner->onWindowUpdate(win);
            else
                g_pDecorationPositioner->repositionDeco(this);
        }
        damageEntire();
    }

    bool CTitlebarDecoration::isVisible() const {
        return m_visible;
    }

    void CTitlebarDecoration::updateWindow(PHLWINDOW window) {
        const bool wantVisible = CSD::shouldShowTitlebar(window);
        if (wantVisible != m_visible) {
            setVisible(wantVisible);
        } else if (m_visible) {
            syncMaximizedState();
            m_texDirty = true;
            damageEntire();
        }
    }

    void CTitlebarDecoration::onWindowFocus() {
        syncMaximizedState();
    }

    void CTitlebarDecoration::damageEntire() {
        if (!m_visible || !g_pHyprRenderer)
            return;
        CBox box = barBoxGlobal();
        if (box.w > 0.0 && box.h > 0.0) {
            box.expand(2.0);
            g_pHyprRenderer->damageBox(box);
        }
    }

    void CTitlebarDecoration::syncMaximizedState() {
        const auto win = owningWindow();
        if (!win)
            return;
        const bool maxNow = isWindowMaximized(win);
        if (maxNow != m_maximized) {
            m_maximized = maxNow;
            m_texDirty  = true;
            damageEntire();
        }
    }

    void CTitlebarDecoration::scheduleMaximizedSync() {
        syncMaximizedState();
        if (!g_pCompositor || !g_pCompositor->m_wlEventLoop)
            return;

        // Re-check after async toggle-maximize.sh settles (matches titlebar.lua 35ms & 120ms)
        for (int delayMs : {35, 120}) {
            auto* data      = new SSyncTimerData{self(), delayMs};
            auto* timer     = wl_event_loop_add_timer(g_pCompositor->m_wlEventLoop, syncTimerCallback, data);
            if (timer)
                wl_event_source_timer_update(timer, delayMs);
            else
                delete data;
        }
    }

    eHoverButton CTitlebarDecoration::hitTestButton(const Vector2D& local) const {
        const double barW = barBoxGlobal().w;
        const double barH = static_cast<double>(g_theme.barHeight);
        if (local.y < 0.0 || local.y > barH || barW <= 0.0)
            return eHoverButton::NONE;

        const double rowRight = barW - g_theme.btnRightPad;
        const double rowLeft  = rowRight - g_theme.btnRowWidth();
        const double btnTop   = (barH - g_theme.btnSize) * 0.5;
        if (local.y < btnTop || local.y > btnTop + g_theme.btnSize)
            return eHoverButton::NONE;

        if (local.x < rowLeft || local.x > rowRight)
            return eHoverButton::NONE;

        const double relX = local.x - rowLeft;
        const double stride = g_theme.btnSize + g_theme.btnGap;
        const int    idx    = static_cast<int>(std::floor(relX / stride));
        const double inBtn  = relX - idx * stride;
        if (inBtn > g_theme.btnSize)
            return eHoverButton::NONE;

        switch (idx) {
            case 0: return eHoverButton::MINIMIZE;
            case 1: return eHoverButton::MAXIMIZE;
            case 2: return eHoverButton::CLOSE;
            default: return eHoverButton::NONE;
        }
    }

    bool CTitlebarDecoration::updateHover(const Vector2D& globalMouse) {
        if (!m_visible) {
            if (m_hovered != eHoverButton::NONE) {
                m_hovered = eHoverButton::NONE;
                requestAnimationPump();
                return true;
            }
            return false;
        }

        const CBox   box     = barBoxGlobal();
        eHoverButton newHov  = eHoverButton::NONE;
        if (box.containsPoint(globalMouse))
            newHov = hitTestButton({globalMouse.x - box.x, globalMouse.y - box.y});

        if (newHov != m_hovered) {
            m_hovered = newHov;
            requestAnimationPump();
            return true;
        }
        return false;
    }

    bool CTitlebarDecoration::needsAnimationTick() const {
        if (!m_visible)
            return false;
        for (int i = 0; i < 3; ++i) {
            const float target = (static_cast<int>(m_hovered) == (i + 1)) ? 1.f : 0.f;
            if (std::abs(m_hoverAnim[i] - target) > 0.005f)
                return true;
        }
        return false;
    }

    bool CTitlebarDecoration::tickHoverAnimation(double dtSeconds) {
        if (!m_visible)
            return false;
        bool changed = false;
        for (int i = 0; i < 3; ++i) {
            const float target = (static_cast<int>(m_hovered) == (i + 1)) ? 1.f : 0.f;
            const float diff   = target - m_hoverAnim[i];
            if (std::abs(diff) <= 0.005f) {
                if (m_hoverAnim[i] != target) {
                    m_hoverAnim[i] = target;
                    changed        = true;
                }
            } else {
                const float step = static_cast<float>(std::clamp(dtSeconds * HOVER_SPEED, 0.0, 1.0));
                m_hoverAnim[i] += diff * step;
                changed = true;
            }
        }
        if (changed) {
            m_texDirty = true;
            damageEntire();
        }
        return needsAnimationTick();
    }

    void CTitlebarDecoration::clearPendingRestore() {
        m_pendingRestore.active = false;
    }

    bool CTitlebarDecoration::handlePendingRestoreMove(const Vector2D& globalMouse) {
        if (!m_pendingRestore.active)
            return false;

        const auto win = owningWindow();
        if (!win) {
            clearPendingRestore();
            return false;
        }

        if (std::abs(globalMouse.x - m_pendingRestore.startMouse.x) < DRAG_THRESHOLD &&
            std::abs(globalMouse.y - m_pendingRestore.startMouse.y) < DRAG_THRESHOLD)
            return true;

        const SMaximizeState s    = m_pendingRestore.state;
        const std::string    path = m_pendingRestore.statePath;
        clearPendingRestore();

        restoreDraggedWindow(win, s, path, static_cast<double>(g_theme.barHeight));
        syncMaximizedState();
        if (g_layoutManager)
            g_layoutManager->beginDragTarget(win->layoutTarget(), MBIND_MOVE);
        return true;
    }

    void CTitlebarDecoration::handleLeftPress(const Vector2D& globalMouse) {
        const auto win = owningWindow();
        if (!win || !m_visible)
            return;

        if (beginEdgeResizeIfHit(globalMouse))
            return;

        focusAndRaiseWindow(win);

        const CBox         box   = barBoxGlobal();
        const Vector2D     local = {globalMouse.x - box.x, globalMouse.y - box.y};
        const eHoverButton btn   = hitTestButton(local);

        if (btn == eHoverButton::MINIMIZE) {
            toggleMinimizeScript(win);
            return;
        }
        if (btn == eHoverButton::MAXIMIZE) {
            toggleMaximizeScript(win, g_theme.barHeight);
            scheduleMaximizedSync();
            return;
        }
        if (btn == eHoverButton::CLOSE) {
            win->sendClose();
            return;
        }

        // Ignore remaining hits inside the button strip padding/gaps
        if (local.x > (box.w - g_theme.btnStripWidth()))
            return;

        // Double-click toggles maximize
        const auto now = std::chrono::steady_clock::now();
        if (m_hasLastClick && (now - m_lastClickTime) <= DOUBLE_CLICK_MS) {
            m_hasLastClick = false;
            clearPendingRestore();
            toggleMaximizeScript(win, g_theme.barHeight);
            scheduleMaximizedSync();
            return;
        }
        m_lastClickTime = now;
        m_hasLastClick  = true;

        // If maximized, arm drag-to-restore instead of dragging the maximized box
        std::string statePath;
        auto        state = readMaximizeState(windowAddrHex(win), &statePath);
        if (isAtMaximizedSize(win, state)) {
            m_pendingRestore.active     = true;
            m_pendingRestore.startMouse = globalMouse;
            m_pendingRestore.state      = *state;
            m_pendingRestore.statePath  = std::move(statePath);
            return;
        }

        if (g_layoutManager)
            g_layoutManager->beginDragTarget(win->layoutTarget(), MBIND_MOVE);
    }

    bool CTitlebarDecoration::onInputOnDeco(const eInputType type, const Vector2D& mouseCoords, std::any data) {
        if (!m_visible)
            return false;

        switch (type) {
            case INPUT_TYPE_BUTTON: {
                if (!data.has_value())
                    return false;
                try {
                    const auto ev = std::any_cast<IPointer::SButtonEvent>(data);
                    if (ev.button != BTN_LEFT)
                        return false;
                    if (ev.state == WL_POINTER_BUTTON_STATE_PRESSED) {
                        handleLeftPress(mouseCoords);
                        return true;
                    }
                    if (ev.state == WL_POINTER_BUTTON_STATE_RELEASED) {
                        clearPendingRestore();
                        return false;
                    }
                } catch (...) {
                    return false;
                }
                return false;
            }
            case INPUT_TYPE_MOTION: {
                updateHover(mouseCoords);
                if (handlePendingRestoreMove(mouseCoords))
                    return true;
                return false;
            }
            case INPUT_TYPE_DRAG_END: {
                clearPendingRestore();
                syncMaximizedState();
                return false;
            }
            default:
                return false;
        }
    }

    void CTitlebarDecoration::ensureTexture(double logicalW, double logicalH, double scale) {
        const auto win = owningWindow();
        if (!win)
            return;

        const int physW = std::max(1, static_cast<int>(std::lround(logicalW * scale)));
        const int physH = std::max(1, static_cast<int>(std::lround(logicalH * scale)));
        const std::string title = win->metadata().title();

        const bool hoverChanged =
            std::abs(m_texHover[0] - m_hoverAnim[0]) > 0.001f ||
            std::abs(m_texHover[1] - m_hoverAnim[1]) > 0.001f ||
            std::abs(m_texHover[2] - m_hoverAnim[2]) > 0.001f;

        if (!m_texDirty && m_texture && m_texPhysW == physW && m_texPhysH == physH &&
            std::abs(m_texScale - scale) < 0.001 && m_texTitle == title &&
            m_texMaximized == m_maximized && m_texThemeRev == g_theme.revision && !hoverChanged)
            return;

        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, physW, physH);
        if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
            cairo_surface_destroy(surf);
            return;
        }

        cairo_t* cr = cairo_create(surf);
        cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
        cairo_paint(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
        cairo_scale(cr, scale, scale);

        const double barW = static_cast<double>(physW) / scale;
        const double barH = static_cast<double>(physH) / scale;
        const double r    = static_cast<double>(g_theme.cornerRadius);

        // Background with rounded top corners and flat bottom edge (matches titlebar.lua)
        roundedRectPath(cr, 0.0, 0.0, barW, barH, r, r, 0.0, 0.0);
        setCairoColor(cr, g_theme.barBg);
        cairo_fill(cr);

        // Window title centered in bar (ellipsized if needed so it clears the button strip)
        if (!title.empty()) {
            PangoLayout* layout = pango_cairo_create_layout(cr);
            PangoFontDescription* desc = pango_font_description_new();
            pango_font_description_set_family(desc, g_theme.fontFamily.c_str());
            pango_font_description_set_size(desc, static_cast<int>(g_theme.fontSizePt * PANGO_SCALE));
            pango_layout_set_font_description(layout, desc);
            pango_layout_set_single_paragraph_mode(layout, TRUE);
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
            pango_layout_set_text(layout, title.c_str(), static_cast<int>(title.size()));

            const double maxTextW = std::max(0.0, barW - 2.0 * g_theme.btnStripWidth() - 12.0);
            if (maxTextW > 10.0) {
                pango_layout_set_width(layout, static_cast<int>(maxTextW * PANGO_SCALE));
                pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);

                int inkW = 0, inkH = 0;
                pango_layout_get_pixel_size(layout, &inkW, &inkH);
                const double textX = (barW - maxTextW) * 0.5;
                const double textY = (barH - static_cast<double>(inkH)) * 0.5;

                setCairoColor(cr, g_theme.text);
                cairo_move_to(cr, textX, textY);
                pango_cairo_show_layout(cr, layout);
            }

            pango_font_description_free(desc);
            g_object_unref(layout);
        }

        // Right-aligned button row: minimize, maximize/restore, close
        const double rowRight = barW - g_theme.btnRightPad;
        const double rowLeft  = rowRight - g_theme.btnRowWidth();
        const double btnTop   = (barH - g_theme.btnSize) * 0.5;
        const double bs       = static_cast<double>(g_theme.btnSize);
        const double br       = static_cast<double>(g_theme.btnRounding);
        const double stride   = bs + g_theme.btnGap;
        const double ic       = static_cast<double>(g_theme.iconSize);

        for (int i = 0; i < 3; ++i) {
            const double bx = rowLeft + i * stride;
            const double by = btnTop;

            const SRGB bgCol = (i == 2)
                                   ? mixColor(g_theme.closeIdle, g_theme.closeHover, m_hoverAnim[i])
                                   : mixColor(g_theme.btnIdle, g_theme.btnHover, m_hoverAnim[i]);

            roundedRectPath(cr, bx, by, bs, bs, br, br, br, br);
            setCairoColor(cr, bgCol);
            cairo_fill(cr);

            // Crisp icons centered inside the 22x22 button (matching titlebar.lua geometry)
            setCairoColor(cr, g_theme.icon);
            const double ix = bx + (bs - ic) * 0.5;
            const double iy = by + (bs - ic) * 0.5;

            if (i == 0) {
                // Minimize: 10x1 horizontal bar (matching y=10 in 22px button)
                cairo_rectangle(cr, std::round(ix), std::round(by + 10.0), ic, 1.0);
                cairo_fill(cr);
            } else if (i == 1 && !m_maximized) {
                // Maximize: 10x10 hollow rounded square (1px stroke, 1px radius)
                cairo_set_line_width(cr, 1.0);
                roundedRectPath(cr, ix + 0.5, iy + 0.5, ic - 1.0, ic - 1.0, 1.0, 1.0, 1.0, 1.0);
                cairo_stroke(cr);
            } else if (i == 1 && m_maximized) {
                // Restore: overlapping front square (7x7 at 0,3) + back corner L-shape
                cairo_set_line_width(cr, 1.0);
                roundedRectPath(cr, ix + 0.5, iy + 3.5, 6.0, 6.0, 1.0, 1.0, 1.0, 1.0);
                cairo_stroke(cr);

                cairo_rectangle(cr, ix + 3.0, iy + 0.0, 7.0, 1.0);
                cairo_rectangle(cr, ix + 3.0, iy + 1.0, 1.0, 2.0);
                cairo_rectangle(cr, ix + 9.0, iy + 1.0, 1.0, 6.0);
                cairo_rectangle(cr, ix + 7.0, iy + 6.0, 2.0, 1.0);
                cairo_fill(cr);
            } else {
                // Close: crisp diagonal X with 1.25px round-capped strokes
                cairo_set_line_width(cr, 1.25);
                cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                cairo_move_to(cr, ix + 1.5, iy + 1.5);
                cairo_line_to(cr, ix + 8.5, iy + 8.5);
                cairo_move_to(cr, ix + 8.5, iy + 1.5);
                cairo_line_to(cr, ix + 1.5, iy + 8.5);
                cairo_stroke(cr);
            }
        }

        cairo_destroy(cr);
        cairo_surface_flush(surf);

        m_texture      = g_pHyprRenderer->createTexture(surf);
        cairo_surface_destroy(surf);

        m_texPhysW     = physW;
        m_texPhysH     = physH;
        m_texScale     = scale;
        m_texTitle     = title;
        m_texMaximized = m_maximized;
        m_texThemeRev  = g_theme.revision;
        m_texHover[0]  = m_hoverAnim[0];
        m_texHover[1]  = m_hoverAnim[1];
        m_texHover[2]  = m_hoverAnim[2];
        m_texDirty     = false;
    }

    void CTitlebarDecoration::draw(Render::CRenderContext& ctx, PHLMONITOR pMonitor, float const& a, const Render::SWindowRenderPresentation& presentation) {
        if (!m_visible || !pMonitor || !g_pHyprRenderer)
            return;

        const auto win = owningWindow();
        if (!win)
            return;

        CBox logicalBox = barBoxGlobal();
        if (logicalBox.w <= 1.0 || logicalBox.h <= 1.0)
            return;

        const double scale = pMonitor->m_scale;
        ensureTexture(logicalBox.w, logicalBox.h, scale);
        if (!m_texture)
            return;

        CBox drawBox = logicalBox;
        drawBox.translate(presentation.workspaceOffset + presentation.floatingOffset - pMonitor->m_position);
        drawBox.scale(scale);
        drawBox.round();

        CTexPassElement::SRenderData data;
        data.tex                   = m_texture;
        data.box                   = drawBox;
        data.a                     = a;
        data.overallA              = a;
        data.round                 = 0;
        data.blur                  = g_theme.blurEnabled;
        data.blurA                 = a;
        data.forceBlurBlend        = g_theme.blurEnabled;
        data.ignoreAlpha           = 0.01f;
        data.blockBlurOptimization = g_theme.blurEnabled;
        data.blurOwner             = win;
        data.workspacePresentation = presentation;
        Render::IHyprRenderer::addPassElement(ctx, makeUnique<CTexPassElement>(std::move(data)));
    }

} // namespace HyprTitlebar
