// Independent Qualification Oracle for CaribouLite SoapySDR Hardening
// Built ONCE and executed identically against frozen baseline vs. candidate
// via SOAPY_SDR_ROOT isolation (same-binary A/B qualification).

#include <SoapySDR/Device.hpp>
#include <SoapySDR/Formats.hpp>
#include <SoapySDR/Errors.hpp>
#include <SoapySDR/Logger.hpp>
#include <SoapySDR/Time.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

struct TestResult {
    std::string id;
    bool passed;
    std::string detail;
};

static std::vector<TestResult> g_results;

static void record(const std::string &id, bool ok, const std::string &detail) {
    g_results.push_back({id, ok, detail});
    std::printf("[%s] %-32s : %s\n", ok ? "PASS" : "FAIL", id.c_str(), detail.c_str());
    std::fflush(stdout);
}

static std::mutex g_log_mtx;
static std::vector<std::pair<SoapySDRLogLevel, std::string>> g_captured_logs;

static void test_log_handler(const SoapySDRLogLevel level, const char *message) {
    std::lock_guard<std::mutex> lk(g_log_mtx);
    g_captured_logs.emplace_back(level, message ? message : "");
}

static std::vector<std::string> find_loaded_cariboulite_maps() {
    std::vector<std::string> paths;
    std::ifstream f("/proc/self/maps");
    std::string line;
    while (std::getline(f, line)) {
        auto pos = line.find("libSoapyCariboulite");
        if (pos != std::string::npos) {
            auto sp = line.rfind(' ');
            std::string p = (sp != std::string::npos) ? line.substr(sp + 1) : line;
            bool dup = false;
            for (const auto &e : paths) if (e == p) dup = true;
            if (!dup) paths.push_back(p);
        }
    }
    return paths;
}

template <typename Fn>
static bool throws_out_of_range(Fn &&fn) {
    try {
        fn();
        return false;
    } catch (const std::out_of_range &) {
        return true;
    } catch (...) {
        return false;
    }
}

int main() {
    // Capture original signal dispositions BEFORE loading any SoapySDR device
    const int watched_sigs[] = {SIGHUP, SIGINT, SIGQUIT, SIGILL, SIGABRT, SIGBUS, SIGFPE, SIGSEGV, SIGTERM};
    const size_t n_sigs = sizeof(watched_sigs) / sizeof(watched_sigs[0]);
    struct sigaction orig_sa[n_sigs];
    for (size_t i = 0; i < n_sigs; ++i) {
        sigaction(watched_sigs[i], nullptr, &orig_sa[i]);
    }

    // ------------------------------------------------------------------
    // T03_ZFLOG_BRIDGE + T02_NO_SIGNAL_HIJACK + T01_LOADER_PROVENANCE
    // ------------------------------------------------------------------
    SoapySDR::registerLogHandler(&test_log_handler);
    SoapySDR::setLogLevel(SOAPY_SDR_DEBUG);

    // Pipe stderr during first make() to detect raw zf_log bypass
    int pipefd[2];
    bool pipe_ok = (pipe(pipefd) == 0);
    int saved_stderr = -1;
    if (pipe_ok) {
        std::fflush(stderr);
        saved_stderr = dup(STDERR_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[1]);
    }

    SoapySDR::Device *s1g = nullptr;
    try {
        s1g = SoapySDR::Device::make("driver=Cariboulite,channel=S1G");
    } catch (const std::exception &e) {
        if (pipe_ok) {
            dup2(saved_stderr, STDERR_FILENO);
            close(saved_stderr);
            close(pipefd[0]);
        }
        record("T00_MAKE_S1G", false, std::string("Exception: ") + e.what());
        return 2;
    }

    std::string stderr_captured;
    if (pipe_ok) {
        std::fflush(stderr);
        dup2(saved_stderr, STDERR_FILENO);
        close(saved_stderr);
        char buf[4096];
        ssize_t n;
        while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
            stderr_captured.append(buf, (size_t)n);
        }
        close(pipefd[0]);
    }

    // T01: Loader provenance
    auto maps = find_loaded_cariboulite_maps();
    std::string map_str;
    for (const auto &m : maps) { if (!map_str.empty()) map_str += ";"; map_str += m; }
    record("T01_LOADER_PROVENANCE", maps.size() == 1,
           "loaded=" + (map_str.empty() ? "<none>" : map_str));

    // T02: Signal handler non-hijacking
    std::vector<int> modified_sigs;
    for (size_t i = 0; i < n_sigs; ++i) {
        struct sigaction cur;
        sigaction(watched_sigs[i], nullptr, &cur);
        if (cur.sa_handler != orig_sa[i].sa_handler || cur.sa_flags != orig_sa[i].sa_flags) {
            modified_sigs.push_back(watched_sigs[i]);
        }
    }
    {
        std::ostringstream oss;
        if (modified_sigs.empty()) oss << "0 signals hijacked";
        else {
            oss << modified_sigs.size() << " signals hijacked:";
            for (int s : modified_sigs) oss << " " << s;
        }
        record("T02_NO_SIGNAL_HIJACK", modified_sigs.empty(), oss.str());
    }

    // T03: zf_log bridge (no raw zf_log lines to stderr, C logs captured in Soapy handler)
    {
        bool raw_zf_leak = (stderr_captured.find("IO_UTILS") != std::string::npos ||
                            stderr_captured.find("FPGA ") != std::string::npos ||
                            stderr_captured.find("CARIBOU") != std::string::npos ||
                            stderr_captured.find("AT86RF215") != std::string::npos);
        bool captured_c_log = false;
        {
            std::lock_guard<std::mutex> lk(g_log_mtx);
            for (const auto &kv : g_captured_logs) {
                if (kv.second.find("RP1") != std::string::npos ||
                    kv.second.find("FPGA") != std::string::npos ||
                    kv.second.find("IO_UTILS") != std::string::npos) {
                    captured_c_log = true;
                    break;
                }
            }
        }
        std::ostringstream oss;
        oss << "raw_stderr_bytes=" << stderr_captured.size()
            << " raw_zf_leak=" << (raw_zf_leak ? "YES" : "NO")
            << " soapy_captured_c_log=" << (captured_c_log ? "YES" : "NO");
        record("T03_ZFLOG_BRIDGE", !raw_zf_leak && captured_c_log, oss.str());
    }

    // Open HiF simultaneously (shares session)
    SoapySDR::Device *hif = nullptr;
    try {
        hif = SoapySDR::Device::make("driver=Cariboulite,channel=HiF");
    } catch (const std::exception &e) {
        record("T00_MAKE_HIF", false, std::string("Exception: ") + e.what());
        SoapySDR::Device::unmake(s1g);
        return 2;
    }

    // ------------------------------------------------------------------
    // T04_HW_IDENT_AND_ANTENNA
    // ------------------------------------------------------------------
    {
        auto s1g_hw = s1g->getHardwareInfo();
        auto hif_hw = hif->getHardwareInfo();
        std::string key = hif->getHardwareKey();
        bool id_ok = (s1g_hw.count("device_id") && s1g_hw["device_id"] == "0" &&
                      hif_hw.count("device_id") && hif_hw["device_id"] == "1");
        bool key_ok = (key == "CaribouLite-Full" || key == "CaribouLite-ISM");
        bool meta_ok = (hif_hw.count("channel") && hif_hw["channel"] == "HiF" &&
                        hif_hw.count("transport") && !hif_hw["transport"].empty() &&
                        hif_hw.count("uuid") && !hif_hw["uuid"].empty() &&
                        hif_hw.count("board_variant") && !hif_hw["board_variant"].empty());
        auto ant_s1g = s1g->getAntenna(SOAPY_SDR_RX, 0);
        auto ant_hif = hif->getAntenna(SOAPY_SDR_RX, 0);
        bool ant_ok = (ant_s1g == "TX/RX Sub1GHz") &&
                      ((key == "CaribouLite-Full" && ant_hif == "TX/RX 6GHz") ||
                       (key == "CaribouLite-ISM" && ant_hif == "TX/RX 2.4GHz"));
        std::ostringstream oss;
        oss << "s1g_id=" << (s1g_hw.count("device_id") ? s1g_hw["device_id"] : "?")
            << " hif_id=" << (hif_hw.count("device_id") ? hif_hw["device_id"] : "?")
            << " key='" << key << "'"
            << " transport=" << (hif_hw.count("transport") ? hif_hw["transport"] : "<missing>")
            << " ant_hif='" << ant_hif << "'";
        record("T04_HW_IDENT_AND_ANTENNA", id_ok && key_ok && meta_ok && ant_ok, oss.str());
    }

    // ------------------------------------------------------------------
    // T05_SENSORS_AND_PLL_LOCK_MIXER
    // ------------------------------------------------------------------
    {
        auto hif_sensors = hif->listSensors(SOAPY_SDR_RX, 0);
        bool has_mixer = false, has_modem = false;
        for (const auto &s : hif_sensors) {
            if (s == "PLL_LOCK_MIXER") has_mixer = true;
            if (s == "PLL_LOCK_MODEM") has_modem = true;
        }
        auto info_mod = hif->getSensorInfo(SOAPY_SDR_RX, 0, "PLL_LOCK_MODEM");
        auto info_mix = hif->getSensorInfo(SOAPY_SDR_RX, 0, "PLL_LOCK_MIXER");
        auto info_rssi = hif->getSensorInfo(SOAPY_SDR_RX, 0, "RSSI");
        bool keys_ok = (info_mod.key == "PLL_LOCK_MODEM") &&
                       (info_mix.key == "PLL_LOCK_MIXER") &&
                       (info_rssi.units == "dBm");

        // Tune Region 1 (100 MHz -> mixer active), Region 2 (2440 MHz -> bypass), Region 3 (3500 MHz -> mixer active)
        hif->setFrequency(SOAPY_SDR_RX, 0, 100e6);
        std::string mod_100 = hif->readSensor(SOAPY_SDR_RX, 0, "PLL_LOCK_MODEM");
        std::string mix_100 = hif->readSensor(SOAPY_SDR_RX, 0, "PLL_LOCK_MIXER");

        hif->setFrequency(SOAPY_SDR_RX, 0, 2440e6);
        std::string mod_2440 = hif->readSensor(SOAPY_SDR_RX, 0, "PLL_LOCK_MODEM");
        std::string mix_2440 = hif->readSensor(SOAPY_SDR_RX, 0, "PLL_LOCK_MIXER");

        hif->setFrequency(SOAPY_SDR_RX, 0, 3500e6);
        std::string mod_3500 = hif->readSensor(SOAPY_SDR_RX, 0, "PLL_LOCK_MODEM");
        std::string mix_3500 = hif->readSensor(SOAPY_SDR_RX, 0, "PLL_LOCK_MIXER");

        bool pll_ok = (mod_100 == "true" && mix_100 == "true" &&
                       mod_2440 == "true" && mix_2440 == "false" &&
                       mod_3500 == "true" && mix_3500 == "true");

        auto dev_sensors = hif->listSensors();
        bool has_gov = false, has_drop = false, has_tr = false;
        for (const auto &s : dev_sensors) {
            if (s == "CPU_GOVERNOR") has_gov = true;
            if (s == "RX_DROPPED_CHUNKS") has_drop = true;
            if (s == "TRANSPORT") has_tr = true;
        }
        std::string gov_val = has_gov ? hif->readSensor("CPU_GOVERNOR") : "<missing>";
        std::string tr_val = has_tr ? hif->readSensor("TRANSPORT") : "<missing>";

        std::ostringstream oss;
        oss << "has_mix=" << has_mixer << " keys_ok=" << keys_ok
            << " 100M=(" << mod_100 << "," << mix_100 << ")"
            << " 2440M=(" << mod_2440 << "," << mix_2440 << ")"
            << " 3500M=(" << mod_3500 << "," << mix_3500 << ")"
            << " gov=" << gov_val << " tr=" << tr_val;
        record("T05_SENSORS_AND_PLL_LOCK_MIXER",
               has_mixer && has_modem && keys_ok && pll_ok && has_gov && has_drop && has_tr && !gov_val.empty(),
               oss.str());
    }

    // ------------------------------------------------------------------
    // T06_CHANNEL_BOUNDS
    // ------------------------------------------------------------------
    {
        int passed_checks = 0, total_checks = 0;
        auto check = [&](bool b) { total_checks++; if (b) passed_checks++; };
        check(hif->getNumChannels(SOAPY_SDR_RX) == 1);
        check(hif->getNumChannels(SOAPY_SDR_TX) == 1);
        check(throws_out_of_range([&](){ (void)hif->getGain(SOAPY_SDR_RX, 1); }));
        check(throws_out_of_range([&](){ hif->setGain(SOAPY_SDR_RX, 1, 20.0); }));
        check(throws_out_of_range([&](){ (void)hif->getFrequency(SOAPY_SDR_RX, 1); }));
        check(throws_out_of_range([&](){ hif->setFrequency(SOAPY_SDR_RX, 1, 100e6); }));
        check(throws_out_of_range([&](){ (void)hif->getSampleRate(SOAPY_SDR_RX, 1); }));
        check(throws_out_of_range([&](){ hif->setSampleRate(SOAPY_SDR_RX, 1, 1e6); }));
        check(throws_out_of_range([&](){ (void)hif->getBandwidth(SOAPY_SDR_RX, 1); }));
        check(throws_out_of_range([&](){ hif->setBandwidth(SOAPY_SDR_RX, 1, 1e6); }));
        check(throws_out_of_range([&](){ (void)hif->listSensors(SOAPY_SDR_RX, 1); }));
        check(throws_out_of_range([&](){ (void)hif->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16, {1}); }));

        std::ostringstream oss;
        oss << passed_checks << "/" << total_checks << " bounds checks enforced";
        record("T06_CHANNEL_BOUNDS", passed_checks == total_checks, oss.str());
    }

    // ------------------------------------------------------------------
    // T07_RATE_BW_SNAPPING_AND_RANGES
    // ------------------------------------------------------------------
    {
        hif->setSampleRate(SOAPY_SDR_RX, 0, 1.5e6);
        double r1 = hif->getSampleRate(SOAPY_SDR_RX, 0);
        hif->setSampleRate(SOAPY_SDR_RX, 0, 850e3);
        double r2 = hif->getSampleRate(SOAPY_SDR_RX, 0);
        hif->setSampleRate(SOAPY_SDR_RX, 0, 4e6);

        auto sr_ranges = hif->getSampleRateRange(SOAPY_SDR_RX, 0);
        auto rx_bw_ranges = hif->getBandwidthRange(SOAPY_SDR_RX, 0);
        auto tx_bw_ranges = hif->getBandwidthRange(SOAPY_SDR_TX, 0);

        hif->setBandwidth(SOAPY_SDR_TX, 0, 550e3);
        double tx_bw1 = hif->getBandwidth(SOAPY_SDR_TX, 0);

        size_t log_before = 0;
        { std::lock_guard<std::mutex> lk(g_log_mtx); log_before = g_captured_logs.size(); }
        hif->setBandwidth(SOAPY_SDR_TX, 0, 2.0e6);
        double tx_bw2 = hif->getBandwidth(SOAPY_SDR_TX, 0);
        bool warned_tx_clamp = false;
        {
            std::lock_guard<std::mutex> lk(g_log_mtx);
            for (size_t i = log_before; i < g_captured_logs.size(); ++i) {
                if (g_captured_logs[i].first <= SOAPY_SDR_WARNING) warned_tx_clamp = true;
            }
        }

        auto rx_gain_r = hif->getGainRange(SOAPY_SDR_RX, 0);
        bool ok = (std::fabs(r1 - 4e6/3.0) < 1000.0) &&
                  (std::fabs(r2 - 800e3) < 1000.0) &&
                  (sr_ranges.size() == 8) &&
                  (!rx_bw_ranges.empty()) &&
                  (!tx_bw_ranges.empty()) &&
                  (std::fabs(tx_bw1 - 500e3) < 1000.0) &&
                  (std::fabs(tx_bw2 - 1000e3) < 1000.0) &&
                  warned_tx_clamp &&
                  (rx_gain_r.step() == 3.0);

        std::ostringstream oss;
        oss << "snap(1.5M)=" << (long)std::llround(r1)
            << " snap(850k)=" << (long)std::llround(r2)
            << " sr_ranges=" << sr_ranges.size()
            << " bw_ranges=(" << rx_bw_ranges.size() << "," << tx_bw_ranges.size() << ")"
            << " tx_bw(550k)=" << (long)std::llround(tx_bw1)
            << " tx_bw(2M)=" << (long)std::llround(tx_bw2)
            << " tx_warn=" << warned_tx_clamp
            << " gain_step=" << rx_gain_r.step();
        record("T07_RATE_BW_SNAPPING_AND_RANGES", ok, oss.str());
    }

    // ------------------------------------------------------------------
    // T08_SETTINGS_AND_DC_OFFSET
    // ------------------------------------------------------------------
    {
        auto infos = hif->getSettingInfo();
        bool has_dc = false, has_iq = false, has_led0 = false, has_led1 = false;
        for (const auto &i : infos) {
            if (i.key == "dc_cancel") has_dc = true;
            if (i.key == "iq_swap") has_iq = true;
            if (i.key == "fpga_led0") has_led0 = true;
            if (i.key == "fpga_led1") has_led1 = true;
        }
        bool dc_mode_ok = hif->hasDCOffsetMode(SOAPY_SDR_RX, 0);
        if (dc_mode_ok) {
            hif->setDCOffsetMode(SOAPY_SDR_RX, 0, true);
            dc_mode_ok = hif->getDCOffsetMode(SOAPY_SDR_RX, 0) &&
                         (hif->readSetting("dc_cancel") == "true");
            hif->setDCOffsetMode(SOAPY_SDR_RX, 0, false);
            dc_mode_ok = dc_mode_ok && !hif->getDCOffsetMode(SOAPY_SDR_RX, 0);
        }
        bool iq_ok = false;
        if (has_iq) {
            hif->writeSetting("iq_swap", "true");
            iq_ok = (hif->readSetting("iq_swap") == "true");
            hif->writeSetting("iq_swap", "false");
            iq_ok = iq_ok && (hif->readSetting("iq_swap") == "false");
        }
        std::ostringstream oss;
        oss << "settings=" << infos.size() << " dc=" << has_dc << " iq=" << has_iq
            << " leds=(" << has_led0 << "," << has_led1 << ") dc_toggle=" << dc_mode_ok
            << " iq_toggle=" << iq_ok;
        record("T08_SETTINGS_AND_DC_OFFSET",
               has_dc && has_iq && has_led0 && has_led1 && dc_mode_ok && iq_ok, oss.str());
    }

    // ------------------------------------------------------------------
    // T09_MTU_DBA_AND_REMAINDER
    // ------------------------------------------------------------------
    {
        hif->setFrequency(SOAPY_SDR_RX, 0, 100e6);
        auto check_mtu = [&](double rate, size_t expected) -> bool {
            hif->setSampleRate(SOAPY_SDR_RX, 0, rate);
            auto *st = hif->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16);
            size_t mtu = hif->getStreamMTU(st);
            hif->closeStream(st);
            return mtu == expected;
        };
        bool mtu_4m = check_mtu(4e6, 16384);
        bool mtu_2m = check_mtu(2e6, 8192);
        bool mtu_1m = check_mtu(1e6, 4096);
        bool mtu_400k = check_mtu(400e3, 2048);

        hif->setSampleRate(SOAPY_SDR_RX, 0, 4e6);
        SoapySDR::Kwargs sargs;
        sargs["bufflen"] = "4096";
        sargs["buffers"] = "8";
        auto *st = hif->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16, {0}, sargs);
        size_t custom_mtu = hif->getStreamMTU(st);
        size_t num_dba = hif->getNumDirectAccessBuffers(st);
        bool dba_addrs_ok = (num_dba == 8);
        for (size_t h = 0; h < num_dba && dba_addrs_ok; ++h) {
            void *ptrs[1] = {nullptr};
            int r = hif->getDirectAccessBufferAddrs(st, h, ptrs);
            if (r != 0 || ptrs[0] == nullptr || ((uintptr_t)ptrs[0] % 64) != 0) {
                dba_addrs_ok = false;
            }
        }

        // Verify WAIT_TRIGGER rejected
        int trig_ret = hif->activateStream(st, SOAPY_SDR_WAIT_TRIGGER);
        bool trig_rejected = (trig_ret == SOAPY_SDR_NOT_SUPPORTED);

        // Activate & test 20 DBA acquire/release cycles
        int act_ret = hif->activateStream(st);
        bool dba_stream_ok = (act_ret == 0);
        long long prev_ts = -1;
        for (int i = 0; i < 20 && dba_stream_ok; ++i) {
            size_t handle = 0;
            const void *buffs[1] = {nullptr};
            int flags = 0;
            long long ts = 0;
            int got = hif->acquireReadBuffer(st, handle, buffs, flags, ts, 500000);
            if (got <= 0 || buffs[0] == nullptr || !(flags & SOAPY_SDR_HAS_TIME) ||
                (prev_ts >= 0 && ts <= prev_ts)) {
                dba_stream_ok = false;
            } else {
                prev_ts = ts;
                hif->releaseReadBuffer(st, handle);
            }
        }

        // Test remainder tracking via readStream with numElems=1000 (non-divisor of 4096)
        std::vector<int16_t> small_buf(2 * 1000);
        void *rbuffs[1] = {small_buf.data()};
        size_t total_got = 0;
        int frag_seen = 0;
        bool rem_ok = true;
        long long last_r_ts = -1;
        for (int i = 0; i < 10; ++i) {
            int flags = 0;
            long long ts = 0;
            int got = hif->readStream(st, rbuffs, 1000, flags, ts, 500000);
            if (got <= 0 || !(flags & SOAPY_SDR_HAS_TIME)) { rem_ok = false; break; }
            if (flags & SOAPY_SDR_MORE_FRAGMENTS) frag_seen++;
            if (last_r_ts >= 0 && ts <= last_r_ts) { rem_ok = false; break; }
            last_r_ts = ts;
            total_got += (size_t)got;
        }
        rem_ok = rem_ok && (total_got >= 8192) && (frag_seen >= 3);

        hif->deactivateStream(st);
        hif->closeStream(st);

        std::ostringstream oss;
        oss << "mtu(4M,2M,1M,400k)=(" << mtu_4m << "," << mtu_2m << "," << mtu_1m << "," << mtu_400k << ")"
            << " custom_mtu=" << custom_mtu << " dba_bufs=" << num_dba
            << " addrs=" << dba_addrs_ok << " trig_rej=" << trig_rejected
            << " dba_20=" << dba_stream_ok << " rem=" << rem_ok << "(frags=" << frag_seen << ")";
        record("T09_MTU_DBA_AND_REMAINDER",
               mtu_4m && mtu_2m && mtu_1m && mtu_400k && custom_mtu == 4096 &&
               dba_addrs_ok && trig_rejected && dba_stream_ok && rem_ok, oss.str());
    }

    // ------------------------------------------------------------------
    // T10_HARDWARE_TIME_AND_STATUS
    // ------------------------------------------------------------------
    {
        bool has_time = hif->hasHardwareTime("");
        bool time_ok = false;
        bool status_ok = false;
        long long ts1 = 0, ts2 = 0, expected_dt = 0;

        if (has_time) {
            hif->setSampleRate(SOAPY_SDR_RX, 0, 4e6);
            hif->setHardwareTime(1000000000LL, "");
            long long t0 = hif->getHardwareTime("");
            auto *st = hif->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16);
            hif->activateStream(st);
            size_t mtu = hif->getStreamMTU(st);
            std::vector<int16_t> buf(2 * mtu);
            void *rb[1] = {buf.data()};
            int f1 = 0, f2 = 0;
            int g1 = hif->readStream(st, rb, mtu, f1, ts1, 500000);
            int g2 = hif->readStream(st, rb, mtu, f2, ts2, 500000);
            expected_dt = (g1 > 0) ? (long long)std::llround((double)g1 * 1e9 / 4e6) : 0;
            time_ok = (t0 >= 999000000LL && t0 < 1100000000LL) &&
                      (g1 > 0 && g2 > 0) &&
                      (f1 & SOAPY_SDR_HAS_TIME) && (f2 & SOAPY_SDR_HAS_TIME) &&
                      (ts1 >= 1000000000LL) &&
                      (std::llabs((ts2 - ts1) - expected_dt) <= 2);

            size_t cm = 0;
            int sf = 0;
            long long sts = 0;
            auto t_st0 = std::chrono::steady_clock::now();
            int sr = hif->readStreamStatus(st, cm, sf, sts, 15000);
            auto st_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t_st0).count();
            status_ok = (sr == SOAPY_SDR_TIMEOUT && st_ms >= 10 && st_ms < 200);

            hif->deactivateStream(st);
            hif->closeStream(st);
        }

        std::ostringstream oss;
        oss << "has_time=" << has_time << " time_ok=" << time_ok
            << " dt=" << (ts2 - ts1) << "(exp=" << expected_dt << ")"
            << " status_ok=" << status_ok;
        record("T10_HARDWARE_TIME_AND_STATUS", has_time && time_ok && status_ok, oss.str());
    }

    // ------------------------------------------------------------------
    // T11_FORMATS_SCALING_CS12
    // ------------------------------------------------------------------
    {
        double fs = 0.0;
        std::string native_fmt = hif->getNativeStreamFormat(SOAPY_SDR_RX, 0, fs);
        auto fmts = hif->getStreamFormats(SOAPY_SDR_RX, 0);
        bool has_cs12 = false;
        for (const auto &f : fmts) if (f == SOAPY_SDR_CS12) has_cs12 = true;

        hif->setSampleRate(SOAPY_SDR_RX, 0, 4e6);
        hif->setDCOffsetMode(SOAPY_SDR_RX, 0, false);

        // 1. Default MSB-aligned CS16: low 3 bits of every I/Q sample must be 0
        bool cs16_msb_ok = false;
        {
            auto *st = hif->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16);
            hif->activateStream(st);
            std::vector<int16_t> buf(2 * 4096);
            void *rb[1] = {buf.data()};
            int fl = 0; long long ts = 0;
            int got = hif->readStream(st, rb, 4096, fl, ts, 500000);
            if (got > 0) {
                bool aligned = true, nonzero = false;
                for (int i = 0; i < got * 2; ++i) {
                    if ((buf[i] & 0x7) != 0) aligned = false;
                    if (buf[i] != 0) nonzero = true;
                }
                cs16_msb_ok = aligned && nonzero;
            }
            hif->deactivateStream(st);
            hif->closeStream(st);
        }

        // 2. Legacy raw13bit=true CS16: all values within [-4096, 4095], some odd values present
        bool cs16_raw_ok = false;
        {
            SoapySDR::Kwargs ka; ka["raw13bit"] = "true";
            auto *st = hif->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16, {0}, ka);
            hif->activateStream(st);
            std::vector<int16_t> buf(2 * 4096);
            void *rb[1] = {buf.data()};
            int fl = 0; long long ts = 0;
            int got = hif->readStream(st, rb, 4096, fl, ts, 500000);
            if (got > 0) {
                bool in_range = true, has_low_bits = false;
                for (int i = 0; i < got * 2; ++i) {
                    if (buf[i] < -4096 || buf[i] > 4095) in_range = false;
                    if ((buf[i] & 0x7) != 0) has_low_bits = true;
                }
                cs16_raw_ok = in_range && has_low_bits;
            }
            hif->deactivateStream(st);
            hif->closeStream(st);
        }

        // 3. CS12 live read
        bool cs12_ok = false;
        if (has_cs12) {
            try {
                auto *st = hif->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS12);
                hif->activateStream(st);
                std::vector<uint8_t> buf(3 * 4096, 0);
                void *rb[1] = {buf.data()};
                int fl = 0; long long ts = 0;
                int got = hif->readStream(st, rb, 4096, fl, ts, 500000);
                bool nz = false;
                for (int i = 0; i < got * 3; ++i) if (buf[i] != 0) { nz = true; break; }
                cs12_ok = (got > 0 && nz);
                hif->deactivateStream(st);
                hif->closeStream(st);
            } catch (...) { cs12_ok = false; }
        }

        // 4. CF32 live read
        bool cf32_ok = false;
        {
            auto *st = hif->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CF32);
            hif->activateStream(st);
            std::vector<float> buf(2 * 4096, 0.0f);
            void *rb[1] = {buf.data()};
            int fl = 0; long long ts = 0;
            int got = hif->readStream(st, rb, 4096, fl, ts, 500000);
            if (got > 0) {
                bool valid = true, nz = false;
                for (int i = 0; i < got * 2; ++i) {
                    if (!std::isfinite(buf[i]) || buf[i] < -1.01f || buf[i] > 1.01f) valid = false;
                    if (buf[i] != 0.0f) nz = true;
                }
                cf32_ok = valid && nz;
            }
            hif->deactivateStream(st);
            hif->closeStream(st);
        }

        std::ostringstream oss;
        oss << "native=" << native_fmt << "(fs=" << fs << ")"
            << " cs16_msb=" << cs16_msb_ok << " raw13=" << cs16_raw_ok
            << " cs12=" << cs12_ok << " cf32=" << cf32_ok;
        record("T11_FORMATS_SCALING_CS12",
               native_fmt == SOAPY_SDR_CS16 && fs == 32768.0 && has_cs12 &&
               cs16_msb_ok && cs16_raw_ok && cs12_ok && cf32_ok, oss.str());
    }

    // ------------------------------------------------------------------
    // T12_LIFECYCLE_AND_CONCURRENCY
    // ------------------------------------------------------------------
    {
        // 12a: Inactive stream respects timeoutUs
        auto *st = hif->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16);
        std::vector<int16_t> buf(2 * 1024);
        void *rb[1] = {buf.data()};
        int fl = 0; long long ts = 0;
        auto t0 = std::chrono::steady_clock::now();
        int r_inact = hif->readStream(st, rb, 1024, fl, ts, 25000);
        auto dt_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now() - t0).count();
        bool inact_ok = (r_inact == SOAPY_SDR_TIMEOUT && dt_ms >= 18 && dt_ms <= 120);

        // 12b: closeStream without deactivateStream
        hif->activateStream(st);
        hif->closeStream(st); // intentionally skip deactivateStream

        // 12c: Concurrent streaming + live SPI control calls for 1.2 s
        st = hif->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CS16);
        int act_ok = hif->activateStream(st);
        std::atomic<bool> stop_flag{false};
        std::atomic<int> rx_blocks{0};
        std::atomic<int> ctrl_ops{0};
        std::atomic<bool> conc_err{false};

        std::thread reader([&]() {
            std::vector<int16_t> rbuf(2 * 4096);
            void *p[1] = {rbuf.data()};
            while (!stop_flag.load()) {
                int f = 0; long long t = 0;
                int g = hif->readStream(st, p, 4096, f, t, 200000);
                if (g > 0) rx_blocks++;
                else if (g != SOAPY_SDR_TIMEOUT && g != SOAPY_SDR_OVERFLOW) {
                    conc_err = true;
                }
            }
        });
        std::thread controller([&]() {
            for (int k = 0; k < 15 && !stop_flag.load(); ++k) {
                try {
                    (void)hif->readSensor(SOAPY_SDR_RX, 0, "RSSI");
                    (void)hif->readSensor(SOAPY_SDR_RX, 0, "PLL_LOCK_MODEM");
                    hif->setGain(SOAPY_SDR_RX, 0, 30.0 + (k % 3) * 6.0);
                    ctrl_ops++;
                } catch (...) {
                    conc_err = true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        });
        controller.join();
        stop_flag = true;
        reader.join();
        hif->deactivateStream(st);
        hif->closeStream(st);

        // Close both devices, then 10 rapid make/unmake cycles
        SoapySDR::Device::unmake(hif);
        SoapySDR::Device::unmake(s1g);
        hif = nullptr;
        s1g = nullptr;

        int cycles_ok = 0;
        for (int c = 0; c < 10; ++c) {
            try {
                const char *sel = (c % 2 == 0) ? "driver=Cariboulite,channel=S1G"
                                               : "driver=Cariboulite,channel=HiF";
                auto *d = SoapySDR::Device::make(sel);
                (void)d->getHardwareInfo();
                SoapySDR::Device::unmake(d);
                cycles_ok++;
            } catch (...) { break; }
        }

        // Re-check signal handlers AFTER all unmakes
        bool sigs_still_clean = true;
        for (size_t i = 0; i < n_sigs; ++i) {
            struct sigaction cur;
            sigaction(watched_sigs[i], nullptr, &cur);
            if (cur.sa_handler != orig_sa[i].sa_handler || cur.sa_flags != orig_sa[i].sa_flags) {
                sigs_still_clean = false;
            }
        }

        std::ostringstream oss;
        oss << "inact_to=" << inact_ok << "(" << dt_ms << "ms)"
            << " act_after_close=" << (act_ok == 0)
            << " rx_blks=" << rx_blocks.load() << " ctrl=" << ctrl_ops.load()
            << " conc_err=" << conc_err.load()
            << " cycles=" << cycles_ok << "/10 sigs_clean=" << sigs_still_clean;
        record("T12_LIFECYCLE_AND_CONCURRENCY",
               inact_ok && act_ok == 0 && rx_blocks.load() > 20 && ctrl_ops.load() == 15 &&
               !conc_err.load() && cycles_ok == 10 && sigs_still_clean, oss.str());
    }

    int pass_cnt = 0, fail_cnt = 0;
    for (const auto &r : g_results) {
        if (r.passed) pass_cnt++; else fail_cnt++;
    }
    std::printf("\n=== SUMMARY: %d/%zu PASSED, %d FAILED ===\n",
                pass_cnt, g_results.size(), fail_cnt);
    return (fail_cnt == 0) ? 0 : 1;
}
