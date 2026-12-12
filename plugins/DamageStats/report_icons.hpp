// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "cabbird/sdk/cpp.hpp"
#include "cabbird/sdk/services/ui_resources.h"
#include <miniz.h>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace damage_stats {
class ReportIcons {
    struct Image {
        std::vector<std::uint8_t> png;
        CabbirdGenerationHandleV1 texture{};
        std::uint64_t seen{};
    };
    std::map<std::string, Image> images_;
    std::uint64_t frame_{};
    unsigned requested_{};

    static bool Named(std::string_view name) {
        const auto dash = name.find('-');
        if (dash == name.npos || !name.ends_with(".png") || name.size() <= dash + 5) return false;
        const auto kind = name.substr(0, dash);
        return (kind == "hero" || kind == "kibo" || kind == "skill" || kind == "essence" || kind == "element") &&
            name.substr(dash + 1, name.size() - dash - 5).find_first_not_of("0123456789") == name.npos;
    }

public:
    // Lifecycle only. Keep PNG bytes, never perform filesystem or archive I/O in a render callback.
    void Load(const std::filesystem::path& package) {
        struct Reader {
            mz_zip_archive zip{};
            ~Reader() { if (zip.m_pState) mz_zip_reader_end(&zip); }
        };
        const auto path = package / "assets" / "icons.zip";
        FILE* streamFile{};
        _wfopen_s(&streamFile, path.c_str(), L"rb");
        std::unique_ptr<FILE, decltype(&fclose)> file(streamFile, &fclose);
        Reader input;
        std::size_t remaining = 32 * 1024 * 1024;
        if (file && mz_zip_reader_init_cfile(&input.zip, file.get(), 0, 0)) {
            for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&input.zip); ++i) {
                mz_zip_archive_file_stat info{};
                if (!mz_zip_reader_file_stat(&input.zip, i, &info) || !Named(info.m_filename) ||
                    !info.m_uncomp_size || info.m_uncomp_size > 1024 * 1024 || info.m_uncomp_size > remaining) continue;
                std::vector<std::uint8_t> bytes(static_cast<std::size_t>(info.m_uncomp_size));
                if (!mz_zip_reader_extract_to_mem(&input.zip, i, bytes.data(), bytes.size(), 0)) continue;
                remaining -= bytes.size();
                images_[info.m_filename].png = std::move(bytes);
            }
        }
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(package / "icons", ec)) {
            if (!entry.is_regular_file(ec) || entry.is_symlink(ec)) continue;
            const auto name = entry.path().filename().u8string();
            const std::string key(name.begin(), name.end());
            const auto size = entry.file_size(ec);
            if (!Named(key) || ec || !size || size > 1024 * 1024 || size > remaining) continue;
            std::ifstream stream(entry.path(), std::ios::binary);
            std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
            if (!stream.read(reinterpret_cast<char*>(bytes.data()), bytes.size()) ||
                bytes.size() < 8 || std::memcmp(bytes.data(), "\x89PNG\r\n\x1a\n", 8)) continue;
            remaining -= bytes.size();
            images_[key].png = std::move(bytes);
        }
    }

    // Immutable after Load. The timeline worker only reads the encoded bytes.
    std::span<const std::uint8_t> Skill(const std::string& id) const {
        const auto it = images_.find("skill-" + id + ".png");
        if (it == images_.end()) return {};
        return it->second.png;
    }

    void Frame(const CabbirdTextureServiceV1* textures) {
        requested_ = 0;
        if (++frame_ % 60 == 0) Release(textures, false);
    }
    void Release(const CabbirdTextureServiceV1* textures, bool all = true) {
        if (!textures) return;
        for (auto& [key, image] : images_)
            if (image.texture.id && (all || frame_ - image.seen > 60))
                textures->release(textures->user, std::exchange(image.texture, {}));
    }
    bool Draw(const CabbirdTextureServiceV1* textures, std::string_view kind, const std::string& id, float size) {
        if (!textures || id.empty()) return false;
        const auto found = images_.find(std::string(kind) + "-" + id + ".png");
        if (found == images_.end()) return false;
        auto& icon = found->second;
        icon.seen = frame_;
        if (!icon.texture.id) {
            if (requested_ >= 2) return false;
            ++requested_;
            CabbirdTextureRequestV1 desc{sizeof(desc)};
            desc.format = CABBIRD_TEXTURE_FORMAT_V1_AUTO;
            desc.encoded_bytes = {icon.png.data(), icon.png.size()};
            if (!cabbird::sdk::Succeeded(textures->request(textures->user, &desc, &icon.texture))) return false;
        }
        return cabbird::sdk::Succeeded(textures->draw(textures->user, icon.texture, size, size, 0xffffffff));
    }
};
} // namespace damage_stats
