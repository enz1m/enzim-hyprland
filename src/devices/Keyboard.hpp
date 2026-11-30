#pragma once

#include "IKeyboard.hpp"
#include <set>
#include <unordered_map>

class CEventLoopTimer;

class CKeyboard : public IKeyboard {
  public:
    static SP<CKeyboard>              create(SP<Aquamarine::IKeyboard> keeb);

    virtual bool                      isVirtual() const;
    virtual SP<Aquamarine::IKeyboard> aq();

  private:
    CKeyboard(SP<Aquamarine::IKeyboard> keeb);
    void processKey(uint32_t timeMs, uint32_t key, bool pressed);
    void acceptKey(uint32_t timeMs, uint32_t key, bool pressed);
    void emitKey(uint32_t timeMs, uint32_t key, bool pressed);
    void releaseStickyKeys(uint32_t timeMs);

    WP<Aquamarine::IKeyboard> m_keyboard;
    std::unordered_map<uint32_t, SP<CEventLoopTimer>> m_slowKeys;
    std::unordered_map<uint32_t, uint32_t> m_lastRelease;
    std::set<uint32_t> m_suppressedKeys;
    std::set<uint32_t> m_modifierTaps;
    std::set<uint32_t> m_stickyKeys;
    std::optional<uint32_t> m_stickyConsumer;

    struct {
        CHyprSignalListener destroy;
        CHyprSignalListener key;
        CHyprSignalListener modifiers;
    } m_listeners;
};
