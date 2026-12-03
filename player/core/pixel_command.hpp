#pragma once
#include <charconv>
#include <istream>
#include <cstdint>
#include <limits>
#include <streambuf>
#include <string>
#include <type_traits>

namespace majiro::pixels {
// Borrow the request for this synchronous call. The ordinary stream interface
// keeps text, floating-point, path and malformed-number behavior compatible.
class CommandInput : public std::istream {
    class Buffer : public std::streambuf {
    public:
        explicit Buffer(const std::string& value) {
            auto* begin = const_cast<char*>(value.data());
            setg(begin, begin, begin + value.size());
        }
        const char* current() const { return gptr(); }
        const char* end() const { return egptr(); }
        void advance(size_t count) { gbump(static_cast<int>(count)); }
    } buffer_;
    const int64_t* typed_=nullptr;
    size_t typed_count_=0,typed_at_=0;
public:
    explicit CommandInput(const std::string& request) : std::istream(nullptr), buffer_(request) {
        rdbuf(&buffer_);
    }
    CommandInput(const std::string& operation,const int64_t* values,size_t count)
        :std::istream(nullptr),buffer_(operation),typed_(values),typed_count_(count) { rdbuf(&buffer_); }
    using std::istream::operator>>;
    CommandInput& operator>>(std::string& value) {
        static_cast<std::istream&>(*this) >> value;
        return *this;
    }
    CommandInput& operator>>(int& value) { return integer(value); }
    CommandInput& operator>>(unsigned& value) { return integer(value); }
    CommandInput& operator>>(long& value) { return integer(value); }
    CommandInput& operator>>(unsigned long& value) { return integer(value); }
    CommandInput& operator>>(long long& value) { return integer(value); }
    CommandInput& operator>>(unsigned long long& value) { return integer(value); }
private:
    template<class Integer> CommandInput& integer(Integer& value) {
        if(typed_) {
            if(fail())return *this;
            if(typed_at_==typed_count_) { setstate(std::ios::failbit);return *this; }
            const auto input=typed_[typed_at_++];
            if constexpr(std::is_unsigned_v<Integer>) {
                // Decimal stream extraction accepts negative unsigned colors.
                const auto magnitude=input<0?uint64_t(-(input+1))+1:uint64_t(input);
                if(magnitude>std::numeric_limits<Integer>::max()) { setstate(std::ios::failbit);return *this; }
            } else if(input<std::numeric_limits<Integer>::min()||input>std::numeric_limits<Integer>::max()) {
                setstate(std::ios::failbit);return *this;
            }
            value=static_cast<Integer>(input);return *this;
        }
        // A caller can opt into non-decimal parsing through the normal stream
        // flags. All production draw commands use decimal integer operands.
        if ((flags() & std::ios::basefield) != std::ios::dec) {
            static_cast<std::istream&>(*this) >> value;
            return *this;
        }
        std::istream::sentry ready(*this);
        if (!ready) return *this;
        const auto* begin = buffer_.current();
        const auto* number = begin;
        const auto* end = buffer_.end();
        if (number != end && *number == '+') ++number;
        // A second sign and unsigned negative values must keep the original
        // stream's error/saturation rules, including the destination value.
        if (number == end || (number != begin && (*number < '0' || *number > '9'))
            || (std::is_unsigned_v<Integer> && *number == '-')) {
            static_cast<std::istream&>(*this) >> value;
            return *this;
        }
        Integer parsed{};
        const auto result = std::from_chars(number, end, parsed, 10);
        if (result.ec != std::errc{}) {
            static_cast<std::istream&>(*this) >> value;
            return *this;
        }
        value = parsed;
        buffer_.advance(static_cast<size_t>(result.ptr - begin));
        if (result.ptr == end) setstate(std::ios::eofbit);
        return *this;
    }
};
} // namespace majiro::pixels
