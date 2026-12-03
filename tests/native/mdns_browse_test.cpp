/* One mDNS answer in, one printer slot updated. No sockets: the bytes
 * are the varpart lwIP hands the search callback after it has
 * uncompressed PTR and SRV names. */
#include "net/mdns_browse.h"

#include <cstdio>
#include <cstring>
#include <vector>

static int failures = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            failures++;                                                  \
        }                                                                \
    } while (0)

static std::vector<uint8_t> enc(const char *dotted) {
    std::vector<uint8_t> out;
    const char *p = dotted;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t n = dot ? (size_t)(dot - p) : strlen(p);
        out.push_back((uint8_t)n);
        out.insert(out.end(), p, p + n);
        if (!dot)
            break;
        p = dot + 1;
    }
    out.push_back(0);
    return out;
}

static std::vector<uint8_t> srv(uint16_t port, const char *host) {
    std::vector<uint8_t> name = enc(host);
    std::vector<uint8_t> out(6 + name.size());
    out[4] = (uint8_t)(port >> 8);
    out[5] = (uint8_t)port;
    memcpy(out.data() + 6, name.data(), name.size());
    return out;
}

static std::vector<uint8_t> txt(const char *a, const char *b) {
    std::vector<uint8_t> out;
    const char *parts[2] = {a, b};
    for (const char *p : parts) {
        if (!p)
            continue;
        size_t n = strlen(p);
        out.push_back((uint8_t)n);
        out.insert(out.end(), p, p + n);
    }
    return out;
}

int main() {
    char dotted[96];
    std::vector<uint8_t> name = enc("EPSON ET-4850._ipp._tcp.local");
    CHECK(iw_mdns_decode_name(name.data(), (int)name.size(), dotted,
                              sizeof dotted) > 0);
    CHECK(!strcmp(dotted, "EPSON ET-4850._ipp._tcp.local"));
    uint8_t compressed[] = {3, 'a', 'b', 'c', 0xC0, 0x0c};
    CHECK(iw_mdns_decode_name(compressed, 6, dotted, sizeof dotted) < 0);

    iw_mdns_table t;
    iw_mdns_table_clear(&t);

    /* Address before the SRV: held, then applied when the target is known. */
    uint8_t addr[] = {192, 168, 0, 243};
    CHECK(iw_mdns_answer(&t, IW_MDNS_A, "epson.local", addr, 4, 0) == 1);
    CHECK(t.n == 0);

    name = enc("EPSON ET-4850._ipp._tcp.local");
    CHECK(iw_mdns_answer(&t, IW_MDNS_PTR, "_ipp._tcp.local", name.data(),
                         (int)name.size(), 0) == 1);
    CHECK(t.n == 1);
    CHECK(!strcmp(t.slot[0].instance, "EPSON ET-4850._ipp._tcp.local"));

    std::vector<uint8_t> records =
        txt("ty=EPSON ET-4850 Series", "rp=/ipp/print");
    CHECK(iw_mdns_answer(&t, IW_MDNS_TXT, "EPSON ET-4850._ipp._tcp.local",
                         records.data(), (int)records.size(), 0) == 1);
    CHECK(!strcmp(t.slot[0].ty, "EPSON ET-4850 Series"));
    CHECK(!strcmp(t.slot[0].rp, "ipp/print"));

    std::vector<uint8_t> s = srv(631, "epson.local");
    iw_mdns_table_clear(&t);
    iw_mdns_answer(&t, IW_MDNS_A, "epson.local", addr, 4, 0);
    iw_mdns_answer(&t, IW_MDNS_PTR, "_ipp._tcp.local", name.data(),
                   (int)name.size(), 0);
    iw_mdns_answer(&t, IW_MDNS_TXT, "EPSON ET-4850._ipp._tcp.local",
                   records.data(), (int)records.size(), 0);
    CHECK(iw_mdns_answer(&t, IW_MDNS_SRV, "EPSON ET-4850._ipp._tcp.local",
                         s.data(), (int)s.size(), 0) == 1);
    CHECK(t.slot[0].port == 631);
    CHECK(!strcmp(t.slot[0].host, "epson.local"));
    CHECK(t.slot[0].hasAddr);
    CHECK(t.slot[0].addr[3] == 243);
    CHECK(!t.slot[0].tls);

    char uri[128];
    char title[48];
    CHECK(iw_mdns_uri(&t.slot[0], uri, sizeof uri));
    CHECK(!strcmp(uri, "ipp://192.168.0.243:631/ipp/print"));
    iw_mdns_title(&t.slot[0], title, sizeof title);
    CHECK(!strcmp(title, "EPSON ET-4850 Series"));

    /* No TXT rp=: the queue path defaults to ipp/print. A later A fills
     * a host the SRV already named. _ipps sets the scheme. */
    iw_mdns_table_clear(&t);
    std::vector<uint8_t> ippsName = enc("Office._ipps._tcp.local");
    CHECK(iw_mdns_answer(&t, IW_MDNS_PTR, "_ipps._tcp.local", ippsName.data(),
                         (int)ippsName.size(), 1) == 1);
    std::vector<uint8_t> s443 = srv(443, "office.local");
    CHECK(iw_mdns_answer(&t, IW_MDNS_SRV, "Office._ipps._tcp.local",
                         s443.data(), (int)s443.size(), 1) == 1);
    CHECK(!t.slot[0].hasAddr);
    uint8_t addr2[] = {10, 0, 0, 8};
    CHECK(iw_mdns_answer(&t, IW_MDNS_A, "office.local", addr2, 4, 1) == 1);
    CHECK(t.slot[0].hasAddr);
    CHECK(t.slot[0].tls);
    CHECK(iw_mdns_uri(&t.slot[0], uri, sizeof uri));
    CHECK(!strcmp(uri, "ipps://10.0.0.8:443/ipp/print"));
    iw_mdns_title(&t.slot[0], title, sizeof title);
    CHECK(!strcmp(title, "Office"));

    /* A fifth instance does not grow the table. */
    iw_mdns_table_clear(&t);
    for (int i = 0; i < 5; i++) {
        char inst[32];
        snprintf(inst, sizeof inst, "p%d._ipp._tcp.local", i);
        std::vector<uint8_t> e = enc(inst);
        int rc = iw_mdns_answer(&t, IW_MDNS_PTR, "_ipp._tcp.local", e.data(),
                                (int)e.size(), 0);
        CHECK(rc == (i < 4 ? 1 : 0));
    }
    CHECK(t.n == 4);

    /* Plain and encrypted advertisements of one address are one printer,
     * and the encrypted queue is the one that is kept. */
    iw_mdns_table_clear(&t);
    std::vector<uint8_t> plainName = enc("EPSON ET-4850._ipp._tcp.local");
    std::vector<uint8_t> secName = enc("EPSON ET-4850._ipps._tcp.local");
    uint8_t same[] = {192, 168, 0, 243};
    iw_mdns_answer(&t, IW_MDNS_PTR, "_ipp._tcp.local", plainName.data(),
                   (int)plainName.size(), 0);
    std::vector<uint8_t> plainSrv = srv(631, "epson.local");
    iw_mdns_answer(&t, IW_MDNS_SRV, "EPSON ET-4850._ipp._tcp.local",
                   plainSrv.data(), (int)plainSrv.size(), 0);
    iw_mdns_answer(&t, IW_MDNS_A, "epson.local", same, 4, 0);
    iw_mdns_answer(&t, IW_MDNS_PTR, "_ipps._tcp.local", secName.data(),
                   (int)secName.size(), 1);
    iw_mdns_answer(&t, IW_MDNS_SRV, "EPSON ET-4850._ipps._tcp.local",
                   plainSrv.data(), (int)plainSrv.size(), 1);
    iw_mdns_answer(&t, IW_MDNS_A, "epson.local", same, 4, 1);
    CHECK(t.n == 2);
    iw_mdns_collapse(&t);
    CHECK(t.n == 1);
    CHECK(t.slot[0].tls);
    CHECK(iw_mdns_uri(&t.slot[0], uri, sizeof uri));
    CHECK(!strcmp(uri, "ipps://192.168.0.243:631/ipp/print"));

    /* A second address stays a second printer. */
    std::vector<uint8_t> otherName = enc("Laser._ipp._tcp.local");
    iw_mdns_answer(&t, IW_MDNS_PTR, "_ipp._tcp.local", otherName.data(),
                   (int)otherName.size(), 0);
    std::vector<uint8_t> otherSrv = srv(631, "laser.local");
    iw_mdns_answer(&t, IW_MDNS_SRV, "Laser._ipp._tcp.local", otherSrv.data(),
                   (int)otherSrv.size(), 0);
    uint8_t other[] = {192, 168, 0, 20};
    iw_mdns_answer(&t, IW_MDNS_A, "laser.local", other, 4, 0);
    iw_mdns_collapse(&t);
    CHECK(t.n == 2);

    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("mdns browse ok\n");
    return 0;
}
