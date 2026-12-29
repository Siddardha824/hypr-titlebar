#pragma once

#include <chrono>
#include <optional>
#include <string>

#include <src/layout/LayoutManager.hpp>
#include <src/render/Texture.hpp>
#include <src/render/decorations/IHyprWindowDecoration.hpp>

#include "theme.hpp"
#include "window_ops.hpp"

namespace HyprTitlebar {

    enum class eHoverButton : uint8_t {
        NONE = 0,
        MINIMIZE,
        MAXIMIZE,
        CLOSE,
    };

    class CTitlebarDecoration : public IHyprWindowDecoration {
      public:
        explicit CTitlebarDecoration(PHLWINDOW window);
        virtual ~CTitlebarDecoration() override;

        virtual SDecorationPositioningInfo getPositioningInfo() override;
        virtual void                       onPositioningReply(const SDecorationPositioningReply& reply) override;
        virtual void                       draw(Render::CRenderContext& ctx, PHLMONITOR pMonitor, float const& a, const Render::SWindowRenderPresentation& presentation) override;
        virtual eDecorationType            getDecorationType() override;
        virtual void                       updateWindow(PHLWINDOW window) override;
        virtual void                       damageEntire() override;
        virtual bool                       onInputOnDeco(const eInputType type, const Vector2D& mouseCoords, std::any data = {}) override;
        virtual eDecorationLayer           getDecorationLayer() override;
        virtual uint64_t                   getDecorationFlags() override;
        virtual std::string                getDisplayName() override;
        virtual void                       onWindowFocus() override;

        void                               syncMaximizedState();
        void                               scheduleMaximizedSync();
        void                               onThemeChanged();
        bool                               updateHover(const Vector2D& globalMouse);
        bool                               handlePendingRestoreMove(const Vector2D& globalMouse);
        void                               clearPendingRestore();
        bool                               tickHoverAnimation(double dtSeconds);
        bool                               needsAnimationTick() const;
        bool                               isVisible() const;
        void                               setVisible(bool visible);
        CBox                               barBoxGlobal() const;
        CBox                               outerBoxGlobal() const;
        std::optional<Layout::eRectCorner> hitTestResizeEdge(const Vector2D& globalMouse) const;
        bool                               isInTitlebarSeam(const Vector2D& globalMouse) const;
        bool                               beginEdgeResizeIfHit(const Vector2D& globalMouse);

      private:
        eHoverButton                       hitTestButton(const Vector2D& local) const;
        void                               ensureTexture(double logicalW, double logicalH, double scale);
        void                               invalidateTexture();
        void                               handleLeftPress(const Vector2D& globalMouse);

        bool                               m_visible = false;
        CBox                               m_assignedGeometry{};
        bool                               m_maximized = false;

        // Smooth hover progress (0.0 idle -> 1.0 hovered)
        eHoverButton                       m_hovered = eHoverButton::NONE;
        float                              m_hoverAnim[3]{0.f, 0.f, 0.f}; // [min, max, close]

        // Double-click & drag-to-restore state
        std::chrono::steady_clock::time_point m_lastClickTime{};
        bool                               m_hasLastClick = false;
        struct SPendingRestore {
            bool           active = false;
            Vector2D       startMouse{};
            SMaximizeState state{};
            std::string    statePath;
        } m_pendingRestore;

        // Cached Cairo GPU texture
        SP<Render::ITexture>               m_texture;
        bool                               m_texDirty     = true;
        int                                m_texPhysW     = 0;
        int                                m_texPhysH     = 0;
        double                             m_texScale     = 1.0;
        std::string                        m_texTitle;
        bool                               m_texMaximized = false;
        uint64_t                           m_texThemeRev  = 0;
        float                              m_texHover[3]{-1.f, -1.f, -1.f};
    };

    const STheme& currentTheme();
    void          setTheme(STheme theme);
    void          requestAnimationPump();

} // namespace HyprTitlebar
