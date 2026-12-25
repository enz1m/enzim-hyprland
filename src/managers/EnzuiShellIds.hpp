#pragma once

#include <algorithm>
#include <array>
#include <string_view>

// The controls of the screen recorder, which captures leave out. Reserved for its verified executable.
inline constexpr std::string_view ENZUI_RECORDER_CONTROLS = "dev.enzim.Studio.Control";

// Wayland app IDs of the Shell's own surfaces and dialogs. Project apps share the dev.enzim. prefix,
// so only these names are reserved for verified Shell executables.
inline bool enzuiShellAppId(std::string_view id) {
    constexpr std::string_view PREFIX = "dev.enzim.";
    if (!id.starts_with(PREFIX))
        return false;
    id.remove_prefix(PREFIX.size());
    for (const std::string_view stem : {std::string_view{"SecondaryBar-"}, std::string_view{"Capture-"}}) {
        if (id.starts_with(stem) && id.size() > stem.size() &&
            std::ranges::all_of(id.substr(stem.size()), [](char c) { return c >= '0' && c <= '9'; }))
            return true;
    }
    static constexpr std::array<std::string_view, 41> NAMES = {
        "AgentConsent",  "AssistantPanel",    "AssistantTrigger", "Authentication",     "Capture",        "ClipboardPreview",
        "ControlCenter", "Desktop",           "DevTools",         "Dictation",          "DictationPermission",
        "Dock",          "DriveUnlock",       "EmojiPicker",      "FileChooser",        "GlassSample",    "Keyboard",
        "KeyringPrompt", "Launcher",          "NetworkSecrets",   "NotificationCenter", "NotificationToasts",
        "Osd",           "Pinentry",          "PluginPanel",      "PortalAccess",       "PortalDialog",   "PortalPrint",
        "QuickSearch",   "RemotePlaceholder", "Settings",         "SharePicker",        "Shortcuts",      "Sidebar",
        "SidebarBacking", "SidebarPane",      "Switcher",         "Welcome",            "WindowSpread",   "WorkspaceOverview",
        "WritingTools",
    };
    return std::ranges::find(NAMES, id) != NAMES.end();
}
