#include "Keyboard.hpp"
#include "../defines.hpp"
#include "../config/ConfigValue.hpp"
#include "../managers/eventLoop/EventLoopManager.hpp"

#include <aquamarine/input/Input.hpp>
#include <linux/input-event-codes.h>

using namespace std::chrono_literals;

static bool stickyModifier(uint32_t key) {
    return key == KEY_LEFTSHIFT || key == KEY_RIGHTSHIFT || key == KEY_LEFTCTRL || key == KEY_RIGHTCTRL ||
        key == KEY_LEFTALT || key == KEY_RIGHTALT || key == KEY_LEFTMETA || key == KEY_RIGHTMETA;
}

SP<CKeyboard> CKeyboard::create(SP<Aquamarine::IKeyboard> keeb) {
    SP<CKeyboard> pKeeb = SP<CKeyboard>(new CKeyboard(keeb));

    pKeeb->m_self = pKeeb;

    return pKeeb;
}

bool CKeyboard::isVirtual() const {
    return false;
}

SP<Aquamarine::IKeyboard> CKeyboard::aq() {
    return m_keyboard.lock();
}

CKeyboard::CKeyboard(SP<Aquamarine::IKeyboard> keeb) : m_keyboard(keeb) {
    if (!keeb)
        return;

    m_listeners.destroy = keeb->events.destroy.listen([this] {
        for (const auto& [key, timer] : m_slowKeys)
            timer->cancel();
        m_slowKeys.clear();
        m_keyboard.reset();
        m_events.destroy.emit();
    });

    m_listeners.key = keeb->events.key.listen([this](const Aquamarine::IKeyboard::SKeyEvent& event) {
        processKey(event.timeMs, event.key, event.pressed);
    });

    m_listeners.modifiers = keeb->events.modifiers.listen([this] {
        updateModifiersState();

        m_keyboardEvents.modifiers.emit(SModifiersEvent{
            .depressed = m_modifiersState.depressed,
            .latched   = m_modifiersState.latched,
            .locked    = m_modifiersState.locked,
            .group     = m_modifiersState.group,
        });
    });

    m_deviceName = keeb->getName();
}

void CKeyboard::processKey(uint32_t timeMs, uint32_t key, bool pressed) {
    static const auto SLOW = CConfigValue<Config::BOOL>("input:enzui_slow_keys");
    static const auto BOUNCE = CConfigValue<Config::BOOL>("input:enzui_bounce_keys");
    if (key > KEY_MAX)
        return;
    if (!pressed) {
        if (const auto pending = m_slowKeys.find(key); pending != m_slowKeys.end()) {
            pending->second->cancel();
            m_slowKeys.erase(pending);
            return;
        }
        if (m_suppressedKeys.erase(key) != 0)
            return;
        if (*BOUNCE)
            m_lastRelease.insert_or_assign(key, timeMs);
        acceptKey(timeMs, key, false);
        return;
    }
    if (m_slowKeys.contains(key) || m_suppressedKeys.contains(key))
        return;
    if (const auto previous = m_lastRelease.find(key); *BOUNCE && previous != m_lastRelease.end() &&
        uint32_t(timeMs - previous->second) < 250) {
        m_suppressedKeys.insert(key);
        return;
    }
    if (!*SLOW) {
        acceptKey(timeMs, key, true);
        return;
    }
    auto timer = makeShared<CEventLoopTimer>(
        350ms,
        [weak = m_self, timeMs, key](SP<CEventLoopTimer>, void*) {
            if (const auto owner = weak.lock()) {
                auto keyboard = static_cast<CKeyboard*>(owner.get());
                if (keyboard->m_slowKeys.erase(key) != 0 && keyboard->aq())
                    keyboard->acceptKey(timeMs + 350, key, true);
            }
        },
        nullptr);
    m_slowKeys.emplace(key, timer);
    g_pEventLoopManager->addTimer(timer);
}

void CKeyboard::acceptKey(uint32_t timeMs, uint32_t key, bool pressed) {
    static const auto STICKY = CConfigValue<Config::BOOL>("input:enzui_sticky_keys");
    if (!*STICKY) {
        m_modifierTaps.clear();
        releaseStickyKeys(timeMs);
        emitKey(timeMs, key, pressed);
        return;
    }
    if (stickyModifier(key)) {
        if (pressed) {
            if (m_stickyKeys.erase(key) != 0) {
                emitKey(timeMs, key, false);
                m_suppressedKeys.insert(key);
                return;
            }
            m_modifierTaps.insert(key);
        } else if (m_modifierTaps.erase(key) != 0) {
            m_stickyKeys.insert(key);
            return;
        }
    } else if (pressed) {
        m_modifierTaps.clear();
        if (!m_stickyKeys.empty() && !m_stickyConsumer)
            m_stickyConsumer = key;
    }
    emitKey(timeMs, key, pressed);
    if (!pressed && m_stickyConsumer == key)
        releaseStickyKeys(timeMs);
}

void CKeyboard::releaseStickyKeys(uint32_t timeMs) {
    m_stickyConsumer.reset();
    for (const auto key : m_stickyKeys)
        emitKey(timeMs, key, false);
    m_stickyKeys.clear();
}

void CKeyboard::emitKey(uint32_t timeMs, uint32_t key, bool pressed) {
    const auto UPDATED = updatePressed(key, pressed);
    m_keyboardEvents.key.emit(SKeyEvent{
        .timeMs  = timeMs,
        .keycode = key,
        .state   = pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED,
    });
    if (UPDATED)
        updateXkbStateWithKey(key + 8, pressed);
}
