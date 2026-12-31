#pragma once

#include <hyprutils/animation/AnimationManager.hpp>
#include <hyprutils/animation/AnimatedVariable.hpp>

#include "../defines.hpp"
#include "../helpers/AnimatedVariable.hpp"
#include "../desktop/DesktopTypes.hpp"
#include "../helpers/time/Timer.hpp"
#include "../managers/eventLoop/EventLoopTimer.hpp"

#include <chrono>
#include <vector>

namespace Animation {

    class CHyprAnimationManager : public Hyprutils::Animation::CAnimationManager {
      public:
        CHyprAnimationManager();

        void tick();
        void frameTick();
        void requestTick();

        // Keeps a window that is about to grow at rest until its client has drawn the new
        // size, so the movement does not stretch the old content.
        void         holdForContent(PHLWINDOW window);
        void         cancelHold(PHLWINDOW window);
        bool         isHeld(const Desktop::View::CWindow* window) const;
        void         onWindowContent(PHLWINDOW window);
        virtual void scheduleTick();
        virtual void onTicked();

        // Reset tick state after session changes (suspend/wake, lock/unlock)
        void resetTickState();

        using SAnimationPropertyConfig = Hyprutils::Animation::SAnimationPropertyConfig;
        template <Animable VarType>
        void createAnimation(const VarType& v, PHLANIMVAR<VarType>& pav, SP<SAnimationPropertyConfig> pConfig, eAVarDamagePolicy policy) {
            constexpr const eAnimatedVarType EAVTYPE = typeToeAnimatedVarType<VarType>;
            pav                                      = makeUnique<CAnimatedVariable<VarType>>();

            pav->create2(EAVTYPE, sc<Hyprutils::Animation::CAnimationManager*>(this), pav, v);
            pav->setConfig(pConfig);
            pav->m_Context.eDamagePolicy = policy;
        }

        template <Animable VarType>
        void createAnimation(const VarType& v, PHLANIMVAR<VarType>& pav, SP<SAnimationPropertyConfig> pConfig, PHLWINDOW pWindow, eAVarDamagePolicy policy) {
            createAnimation(v, pav, pConfig, policy);
            pav->m_Context.pWindow = pWindow;
        }
        template <Animable VarType>
        void createAnimation(const VarType& v, PHLANIMVAR<VarType>& pav, SP<SAnimationPropertyConfig> pConfig, PHLWINDOW pWindow, SP<IHyprWindowDecoration> pDecoration,
                             eAVarDamagePolicy policy) {
            createAnimation(v, pav, pConfig, pWindow, policy);
            pav->m_Context.pDecoration = pDecoration;
        }
        template <Animable VarType>
        void createAnimation(const VarType& v, PHLANIMVAR<VarType>& pav, SP<SAnimationPropertyConfig> pConfig, PHLWORKSPACE pWorkspace, eAVarDamagePolicy policy) {
            createAnimation(v, pav, pConfig, policy);
            pav->m_Context.pWorkspace = pWorkspace;
        }
        template <Animable VarType>
        void createAnimation(const VarType& v, PHLANIMVAR<VarType>& pav, SP<SAnimationPropertyConfig> pConfig, PHLLS pLayer, eAVarDamagePolicy policy) {
            createAnimation(v, pav, pConfig, policy);
            pav->m_Context.pLayer = pLayer;
        }

        std::string         styleValidInConfigVar(const std::string&, const std::string&);

        SP<CEventLoopTimer> m_animationTimer;

        float               m_lastTickTimeMs;

      private:
        struct SHeldWindow {
            PHLWINDOWREF                          window;
            std::chrono::steady_clock::time_point since;
        };

        void                     dropHold(PHLWINDOW window);
        void                     restart(PHLWINDOW window);
        void                     releaseExpired();
        void                     refreshPointerLater(PHLWINDOW window);

        std::vector<SHeldWindow> m_held;

        // Windows that stopped waiting before their content came. Until it does, the pointer
        // can only be matched to the old content.
        std::vector<PHLWINDOWREF> m_pointerRefreshes;

        bool                      m_tickScheduled       = false;
        bool                      m_manualTickRequested = false;
        bool                      m_lastTickValid       = false;
        CTimer                    m_lastTickTimer;
    };

    UP<CHyprAnimationManager>& mgr();
}
