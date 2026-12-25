#pragma once
// An array whose copies share what neither changed.

#include <algorithm>
#include <atomic>
#include <compare>
#include <cstddef>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

namespace sta::util
{
    /// @brief An array kept in chunks: a copy shares them all, and changing an
    /// element copies its chunk first when another copy has it too. Copies can be
    /// read and changed on different threads.
    template <typename T>
    class Chunks
    {
    public:
        Chunks() = default;
        explicit Chunks(std::vector<T> &&all)
        {
            chunks_.reserve((all.size() + mask) >> shift);
            for (T &one : all)
                push_back(std::move(one));
            all.clear();
        }

        const T &operator[](std::size_t i) const { return chunks_[i >> shift][static_cast<std::ptrdiff_t>(i & mask)]; }
        std::size_t size() const { return size_; }
        bool empty() const { return size_ == 0; }
        const T &back() const { return (*this)[size_ - 1]; }

        /// @brief An element to change.
        T &edit(std::size_t i)
        {
            std::shared_ptr<T[]> &chunk = chunks_[i >> shift];
            if (chunk.use_count() != 1)
            {
                const std::size_t used = std::min(size_ - (i & ~mask), std::size_t{1} << shift);
                std::shared_ptr<T[]> own = std::make_shared<T[]>(std::size_t{1} << shift);
                std::copy_n(chunk.get(), used, own.get());
                chunk = std::move(own);
            }
            else // pairs with the release of whoever let go of it last
                std::atomic_thread_fence(std::memory_order_acquire);
            return chunk[static_cast<std::ptrdiff_t>(i & mask)];
        }
        void push_back(T one)
        {
            if ((size_ & mask) == 0)
                chunks_.push_back(std::make_shared<T[]>(std::size_t{1} << shift));
            edit(size_++) = std::move(one);
        }
        void pop_back()
        {
            --size_;
            if ((size_ & mask) == 0)
                chunks_.pop_back();
        }

        /// @brief Calls fn(begin, end) for the parts of the common length, in order,
        /// that this one and `other` don't share: only there can they differ.
        template <typename Fn>
        void each_unshared(const Chunks &other, Fn fn) const
        {
            const std::size_t common = std::min(size_, other.size_);
            for (std::size_t i = 0; i < common; i += mask + 1)
                if (chunks_[i >> shift] != other.chunks_[i >> shift])
                    fn(i, std::min(common, i + mask + 1));
        }

        class const_iterator
        {
        public:
            using iterator_category = std::random_access_iterator_tag;
            using value_type = T;
            using difference_type = std::ptrdiff_t;
            using pointer = const T *;
            using reference = const T &;

            const_iterator() = default;
            const_iterator(const Chunks *of, std::size_t i) : of_(of), i_(i) {}
            reference operator*() const { return (*of_)[i_]; }
            pointer operator->() const { return &(*of_)[i_]; }
            reference operator[](difference_type n) const { return *(*this + n); }
            const_iterator &operator++() { return *this += 1; }
            const_iterator &operator--() { return *this += -1; }
            const_iterator operator++(int) { return std::exchange(*this, *this + 1); }
            const_iterator operator--(int) { return std::exchange(*this, *this + -1); }
            const_iterator &operator+=(difference_type n)
            {
                i_ += static_cast<std::size_t>(n);
                return *this;
            }
            const_iterator &operator-=(difference_type n) { return *this += -n; }
            friend const_iterator operator+(const_iterator a, difference_type n) { return a += n; }
            friend const_iterator operator+(difference_type n, const_iterator a) { return a += n; }
            friend const_iterator operator-(const_iterator a, difference_type n) { return a -= n; }
            friend difference_type operator-(const const_iterator &a, const const_iterator &b) { return static_cast<difference_type>(a.i_ - b.i_); }
            friend bool operator==(const const_iterator &a, const const_iterator &b) { return a.i_ == b.i_; }
            friend auto operator<=>(const const_iterator &a, const const_iterator &b) { return a.i_ <=> b.i_; }

        private:
            const Chunks *of_ = nullptr;
            std::size_t i_ = 0;
        };
        const_iterator begin() const { return {this, 0}; }
        const_iterator end() const { return {this, size_}; }

    private:
        static constexpr std::size_t shift = 9, mask = (std::size_t{1} << shift) - 1;
        std::vector<std::shared_ptr<T[]>> chunks_;
        std::size_t size_ = 0;
    };
}
