#pragma once

#include <cstddef>
#include <memory>
#include <utility>

namespace Screenshare {
    // All outputs share one guard, including when a captured window changes monitors.
    class CScanoutBlockers {
      public:
        bool blocksDirectScanout() const {
            return m_streams != 0 || hasSubmissions();
        }

        bool hasSubmissions() const {
            return m_submissions != 0;
        }

        class CSubmission;

        class CSession {
          public:
            explicit CSession(std::shared_ptr<CScanoutBlockers> blockers) : m_blockers(std::move(blockers)) {}
            CSession(const CSession&)            = delete;
            CSession& operator=(const CSession&) = delete;
            ~CSession() {
                setSharing(false);
                m_blockers->m_submissions -= m_pending;
            }

            bool sharing() const {
                return m_sharing;
            }

            void setSharing(bool sharing) {
                if (std::exchange(m_sharing, sharing) == sharing)
                    return;
                if (sharing)
                    ++m_blockers->m_streams;
                else
                    --m_blockers->m_streams;
            }

          private:
            std::shared_ptr<CScanoutBlockers> m_blockers;
            size_t                            m_pending = 0;
            bool                              m_sharing = false;

            friend class CSubmission;
        };

        class CSubmission {
          public:
            CSubmission()                              = default;
            CSubmission(const CSubmission&)            = delete;
            CSubmission& operator=(const CSubmission&) = delete;
            ~CSubmission() {
                release();
            }

            void submit(const std::shared_ptr<CSession>& session) {
                if (!m_session.expired())
                    return;
                m_session = session;
                ++session->m_pending;
                ++session->m_blockers->m_submissions;
            }

            void release() {
                if (const auto session = m_session.lock()) {
                    --session->m_pending;
                    --session->m_blockers->m_submissions;
                    m_session.reset();
                }
            }

          private:
            // Stop can retire the entire session before its buffers or DMA fences disappear.
            std::weak_ptr<CSession> m_session;
        };

      private:
        size_t m_streams     = 0;
        size_t m_submissions = 0;
    };
}
