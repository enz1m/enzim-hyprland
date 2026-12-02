#pragma once

#include <hyprutils/math/Region.hpp>

namespace Screenshare {
    // A copy-ready commit for another session can hide damage from this session.
    class CUndeliveredDamage {
      public:
        void onOutputCommit(const Hyprutils::Math::CRegion& damage, bool frameWaiting) {
            if (!frameWaiting)
                m_damage.add(damage);
        }

        Hyprutils::Math::CRegion takeForNextFrame() {
            auto damage = m_damage.copy();
            m_damage.clear();
            return damage;
        }

      private:
        Hyprutils::Math::CRegion m_damage;
    };
}
