#pragma once

#include <string>
#include <vector>
#include <cstdint>
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <tmmintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#define WINNERZ_BASE64_X86 1
#endif

namespace Winnerz {

#if defined(WINNERZ_BASE64_X86)
#if defined(__GNUC__) || defined(__clang__)
__attribute__((target("ssse3")))
#endif
inline size_t base64_ssse3(const uint8_t* src, size_t len, char* dst) {
    size_t i = 0, j = 0;
    const __m128i shuffle = _mm_set_epi8(10,11,9,10, 7,8,6,7, 4,5,3,4, 1,2,0,1);
    for (; len - i >= 16; i += 12, j += 16) {
        __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
        v = _mm_shuffle_epi8(v, shuffle);
        __m128i a = _mm_mulhi_epu16(_mm_and_si128(v, _mm_set1_epi32(0x0fc0fc00)), _mm_set1_epi32(0x04000040));
        __m128i b = _mm_mullo_epi16(_mm_and_si128(v, _mm_set1_epi32(0x003f03f0)), _mm_set1_epi32(0x01000010));
        v = _mm_or_si128(a, b);
        __m128i chars = _mm_add_epi8(v, _mm_set1_epi8(65));
        chars = _mm_add_epi8(chars, _mm_and_si128(_mm_cmpgt_epi8(v, _mm_set1_epi8(25)), _mm_set1_epi8(6)));
        chars = _mm_add_epi8(chars, _mm_and_si128(_mm_cmpgt_epi8(v, _mm_set1_epi8(51)), _mm_set1_epi8(-75)));
        chars = _mm_add_epi8(chars, _mm_and_si128(_mm_cmpgt_epi8(v, _mm_set1_epi8(61)), _mm_set1_epi8(-15)));
        chars = _mm_add_epi8(chars, _mm_and_si128(_mm_cmpgt_epi8(v, _mm_set1_epi8(62)), _mm_set1_epi8(3)));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + j), chars);
    }
    return i;
}

inline bool base64_has_ssse3() {
#if defined(_MSC_VER) && !defined(__clang__)
    int cpu[4];
    __cpuid(cpu, 1);
    return (cpu[2] & (1 << 9)) != 0;
#elif defined(__GNUC__) || defined(__clang__)
    return __builtin_cpu_supports("ssse3");
#else
    return false;
#endif
}
#endif

static const char base64_chars[] = 
             "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
             "abcdefghijklmnopqrstuvwxyz"
             "0123456789+/";

inline std::string base64_encode(const uint8_t* buf, unsigned int bufLen) {
    std::string ret;
    ret.reserve(((static_cast<size_t>(bufLen) + 2) / 3) * 4);
#if defined(WINNERZ_BASE64_X86)
    static const bool has_ssse3 = base64_has_ssse3();
    if (has_ssse3 && bufLen >= 16) {
        ret.resize(((static_cast<size_t>(bufLen) + 2) / 3) * 4);
        const size_t consumed = base64_ssse3(buf, bufLen, ret.data());
        ret.resize((consumed / 3) * 4);
        buf += consumed;
        bufLen -= static_cast<unsigned int>(consumed);
    }
#endif
    int i = 0;
    int j = 0;
    uint8_t char_array_3[3];
    uint8_t char_array_4[4];

    while (bufLen--) {
        char_array_3[i++] = *(buf++);
        if (i == 3) {
            char_array_4[0] = (char_array_3[0] & 0xfc) >> 2;
            char_array_4[1] = ((char_array_3[0] & 0x03) << 4) + ((char_array_3[1] & 0xf0) >> 4);
            char_array_4[2] = ((char_array_3[1] & 0x0f) << 2) + ((char_array_3[2] & 0xc0) >> 6);
            char_array_4[3] = char_array_3[2] & 0x3f;

            for(i = 0; (i <4) ; i++)
                ret += base64_chars[char_array_4[i]];
            i = 0;
        }
    }

    if (i)
    {
        for(j = i; j < 3; j++)
            char_array_3[j] = '\0';

        char_array_4[0] = (char_array_3[0] & 0xfc) >> 2;
        char_array_4[1] = ((char_array_3[0] & 0x03) << 4) + ((char_array_3[1] & 0xf0) >> 4);
        char_array_4[2] = ((char_array_3[1] & 0x0f) << 2) + ((char_array_3[2] & 0xc0) >> 6);

        for (j = 0; (j < i + 1); j++)
            ret += base64_chars[char_array_4[j]];

        while((i++ < 3))
            ret += '=';
    }

    return ret;
}

} // namespace Winnerz
