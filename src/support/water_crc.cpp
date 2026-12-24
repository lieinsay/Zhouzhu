#include "water_crc.h"

#include <array>

namespace swe {
uint32_t water_crc32(std::string_view data) {
    static const auto table=[] {
        std::array<uint32_t,256> values{};
        for (uint32_t i=0;i<256;++i) {
            uint32_t v=i;
            for (int j=0;j<8;++j) v=(v>>1)^((v&1)?0xedb88320u:0u);
            values[i]=v;
        }
        return values;
    }();
    uint32_t crc=0xffffffff;
    for (unsigned char c:data) crc=table[(crc^c)&255]^(crc>>8);
    return ~crc;
}
} // namespace swe
