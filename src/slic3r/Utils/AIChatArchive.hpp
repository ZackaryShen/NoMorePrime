#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <nlohmann/json.hpp>
#include "AIPrintAssistantProvider.hpp"

namespace Slic3r::AIPrintAssistant::Archive {

// Only the visible conversation belongs here. Provider messages also carry
// private reasoning, tool calls, attachments and snapshots of the project.
struct Entry
{
    bool        user;
    std::string text;
    unsigned    attachments = 0;
};

struct Chat
{
    std::string        id, provider, model;
    int64_t            updated = 0;
    std::vector<Entry> entries;
    std::string        provider_slot;
};

inline constexpr size_t MAX_CHAT_BYTES = 1024 * 1024;
inline constexpr size_t MAX_ENTRIES    = 1000;
inline constexpr size_t MAX_CHATS      = 200;
inline constexpr size_t MAX_LIST_BYTES = 32 * MAX_CHAT_BYTES;

namespace detail {
namespace fs = std::filesystem;
using Json   = nlohmann::json;

inline std::string new_id()
{
    std::random_device                      random;
    std::uniform_int_distribution<unsigned> hex(0, 15);
    std::string id(32, '0');
    for (char& digit : id)
        digit = "0123456789abcdef"[hex(random)];
    return id;
}

inline bool valid_id(const std::string& id)
{
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string::npos;
}

inline fs::path directory(const std::string& folder)
{
    if (folder.empty() || folder.find('\0') != std::string::npos)
        throw std::runtime_error("Invalid chat history folder.");
    return fs::u8path(folder);
}

inline bool valid(const Chat& chat)
{
    if (chat.entries.empty() || !chat.entries.front().user || chat.entries.size() > MAX_ENTRIES ||
        chat.provider.size() > 512 || chat.model.size() > 512 || chat.provider_slot.size() > 128 ||
        chat.provider_slot.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos)
        return false;
    size_t bytes = 0;
    for (const auto& entry : chat.entries) {
        if (entry.text.size() > MAX_CHAT_BYTES - bytes || (entry.text.empty() && !entry.attachments) ||
            entry.attachments > MAX_IMAGES || (!entry.user && entry.attachments) || entry.text.find('\0') != std::string::npos)
            return false;
        bytes += entry.text.size();
    }
    return true;
}

inline bool decode(const std::string& data, Chat& chat)
{
    // A bad file should neither hide unrelated conversations nor cause an
    // arbitrarily deep JSON tree to be constructed on the UI thread.
    try {
        const auto doc = Json::parse(data, [](int depth, Json::parse_event_t, Json&) {
            if (depth > 4)
                throw std::invalid_argument("Nested chat record.");
            return true;
        });
        const auto& entries = doc.at("entries");
        const auto& updated = doc.at("updated");
        if (doc.at("version") != 1 || doc.at("id") != chat.id || !entries.is_array() || entries.size() > MAX_ENTRIES ||
            !updated.is_number_unsigned() || updated.get<uint64_t>() > 32503680000ULL)
            return false;
        chat.updated       = updated.get<int64_t>();
        chat.provider      = doc.at("provider").get<std::string>();
        chat.model         = doc.at("model").get<std::string>();
        chat.provider_slot = doc.value("provider_slot", std::string());
        for (const auto& item : entries) {
            const auto& count = item.at("attachments");
            if (!count.is_number_unsigned() || count.get<uint64_t>() > MAX_IMAGES)
                return false;
            chat.entries.push_back({item.at("user").get<bool>(), item.at("text").get<std::string>(), count.get<unsigned>()});
        }
        return valid(chat);
    } catch (const Json::exception&) {
        return false;
    } catch (const std::invalid_argument&) {
        return false;
    }
}
} // namespace detail

inline void save(const std::string& folder, Chat& chat)
{
    namespace fs = std::filesystem;
    using detail::Json;
    const auto dir = detail::directory(folder);
    const auto id  = chat.id.empty() ? detail::new_id() : chat.id;
    if (!detail::valid_id(id) || !detail::valid(chat))
        throw std::runtime_error("Chat history entry is invalid or too large.");

    const auto updated = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    Json doc = {{"version", 1}, {"id", id}, {"updated", updated}, {"provider", chat.provider}, {"model", chat.model},
                {"provider_slot", chat.provider_slot}, {"entries", Json::array()}};
    for (const auto& entry : chat.entries)
        doc["entries"].push_back({{"user", entry.user}, {"text", entry.text}, {"attachments", entry.attachments}});
    const auto data = doc.dump();
    if (data.size() > MAX_CHAT_BYTES)
        throw std::runtime_error("Conversation exceeds the local chat history size limit.");

    fs::create_directories(dir);
    const auto destination = dir / (id + ".json");
    const auto temp        = dir / (detail::new_id() + ".tmp");
    // A failed write must leave the previous version intact. Rename within
    // the same directory only after close has flushed the complete file.
    try {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        out.close();
        fs::rename(temp, destination);
    } catch (...) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        throw;
    }
    chat.id      = id;
    chat.updated = updated;
}

inline std::vector<Chat> list(const std::string& folder)
{
    namespace fs = std::filesystem;
    const auto dir = detail::directory(folder);
    if (!fs::exists(dir))
        return {};

    // Bound the file index and the combined amount of transcript text loaded.
    // Older files stay on disk. A deletion makes room for the next older chat.
    std::multimap<fs::file_time_type, fs::path> recent;
    for (const auto& file : fs::directory_iterator(dir)) {
        const auto& path = file.path();
        if (path.extension() != ".json" || !detail::valid_id(path.stem().u8string()))
            continue;
        std::error_code ec;
        if (!fs::is_regular_file(file.symlink_status(ec)) || file.file_size(ec) > MAX_CHAT_BYTES || ec)
            continue;
        const auto modified = file.last_write_time(ec);
        if (ec)
            continue;
        recent.emplace(modified, path);
        if (recent.size() > MAX_CHATS)
            recent.erase(recent.begin());
    }

    std::vector<Chat> chats;
    size_t            remaining = MAX_LIST_BYTES;
    for (auto it = recent.rbegin(); it != recent.rend(); ++it) {
        std::ifstream in(it->second, std::ios::binary | std::ios::ate);
        const std::streamoff size = in.tellg();
        if (size <= 0 || size > std::streamoff(MAX_CHAT_BYTES))
            continue;
        if (size_t(size) > remaining)
            break;
        remaining -= size_t(size);
        std::string data(size_t(size), '\0');
        if (!in.seekg(0).read(data.data(), size))
            continue;
        Chat chat;
        chat.id = it->second.stem().u8string();
        if (detail::decode(data, chat))
            chats.push_back(std::move(chat));
    }
    std::stable_sort(chats.begin(), chats.end(), [](const Chat& a, const Chat& b) { return a.updated > b.updated; });
    return chats;
}

inline void remove(const std::string& folder, const std::string& id)
{
    namespace fs = std::filesystem;
    if (!detail::valid_id(id))
        throw std::runtime_error("Invalid chat history ID.");
    const auto path = detail::directory(folder) / (id + ".json");
    if (!fs::is_regular_file(fs::symlink_status(path)) || !fs::remove(path))
        throw std::runtime_error("Could not remove the selected conversation.");
}

} // namespace Slic3r::AIPrintAssistant::Archive
