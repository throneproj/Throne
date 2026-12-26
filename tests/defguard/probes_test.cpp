#ifdef NDEBUG
#undef NDEBUG
#endif
#include "include/configs/DefguardProbes.h"
#include "include/global/Const.hpp"
#include <core/gen/libcore.pb.h>
#include <QJsonArray>
#include <cassert>

namespace {
    Configs::DefguardProbe plan(const QJsonArray &networks, const QStringList &servers) {
        const QJsonObject peer{{"allowed_ips", networks}};
        return Configs::DefguardProbe({{"peers", QJsonArray{peer}}}, servers);
    }
}

int main() {
    const auto split = plan({"10.42.0.0/24", "fd00:1::/64"},
                            {"10.42.0.1", "10.42.0.1", "192.0.2.1", "fd00:1::1", "::1", "broken"});
    libcore::TestReq latency;
    latency.url = "https://public.example/";
    latency.check_stall = true;
    split.configureLatency(latency);
    assert(latency.url->empty() && !*latency.check_stall);
    assert((latency.probe_dns_servers == std::vector<std::string>{"10.42.0.1", "fd00:1::1"}));

    libcore::SpeedTestRequest speed;
    speed.test_download = true;
    speed.test_upload = true;
    speed.simple_download_addr = Configs::TestConfig::DefaultSimpleDownloadUrl.toStdString();
    assert(!split.configureSpeed(speed).isEmpty());
    for (const auto *target : {"http://10.42.1.1/file", "http://[fd00:2::1]/file", "file:///tmp/file",
                               "https://user:pw@file.example/1", "not a URL"}) {
        speed.simple_download_addr = target;
        assert(!split.configureSpeed(speed).isEmpty());
    }
    speed.simple_download_addr = "https://file.example/data?key=1";
    assert(split.configureSpeed(speed).isEmpty());
    assert(*speed.simple_download && !*speed.test_download && !*speed.test_upload);
    assert(speed.simple_download_addr == "https://file.example/data?key=1");
    assert(speed.probe_dns_servers == latency.probe_dns_servers);

    const auto noDns = plan({"10.42.0.0/24"}, {"192.0.2.1"});
    libcore::SpeedTestRequest literal;
    literal.simple_download_addr = "http://file.example/test";
    assert(!noDns.configureSpeed(literal).isEmpty());
    literal.simple_download_addr = "http://10.42.0.2/file";
    assert(noDns.configureSpeed(literal).isEmpty());
    assert(*literal.simple_download && literal.probe_dns_servers.empty());

    libcore::TestReq custom;
    custom.url = "http://10.42.0.2/";
    noDns.configureLatency(custom);
    assert(custom.url == "http://10.42.0.2/" && custom.probe_dns_servers.empty());

    for (const auto *cidr : {"0.0.0.0/0", "::/0"}) {
        const auto full = plan({cidr}, {"10.42.0.1", "fd00:1::1"});
        libcore::TestReq url;
        url.url = "https://public.example/";
        url.check_stall = true;
        full.configureLatency(url);
        assert(*url.check_stall && url.url == "https://public.example/" && url.probe_dns_servers.empty());
        libcore::SpeedTestRequest both;
        both.test_upload = true;
        both.test_download = true;
        assert(full.configureSpeed(both).isEmpty());
        assert(!*both.simple_download && *both.test_download && *both.test_upload);
    }
    libcore::SpeedTestRequest main;
    main.test_current = true;
    main.outbound_tags = {"proxy"};
    main.simple_download = true;
    main.simple_download_addr = "https://public.example/file";
    assert(plan({"0.0.0.0/0"}, {}).configureSpeed(main).isEmpty());
    assert(main.outbound_tags.empty() && *main.test_current);
}
