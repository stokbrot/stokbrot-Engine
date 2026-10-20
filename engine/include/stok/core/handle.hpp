#pragma once

#include "stok/core/memory.hpp"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <utility>
#include <vector>

// Generational handles: a 32-bit slot index plus a 32-bit generation. A handle to an object that
// was destroyed fails cleanly (get() returns nullptr) instead of crashing, even after the slot is
// reused by a new object.
//
//   struct TextureTag;                               // one empty tag type per kind of object
//   using TextureHandle = stok::Handle<TextureTag>;  // handles of different tags do not mix
//   stok::HandlePool<Texture, TextureTag> textures;
//
//   TextureHandle h = textures.create(width, height);
//   if (Texture *t = textures.get(h)) { ... }        // nullptr if h is stale or null
//   textures.destroy(h);                              // false (harmless) if h is already stale
//
// Thread safety: a HandlePool is NOT thread-safe. Any number of threads may call the const
// functions (get, isAlive, forEach, size) at the same time as long as nobody creates or destroys;
// every create/destroy needs exclusive access, so lock around the pool or give each thread its own.

namespace stok {

template <typename Tag>
class Handle {
  public:
    static constexpr uint32_t NULL_INDEX = std::numeric_limits<uint32_t>::max();

    constexpr Handle() = default; // the null handle: never refers to an object

    constexpr bool isNull() const noexcept { return index_ == NULL_INDEX; }
    constexpr uint32_t index() const noexcept { return index_; }
    constexpr uint32_t generation() const noexcept { return generation_; }

    // 64-bit form for storing a handle where only a number fits (scripts, save files)
    constexpr uint64_t raw() const noexcept { return (static_cast<uint64_t>(generation_) << 32) | index_; }
    static constexpr Handle fromRaw(uint64_t value) noexcept {
        return Handle(static_cast<uint32_t>(value & 0xFFFFFFFFu), static_cast<uint32_t>(value >> 32));
    }

    friend constexpr bool operator==(const Handle &, const Handle &) = default;
    friend constexpr auto operator<=>(const Handle &, const Handle &) = default;

  private:
    template <typename, typename>
    friend class HandlePool;
    constexpr Handle(uint32_t index, uint32_t generation) noexcept : index_(index), generation_(generation) {}

    uint32_t index_ = NULL_INDEX;
    uint32_t generation_ = 0; // live objects always have generation >= 1, so a default handle is never valid
};

template <typename T, typename Tag>
class HandlePool {
  public:
    using HandleType = Handle<Tag>;

    explicit HandlePool(MemoryTag memoryTag = MemoryTag::Core) : memoryTag_(memoryTag) {}
    ~HandlePool() {
        clear();
        for (size_t i = 0; i < chunks_.size(); ++i) {
            memoryTrackFree(memoryTag_, sizeof(Slot) * CHUNK_SIZE);
        }
    }
    HandlePool(const HandlePool &) = delete;
    HandlePool &operator=(const HandlePool &) = delete;

    // Constructs a T in place. Objects never move: a pointer from get() stays valid until that
    // object is destroyed, even while other objects are created.
    template <typename... Args>
    HandleType create(Args &&...args) {
        if (freeHead_ == NULL_SLOT) {
            addChunk();
        }
        const uint32_t index = freeHead_;
        Slot &slot = slotAt(index);
        freeHead_ = slot.nextFree;
        new (slot.storage) T(std::forward<Args>(args)...);
        slot.alive = true;
        ++live_;
        return HandleType(index, slot.generation);
    }

    // True if `handle` referred to a live object, which is now destroyed. A stale or null handle
    // is not an error: nothing happens and false is returned (so a double destroy is harmless).
    bool destroy(HandleType handle) {
        Slot *slot = find(handle);
        if (!slot) {
            return false;
        }
        destroySlot(*slot, handle.index());
        return true;
    }

    T *get(HandleType handle) {
        Slot *slot = find(handle);
        return slot ? slot->object() : nullptr;
    }
    const T *get(HandleType handle) const {
        const Slot *slot = find(handle);
        return slot ? slot->object() : nullptr;
    }
    bool isAlive(HandleType handle) const { return find(handle) != nullptr; }

    // Calls fn(HandleType, T&) for every live object in slot order. Do not create or destroy
    // objects of this pool from inside fn.
    template <typename Fn>
    void forEach(Fn &&fn) {
        for (uint32_t index = 0; index < capacity(); ++index) {
            Slot &slot = slotAt(index);
            if (slot.alive) {
                fn(HandleType(index, slot.generation), *slot.object());
            }
        }
    }
    template <typename Fn>
    void forEach(Fn &&fn) const {
        for (uint32_t index = 0; index < capacity(); ++index) {
            const Slot &slot = slotAt(index);
            if (slot.alive) {
                fn(HandleType(index, slot.generation), *slot.object());
            }
        }
    }

    // Destroys every live object. All existing handles become stale.
    void clear() {
        for (uint32_t index = 0; index < capacity(); ++index) {
            Slot &slot = slotAt(index);
            if (slot.alive) {
                destroySlot(slot, index);
            }
        }
    }

    // Makes room for `count` objects up front, so creating them does not allocate.
    void reserve(size_t count) {
        while (capacity() < count) {
            addChunk();
        }
    }

    size_t size() const { return live_; }
    size_t capacity() const { return chunks_.size() * CHUNK_SIZE; }
    // Slots whose generation ran out (after ~4 billion reuses) and are never handed out again,
    // so an old handle can never match a new object by wrapping around.
    size_t retiredSlots() const { return retired_; }

    // For tests only: sets the generation of a slot that holds no object.
    void testingSetGeneration(uint32_t index, uint32_t generation) {
        if (index < capacity() && !slotAt(index).alive) {
            slotAt(index).generation = generation;
        }
    }

  private:
    static constexpr uint32_t CHUNK_SHIFT = 8;
    static constexpr uint32_t CHUNK_SIZE = 1u << CHUNK_SHIFT;
    static constexpr uint32_t NULL_SLOT = std::numeric_limits<uint32_t>::max();

    struct Slot {
        alignas(T) std::byte storage[sizeof(T)];
        uint32_t generation = 1;
        uint32_t nextFree = NULL_SLOT;
        bool alive = false;

        T *object() { return std::launder(reinterpret_cast<T *>(storage)); }
        const T *object() const { return std::launder(reinterpret_cast<const T *>(storage)); }
    };

    Slot &slotAt(uint32_t index) { return chunks_[index >> CHUNK_SHIFT][index & (CHUNK_SIZE - 1)]; }
    const Slot &slotAt(uint32_t index) const { return chunks_[index >> CHUNK_SHIFT][index & (CHUNK_SIZE - 1)]; }

    Slot *find(HandleType handle) {
        if (handle.index() >= capacity()) { // also rejects the null handle
            return nullptr;
        }
        Slot &slot = slotAt(handle.index());
        return (slot.alive && slot.generation == handle.generation()) ? &slot : nullptr;
    }
    const Slot *find(HandleType handle) const { return const_cast<HandlePool *>(this)->find(handle); }

    void destroySlot(Slot &slot, uint32_t index) {
        slot.object()->~T();
        slot.alive = false;
        --live_;
        ++slot.generation; // every handle to the destroyed object is stale from now on
        if (slot.generation == std::numeric_limits<uint32_t>::max()) {
            ++retired_; // out of generations: never reuse this slot
            return;
        }
        slot.nextFree = freeHead_;
        freeHead_ = index; // last freed, first reused
    }

    void addChunk() {
        const size_t firstIndex = capacity();
        if (firstIndex + CHUNK_SIZE >= NULL_SLOT) {
            throw std::bad_alloc(); // 4 billion slots: out of index space
        }
        chunks_.emplace_back(new Slot[CHUNK_SIZE]);
        memoryTrackAlloc(memoryTag_, sizeof(Slot) * CHUNK_SIZE);
        // the new slots join the free list in index order, in front of any slots already free
        Slot *chunk = chunks_.back().get();
        for (uint32_t i = 0; i < CHUNK_SIZE; ++i) {
            chunk[i].nextFree = (i + 1 < CHUNK_SIZE) ? static_cast<uint32_t>(firstIndex + i + 1) : freeHead_;
        }
        freeHead_ = static_cast<uint32_t>(firstIndex);
    }

    std::vector<std::unique_ptr<Slot[]>> chunks_; // fixed-size chunks that never move
    uint32_t freeHead_ = NULL_SLOT;
    size_t live_ = 0;
    size_t retired_ = 0;
    MemoryTag memoryTag_;
};

} // namespace stok

template <typename Tag>
struct std::hash<stok::Handle<Tag>> {
    size_t operator()(const stok::Handle<Tag> &handle) const noexcept { return std::hash<uint64_t>()(handle.raw()); }
};
