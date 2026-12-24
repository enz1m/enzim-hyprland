#include "FloatState.hpp"

#include "../../debug/log/Logger.hpp"
#include "../../helpers/fs/FsUtils.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <unistd.h>

#include <hyprutils/os/FileDescriptor.hpp>

using namespace Desktop;

constexpr size_t MAX_SIZES         = 256;
constexpr size_t MAX_SIZES_PER_APP = 8;
constexpr size_t MAX_APP_ID        = 256;
constexpr double MAX_DIMENSION     = 32768;
constexpr size_t MAX_FILE_SIZE     = 256 * 1024;

// Starts the line of a window that was closed maximized.
constexpr std::string_view MAXIMIZED = "maximized ";

static bool      validSize(const Vector2D& size) {
    return size.x >= 1 && size.y >= 1 && size.x <= MAX_DIMENSION && size.y <= MAX_DIMENSION;
}

static bool validAppID(const std::string& id) {
    return !id.empty() && id.size() <= MAX_APP_ID && std::ranges::none_of(id, [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}

CFloatStateCache::CFloatStateCache(std::string path) : m_path(std::move(path)) {
    load();
}

void CFloatStateCache::remember(SRememberedSize&& window) {
    window.asked = window.asked.round();
    window.size  = window.size.round();
    if (!validAppID(window.appID) || !validSize(window.asked) || !validSize(window.size))
        return;

    std::erase_if(m_sizes, [&](const auto& s) { return s.appID == window.appID && s.asked == window.asked; });
    const std::string APP = window.appID;
    m_sizes.emplace_front(std::move(window));

    size_t ofApp = 0;
    std::erase_if(m_sizes, [&](const auto& s) { return s.appID == APP && ++ofApp > MAX_SIZES_PER_APP; });
    if (m_sizes.size() > MAX_SIZES)
        m_sizes.resize(MAX_SIZES);
}

std::optional<SRememberedSize> CFloatStateCache::find(const std::string& appID, const Vector2D& asked) const {
    // Apps round their saved size on fractional scales.
    const auto NEAR = [&](const Vector2D& size) { return std::abs(size.x - asked.x) < 2 && std::abs(size.y - asked.y) < 2; };
    // An app that asks for the size it closed with restores its windows itself.
    const auto IT = std::ranges::find_if(m_sizes, [&](const auto& s) { return s.appID == appID && (NEAR(s.size) || NEAR(s.asked)); });
    return IT == m_sizes.end() ? std::nullopt : std::optional{*IT};
}

std::optional<SRememberedSize> CFloatStateCache::likely(const std::string& appID) const {
    std::optional<SRememberedSize> result;
    for (const auto& s : m_sizes) {
        if (s.appID != appID)
            continue;
        if (!result && s.maximized)
            return s;
        if (!result || s.size.x * s.size.y > result->size.x * result->size.y)
            result = s;
    }
    if (result)
        result->maximized = false;
    return result;
}

void CFloatStateCache::load() {
    std::error_code ec;
    if (m_path.empty() || std::filesystem::file_size(m_path, ec) > MAX_FILE_SIZE || ec)
        return;

    std::ifstream file(m_path);
    std::string   line;
    while (m_sizes.size() < MAX_SIZES && std::getline(file, line)) {
        // The app ID comes last because it may contain spaces.
        SRememberedSize entry;
        entry.maximized = line.starts_with(MAXIMIZED);
        std::istringstream fields(entry.maximized ? line.substr(MAXIMIZED.size()) : line);
        if (!(fields >> entry.asked.x >> entry.asked.y >> entry.size.x >> entry.size.y) || fields.get() != ' ' || !std::getline(fields, entry.appID))
            continue;
        if (validAppID(entry.appID) && validSize(entry.asked) && validSize(entry.size))
            m_sizes.emplace_back(std::move(entry));
    }
}

void CFloatStateCache::save() {
    if (m_path.empty())
        return;

    std::string content;
    for (const auto& s : m_sizes) {
        content += std::format("{}{:.0f} {:.0f} {:.0f} {:.0f} {}\n", s.maximized ? MAXIMIZED : "", s.asked.x, s.asked.y, s.size.x, s.size.y, s.appID);
    }

    if (content == m_saved)
        return;

    const auto TEMPORARY = m_path + ".new";
    ::unlink(TEMPORARY.c_str());
    Hyprutils::OS::CFileDescriptor fd{::open(TEMPORARY.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600)};
    if (!fd.isValid() || ::write(fd.get(), content.data(), content.size()) != sc<ssize_t>(content.size()) || std::rename(TEMPORARY.c_str(), m_path.c_str()) != 0) {
        LOG(Log::ERR, "[floatStateCache] couldn't save window sizes: {}", strerror(errno));
        ::unlink(TEMPORARY.c_str());
        return;
    }

    m_saved = std::move(content);
}

UP<CFloatStateCache>& Desktop::floatState() {
    static UP<CFloatStateCache> p = makeUnique<CFloatStateCache>(NFsUtils::getDataHome().transform([](const auto& home) { return home + "window-sizes"; }).value_or(""));
    return p;
}
