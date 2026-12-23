#pragma once

#include <cstdint>
#include <deque>
#include <optional>
#include <string>

#include "../../helpers/math/Math.hpp"
#include "../../helpers/memory/Memory.hpp"

namespace Desktop {
    struct SRememberedSize {
        std::string appID;
        // The size the app asked for when its window opened. It tells windows of one app apart.
        Vector2D asked;
        Vector2D size;
    };

    // The last size of floating windows, kept across compositor restarts.
    class CFloatStateCache {
      public:
        // An empty path keeps the sizes in memory only.
        explicit CFloatStateCache(std::string path);

        void                    remember(SRememberedSize&& window);
        void                    save();
        std::optional<Vector2D> find(const std::string& appID, const Vector2D& asked) const;
        std::optional<Vector2D> largest(const std::string& appID) const;

      private:
        void                        load();

        std::string                 m_path;
        std::string                 m_saved;
        std::deque<SRememberedSize> m_sizes; // most recent first
    };

    UP<CFloatStateCache>& floatState();
}
