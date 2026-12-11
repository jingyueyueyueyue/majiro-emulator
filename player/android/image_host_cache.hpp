#pragma once
#include "../core/majiro_image.hpp"
#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <utility>

namespace majiro::android_host {

class ImageHostCache {
public:
    using ImagePtr = std::shared_ptr<majiro::Image>;

    explicit ImageHostCache(bool lru = true) : lru_(lru) {}

    ImagePtr find(const std::string& name) {
        auto found = entries_.find(name);
        if (found == entries_.end()) return {};
        touch(found);
        return found->second.image;
    }

    ImagePtr put(std::string name, majiro::Image image) {
        const size_t bytes = image.rgba.size() + image.indices.size();
        auto value = std::make_shared<majiro::Image>(std::move(image));
        auto existing = entries_.find(name);
        if (existing != entries_.end()) erase(existing);
        std::list<std::string>::iterator recency;
        if (lru_) {
            recency_.push_front(name);
            recency = recency_.begin();
        }
        Entry entry{value, bytes, ++clock_, recency};
        auto inserted = entries_.emplace(std::move(name), std::move(entry));
        bytes_ += bytes;
        ++moved_insertions_;
        moved_insertion_bytes_ += bytes;
        return inserted.first->second.image;
    }

    size_t trim(const std::string& protected_name, size_t budget) {
        size_t evicted = 0;
        while (bytes_ > budget && entries_.size() > 1) {
            auto candidate = entries_.end();
            if (lru_) {
                for (auto it = recency_.rbegin(); it != recency_.rend(); ++it) {
                    ++eviction_scan_entries_;
                    if (*it == protected_name) continue;
                    candidate = entries_.find(*it);
                    break;
                }
            } else {
                for (auto it = entries_.begin(); it != entries_.end(); ++it) {
                    ++eviction_scan_entries_;
                    if (it->first == protected_name) continue;
                    if (candidate == entries_.end() ||
                        it->second.last_used < candidate->second.last_used)
                        candidate = it;
                }
            }
            if (candidate == entries_.end()) break;
            erase(candidate);
            ++evicted;
        }
        return evicted;
    }

    void clear() {
        entries_.clear();
        recency_.clear();
        bytes_ = 0;
    }

    size_t size() const { return entries_.size(); }
    size_t bytes() const { return bytes_; }
    bool lru() const { return lru_; }
    uint64_t moved_insertions() const { return moved_insertions_; }
    uint64_t moved_insertion_bytes() const { return moved_insertion_bytes_; }
    uint64_t eviction_scan_entries() const { return eviction_scan_entries_; }

private:
    struct Entry {
        ImagePtr image;
        size_t bytes = 0;
        uint64_t last_used = 0;
        std::list<std::string>::iterator recency;
    };
    using Entries = std::map<std::string, Entry>;

    void touch(Entries::iterator it) {
        it->second.last_used = ++clock_;
        if (lru_) recency_.splice(recency_.begin(), recency_, it->second.recency);
    }

    void erase(Entries::iterator it) {
        bytes_ -= it->second.bytes;
        if (lru_) recency_.erase(it->second.recency);
        entries_.erase(it);
    }

    bool lru_ = true;
    Entries entries_;
    std::list<std::string> recency_;
    size_t bytes_ = 0;
    uint64_t clock_ = 0;
    uint64_t moved_insertions_ = 0;
    uint64_t moved_insertion_bytes_ = 0;
    uint64_t eviction_scan_entries_ = 0;
};

}
