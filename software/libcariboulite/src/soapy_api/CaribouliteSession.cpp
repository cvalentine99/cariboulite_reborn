#include "Cariboulite.hpp"
#include "cariboulite_config_default.h"
#include "zf_log/zf_log.h"

#include <SoapySDR/Logger.hpp>
#include <fstream>
#include <mutex>
#include <cstddef>

std::mutex SoapyCaribouliteSession::sessionMutex;
std::recursive_mutex SoapyCaribouliteSession::controlMutex;
size_t SoapyCaribouliteSession::sessionCount = 0;
sys_st SoapyCaribouliteSession::sys = {0};
int SoapyCaribouliteSession::initResult = -1;
std::atomic<uint64_t> SoapyCaribouliteSession::rxDroppedTotal{0};
std::atomic<uint64_t> SoapyCaribouliteSession::txUnderrunTotal{0};

static zf_log_output g_prev_zf_log_output = {0, nullptr, nullptr};
static bool g_zf_log_bridged = false;

//========================================================
static void soapy_zf_log_callback(const zf_log_message *msg, void *arg)
{
    (void)arg;
    if (msg == nullptr || msg->buf == nullptr || msg->p == nullptr) return;

    // zf_log reserves ZF_LOG_EOL_SZ bytes past msg->e, so null-terminating at msg->p is safe.
    *msg->p = '\0';

    SoapySDRLogLevel level = SOAPY_SDR_INFO;
    switch (msg->lvl)
    {
        case ZF_LOG_VERBOSE: level = SOAPY_SDR_TRACE; break;
        case ZF_LOG_DEBUG:   level = SOAPY_SDR_DEBUG; break;
        case ZF_LOG_INFO:    level = SOAPY_SDR_INFO; break;
        case ZF_LOG_WARN:    level = SOAPY_SDR_WARNING; break;
        case ZF_LOG_ERROR:   level = SOAPY_SDR_ERROR; break;
        case ZF_LOG_FATAL:   level = SOAPY_SDR_FATAL; break;
        default:             level = SOAPY_SDR_INFO; break;
    }

    SoapySDR_log(level, msg->buf);
}

//========================================================
std::string SoapyCaribouliteSession::readCpuGovernor(void)
{
    std::ifstream f("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor");
    std::string gov;
    if (f && std::getline(f, gov))
    {
        while (!gov.empty() && (gov.back() == '\n' || gov.back() == '\r' || gov.back() == ' '))
        {
            gov.pop_back();
        }
        return gov;
    }
    return "unknown";
}

//========================================================
SoapyCaribouliteSession::SoapyCaribouliteSession(system_type_en forced_type)
{
    std::lock_guard<std::mutex> lock(sessionMutex);
    SoapySDR_logf(SOAPY_SDR_DEBUG, "SoapyCaribouliteSession, sessionCount: %zu", sessionCount);
    if (sessionCount == 0)
    {
        // Route all internal libcariboulite zf_log output through SoapySDR's logger
        // so applications control log verbosity and capture handlers cleanly.
        if (!g_zf_log_bridged)
        {
            g_prev_zf_log_output = _zf_log_global_output;
            zf_log_set_output_v(ZF_LOG_PUT_TAG | ZF_LOG_PUT_MSG, nullptr, soapy_zf_log_callback);
            g_zf_log_bridged = true;
        }

        CARIBOULITE_CONFIG_DEFAULT(temp);
        memcpy(&sys, &temp, sizeof(sys_st));

        sys.force_fpga_reprogramming = false;
        sys.skip_signal_handlers = true;
        sys.forced_sys_type = forced_type;
        cariboulite_set_log_level(cariboulite_log_level_info);

        rxDroppedTotal.store(0, std::memory_order_relaxed);
        txUnderrunTotal.store(0, std::memory_order_relaxed);

        // opening the device reports the result
        initResult = cariboulite_init_driver(&sys, NULL);
        if (initResult != 0)
        {
            SoapySDR::logf(SOAPY_SDR_ERROR, "cariboulite_init_driver() failed (%d)", initResult);
        }
        else
        {
            std::string gov = readCpuGovernor();
            if (gov == "ondemand" || gov == "powersave")
            {
                SoapySDR_logf(SOAPY_SDR_NOTICE,
                              "CaribouLite: CPU governor is '%s'; for sustained 4 MSPS streaming "
                              "without drops consider 'performance'", gov.c_str());
            }
        }
    }
    sessionCount++;
}

//========================================================
SoapyCaribouliteSession::~SoapyCaribouliteSession(void)
{
    std::lock_guard<std::mutex> lock(sessionMutex);
    sessionCount--;
    // a failed init has already released what it took
    if (sessionCount == 0)
    {
        if (initResult == 0)
        {
            cariboulite_release_driver(&sys);
            initResult = -1;
        }
        if (g_zf_log_bridged)
        {
            zf_log_set_output_p(&g_prev_zf_log_output);
            g_zf_log_bridged = false;
        }
    }
}
