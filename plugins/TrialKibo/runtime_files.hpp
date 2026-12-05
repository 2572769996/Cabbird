#pragma once

#include "cabbird/sdk/cpp.hpp"
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <streambuf>
#include <utility>

namespace trial_kibo {

// Game and Render use memory snapshots. Only Load, Worker and Stop touch disk.
class RuntimeFiles {
public:
    void Bind(const CabbirdHostApiV1* host) {
        const cabbird::sdk::Host services(host);
        scheduler_ = services.Query<CabbirdSchedulerServiceV1>(CABBIRD_SCHEDULER_SERVICE_V1_ID).get();
        core_ = services.Query<CabbirdCoreServiceV1>(CABBIRD_CORE_SERVICE_V1_ID).get();
    }

    void Load(const std::string& output_directory, const std::string& asset_directory) {
        directory_ = output_directory;
        for (const auto& entry : std::filesystem::directory_iterator(asset_directory)) {
            if (!entry.is_regular_file()) continue;
            if (auto text = ReadDisk(entry.path()))
                assets_.emplace(output_directory + "\\" + entry.path().filename().string(), std::move(*text));
        }
        if (std::filesystem::is_directory(output_directory)) {
            for (const auto& entry : std::filesystem::directory_iterator(output_directory)) {
                if (!entry.is_regular_file() || entry.path().extension() != ".txt") continue;
                if (auto text = ReadDisk(entry.path())) files_[entry.path().string()].text = std::move(*text);
            }
        }
    }

    using TableOverrides = std::map<std::string, std::optional<std::string>>;

    TableOverrides ReadTableOverrides() const {
        TableOverrides overrides;
        for (const char* name : {"pet_names.txt", "pet.txt", "pet_dna.txt", "pet_feature.txt", "pet_meta.txt",
                                 "mount_list.txt", "pet_skins.txt", "home_talents.txt"}) {
            const auto path = directory_ + "\\" + name;
            overrides.emplace(path, ReadDisk(path));
        }
        return overrides;
    }

    void PublishTableOverrides(TableOverrides overrides) {
        std::scoped_lock lock(gate_);
        for (auto& [path, text] : overrides) {
            const auto file = files_.find(path);
            if (file != files_.end() && file->second.dirty) continue;
            if (text) files_[path].text = std::move(*text);
            else files_.erase(path);
        }
    }

    std::pair<bool, std::string> Read(const std::string& path) {
        std::scoped_lock lock(gate_);
        if (const auto file = files_.find(path); file != files_.end()) return {true, file->second.text};
        if (const auto asset = assets_.find(path); asset != assets_.end()) return {true, asset->second};
        return {false, {}};
    }

    void Replace(const std::string& path, std::string text) {
        std::scoped_lock lock(gate_);
        files_[path] = {std::move(text), true};
    }

    void Reset(const std::string& path) {
        Replace(path, {});
    }

    void Append(const std::string& path, const char* data, std::size_t count) {
        std::scoped_lock lock(gate_);
        auto [file, inserted] = files_.try_emplace(path);
        if (inserted) {
            if (const auto asset = assets_.find(path); asset != assets_.end()) file->second.text = asset->second;
        }
        file->second.text.append(data, count);
        file->second.dirty = true;
    }

    bool Schedule(CabbirdTaskCallbackV1 callback, void* user, CabbirdGenerationHandleV1& task) const {
        return scheduler_ && cabbird::sdk::Succeeded(scheduler_->schedule(
            scheduler_->user, 0, callback, user, &task)) && task.id != 0;
    }

    void ScheduleFlush() noexcept {
        try {
            std::scoped_lock lock(gate_);
            if (scheduled_) return;
            bool dirty = false;
            for (const auto& [path, file] : files_) dirty |= file.dirty;
            if (!dirty) return;
            CabbirdGenerationHandleV1 task{};
            scheduled_ = Schedule(SaveTask, this, task);
        } catch (...) {}
    }

    bool Flush() noexcept {
        try {
            std::scoped_lock io_lock(io_gate_);
            std::map<std::string, std::string> pending;
            {
                std::scoped_lock lock(gate_);
                for (auto& [path, file] : files_) {
                    if (file.dirty) {
                        pending.emplace(path, file.text);
                        file.dirty = false;
                    }
                }
            }
            if (pending.empty()) return true;
            std::error_code error;
            std::filesystem::create_directories(directory_, error);
            bool saved = true;
            for (const auto& [path, text] : pending) {
                std::ofstream output(path, std::ios::binary | std::ios::trunc);
                output.write(text.data(), static_cast<std::streamsize>(text.size()));
                output.close();
                if (!output) {
                    std::scoped_lock lock(gate_);
                    files_[path].dirty = true;
                    saved = false;
                }
            }
            if (!saved && core_ && core_->log) core_->log(core_->user,
                CABBIRD_CORE_LOG_LEVEL_V1_WARNING, cabbird::sdk::StringView("TrialKibo diagnostic export failed"));
            return saved;
        } catch (...) { return false; }
    }

private:
    static std::optional<std::string> ReadDisk(const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        if (!input) return std::nullopt;
        return std::string(std::istreambuf_iterator<char>(input), {});
    }

    struct File { std::string text; bool dirty{}; };
    static void CABBIRD_CALL SaveTask(void* raw, CabbirdGenerationHandleV1) noexcept {
        auto& files = *static_cast<RuntimeFiles*>(raw);
        {
            std::scoped_lock lock(files.gate_);
            files.scheduled_ = false;
        }
        files.Flush();
    }
    std::mutex gate_, io_gate_;
    std::map<std::string, File> files_;
    std::map<std::string, std::string> assets_;
    std::string directory_;
    const CabbirdSchedulerServiceV1* scheduler_{};
    const CabbirdCoreServiceV1* core_{};
    bool scheduled_{};
};

class FileInput : public std::istringstream {
public:
    FileInput(RuntimeFiles& files, const std::string& path) {
        const auto [found, text] = files.Read(path);
        str(text);
        if (!found) setstate(std::ios::failbit);
    }
    void close() {}
};

class FileOutputBuffer : public std::streambuf {
public:
    FileOutputBuffer(RuntimeFiles& files, const std::string& path, std::ios::openmode mode)
        : files_(files), path_(path) { if (!(mode & std::ios::app)) files_.Reset(path); }
private:
    std::streamsize xsputn(const char* data, std::streamsize count) override {
        files_.Append(path_, data, static_cast<std::size_t>(count));
        return count;
    }
    int_type overflow(int_type c) override {
        if (!traits_type::eq_int_type(c, traits_type::eof())) {
            const char byte = traits_type::to_char_type(c);
            files_.Append(path_, &byte, 1);
        }
        return traits_type::not_eof(c);
    }
    RuntimeFiles& files_;
    std::string path_;
};

class FileOutput : public std::ostream {
public:
    FileOutput(RuntimeFiles& files, const std::string& path, std::ios::openmode mode = std::ios::trunc)
        : std::ostream(nullptr), buffer_(files, path, mode) { rdbuf(&buffer_); }
    void close() { flush(); }
private:
    FileOutputBuffer buffer_;
};

} // namespace trial_kibo
