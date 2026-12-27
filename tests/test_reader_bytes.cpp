#include "doctest.h"

#include "SLSMapData.hpp"
#include "SLSRole.hpp"
#include "SLSSrt.hpp"

namespace
{
SRT_TRACEBSTATS reader_stats{};

class Reader final : public CSLSRole
{
public:
    void observe(uint64_t sent, uint64_t retrans)
    {
        // The pinned SRT counts payload in 64 bits but headers on the low 32 bits.
        reader_stats.pktSentTotal = static_cast<uint32_t>(sent);
        reader_stats.pktRetransTotal = static_cast<int32_t>(retrans);
        reader_stats.byteSentTotal = sent * 1316 + static_cast<uint32_t>(sent) * 44ULL;
        reader_stats.byteRetransTotal = retrans * 1316 + static_cast<uint32_t>(retrans) * 44ULL;
        m_last_snd_drop_sample_ms = 0;
        sample_viewer_snd_drops();
        CHECK(m_player_snapshot->byte_sent_total.load() == sent * 1360);
        CHECK(m_player_snapshot->byte_retrans_total.load() == retrans * 1360);
    }
};
} // namespace

extern "C" int srt_bistats(SRTSOCKET, SRT_TRACEBSTATS *stats, int, int)
{
    *stats = reader_stats;
    return 0;
}

TEST_CASE("Reader byte totals retain headers across independent packet counter wraps")
{
    constexpr uint64_t wrap = 1ULL << 32;
    CSLSMapData data;
    for (int session = 0; session < 2; ++session)
    {
        Reader reader;
        reader.init();
        reader.set_map_data("live/stream/one", &data);
        reader.set_player_snapshot(std::make_shared<PlayerStatsSnapshot>());
        REQUIRE(reader.set_srt(new CSLSSrt) == 0);
        reader.observe(0, 0);
        reader.observe(wrap - 1, wrap / 2 - 1);
        reader.observe(wrap, wrap / 2);
        reader.observe(wrap + 10, wrap / 2 + 1);
        reader.observe(2 * wrap - 1, wrap - 1);
        reader.observe(2 * wrap, wrap - 1);
        reader.observe(2 * wrap + 1, wrap);
        reader.observe(2 * wrap + 2, wrap + 1);
    }
}
